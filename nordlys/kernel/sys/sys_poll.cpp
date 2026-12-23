// I/O multiplexing and event descriptors: poll/ppoll, select/pselect6,
// epoll, eventfd, timerfd and signalfd.
#include <kernel/log.h>
#include <kernel/signal.h>
#include <kernel/syscall.h>
#include <kernel/time.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);

using namespace err;
using nstd::RefPtr;

namespace sys {
void set(u32 nr, Fn f);
i64 clock_read(int clk, u64* ns);

namespace {

struct KTimespec {
    i64 sec, nsec;
};
struct KTimeval {
    i64 sec, usec;
};

i64 read_ts(const KTimespec* uts, u64* ns) {
    KTimespec ts;
    if (!copy_from_user(&ts, uts, sizeof(ts))) return -EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000) return -EINVAL;
    *ns = (u64)ts.sec * 1000000000ull + (u64)ts.nsec;
    return 0;
}

void ns_to_ts(u64 ns, KTimespec* ts) {
    ts->sec = (i64)(ns / 1000000000ull);
    ts->nsec = (i64)(ns % 1000000000ull);
}

// ---- temporary signal masks (ppoll, pselect6, epoll_pwait) ---------------------------------------
struct TempMask {
    bool active = false;
    i64 set(const u64* umask, usize sz) {
        if (!umask) return 0;
        if (sz != 8) return -EINVAL;
        u64 m;
        if (!copy_from_user(&m, umask, 8)) return -EFAULT;
        Thread* t = current_thread();
        Process* p = t->process;
        bool irq = p->lock.lock();
        t->saved_sigmask = t->sigmask;
        t->sigmask = m & ~sig::UNBLOCKABLE;
        p->lock.unlock(irq);
        active = true;
        return 0;
    }
    // Interrupted calls keep the temporary mask until the handler has been set up.
    void finish(i64 r) {
        if (!active) return;
        Thread* t = current_thread();
        if (r == -EINTR || r == -ERESTARTNOHAND) {
            t->restore_sigmask = true;
        } else {
            Process* p = t->process;
            bool irq = p->lock.lock();
            t->sigmask = t->saved_sigmask;
            p->lock.unlock(irq);
        }
    }
};

i64 interrupted(u64 deadline) { return deadline ? -EINTR : -ERESTARTNOHAND; }

// ---- poll ----------------------------------------------------------------------------------------
struct PollFd {
    i32 fd;
    i16 events;
    i16 revents;
};

// Generic wait loop: `scan(pt)` returns the number of ready objects.
template <class Scan> i64 poll_wait(Scan scan, u64 deadline, bool forever) {
    WaitQueue self;
    Waiter w;
    for (;;) {
        PollTable pt;
        prepare_to_wait(self, w, true);
        i64 n = scan(&pt);
        if (n != 0) {
            finish_wait(self, w);
            return n;
        }
        if (current_signal_pending()) {
            finish_wait(self, w);
            return interrupted(forever ? 0 : 1);
        }
        if (!forever && time::monotonic_ns() >= deadline) {
            finish_wait(self, w);
            return 0;
        }
        schedule_until(forever ? 0 : deadline);
        finish_wait(self, w);
    }
}

i64 do_poll(PollFd* fds, u32 nfds, u64 deadline, bool forever) {
    auto scan = [&](PollTable* pt) -> i64 {
        i64 count = 0;
        for (u32 i = 0; i < nfds; i++) {
            fds[i].revents = 0;
            if (fds[i].fd < 0) continue;
            RefPtr<File> f = fd_get(fds[i].fd);
            u16 m;
            if (!f) m = POLLNVAL;
            else m = (u16)(f->poll(pt) & ((u16)fds[i].events | POLLERR | POLLHUP));
            fds[i].revents = (i16)m;
            if (m) count++;
        }
        return count;
    };
    if (!forever && deadline == 0) {
        PollTable pt;
        return scan(nullptr);
    }
    return poll_wait(scan, deadline, forever);
}

i64 poll_common(PollFd* ufds, u32 nfds, u64 deadline, bool forever) {
    if (nfds > nofile_limit()) return -EINVAL;
    usize bytes = (usize)nfds * sizeof(PollFd);
    PollFd* k = nfds ? static_cast<PollFd*>(kmalloc(bytes)) : nullptr;
    if (nfds && !k) return -ENOMEM;
    if (nfds && !copy_from_user(k, ufds, bytes)) {
        kfree(k);
        return -EFAULT;
    }
    i64 r = do_poll(k, nfds, deadline, forever);
    if (r >= 0 && nfds) {
        for (u32 i = 0; i < nfds; i++)
            if (!copy_to_user(&ufds[i].revents, &k[i].revents, 2)) {
                r = -EFAULT;
                break;
            }
    }
    kfree(k);
    return r;
}

i64 sys_poll(PollFd* ufds, u32 nfds, int timeout_ms) {
    bool forever = timeout_ms < 0;
    u64 deadline = forever ? 0 : (timeout_ms == 0 ? 0 : time::monotonic_ns() + (u64)timeout_ms * 1000000ull);
    return poll_common(ufds, nfds, deadline, forever);
}

i64 sys_ppoll(PollFd* ufds, u32 nfds, const KTimespec* uts, const u64* umask, usize sz) {
    bool forever = !uts;
    u64 deadline = 0;
    if (uts) {
        u64 ns;
        i64 r = read_ts(uts, &ns);
        if (r < 0) return r;
        deadline = ns ? time::monotonic_ns() + ns : 0;
    }
    TempMask tm;
    i64 r = tm.set(umask, sz);
    if (r < 0) return r;
    r = poll_common(ufds, nfds, deadline, forever);
    tm.finish(r);
    return r;
}

// ---- select --------------------------------------------------------------------------------------
constexpr u32 IN_SET = POLLRDNORM | POLLRDBAND | POLLIN | POLLHUP | POLLERR;
constexpr u32 OUT_SET = POLLWRBAND | POLLWRNORM | POLLOUT | POLLERR;
constexpr u32 EX_SET = POLLPRI;

i64 do_select(int nfds, u64* urd, u64* uwr, u64* uex, u64 deadline, bool forever) {
    if (nfds < 0) return -EINVAL;
    u32 lim = nofile_limit();
    if ((u32)nfds > lim) nfds = (int)lim;
    usize words = ((usize)nfds + 63) / 64;
    usize bytes = words * 8;
    u64* in[3] = {nullptr, nullptr, nullptr};
    u64* out[3] = {nullptr, nullptr, nullptr};
    u64* user[3] = {urd, uwr, uex};
    i64 r = 0;
    for (int k = 0; k < 3 && r == 0; k++) {
        if (!user[k] || !words) continue;
        in[k] = static_cast<u64*>(kzalloc(bytes));
        out[k] = static_cast<u64*>(kzalloc(bytes));
        if (!in[k] || !out[k]) r = -ENOMEM;
        else if (!copy_from_user(in[k], user[k], bytes)) r = -EFAULT;
    }
    // Validate descriptors.
    for (int fd = 0; r == 0 && fd < nfds; fd++) {
        bool want = false;
        for (int k = 0; k < 3; k++)
            if (in[k] && (in[k][fd / 64] >> (fd % 64) & 1)) want = true;
        if (want && !fd_get(fd)) r = -EBADF;
    }
    if (r == 0) {
        auto scan = [&](PollTable* pt) -> i64 {
            i64 count = 0;
            for (int k = 0; k < 3; k++)
                if (out[k]) memset(out[k], 0, bytes);
            for (int fd = 0; fd < nfds; fd++) {
                u64 bit = 1ull << (fd % 64);
                bool rd = in[0] && (in[0][fd / 64] & bit);
                bool wr = in[1] && (in[1][fd / 64] & bit);
                bool ex = in[2] && (in[2][fd / 64] & bit);
                if (!rd && !wr && !ex) continue;
                RefPtr<File> f = fd_get(fd);
                if (!f) continue;
                u32 m = f->poll(pt);
                if (rd && (m & IN_SET)) {
                    out[0][fd / 64] |= bit;
                    count++;
                }
                if (wr && (m & OUT_SET)) {
                    out[1][fd / 64] |= bit;
                    count++;
                }
                if (ex && (m & EX_SET)) {
                    out[2][fd / 64] |= bit;
                    count++;
                }
            }
            return count;
        };
        if (!forever && deadline == 0) r = scan(nullptr);
        else r = poll_wait(scan, deadline, forever);
        if (r >= 0) {
            for (int k = 0; k < 3; k++)
                if (out[k] && !copy_to_user(user[k], out[k], bytes)) r = -EFAULT;
        }
    }
    for (int k = 0; k < 3; k++) {
        kfree(in[k]);
        kfree(out[k]);
    }
    return r;
}

i64 sys_select(int nfds, u64* rd, u64* wr, u64* ex, KTimeval* utv) {
    bool forever = !utv;
    u64 deadline = 0;
    if (utv) {
        KTimeval tv;
        if (!copy_from_user(&tv, utv, sizeof(tv))) return -EFAULT;
        if (tv.sec < 0 || tv.usec < 0 || tv.usec >= 1000000) return -EINVAL;
        u64 ns = (u64)tv.sec * 1000000000ull + (u64)tv.usec * 1000ull;
        deadline = ns ? time::monotonic_ns() + ns : 0;
    }
    i64 r = do_select(nfds, rd, wr, ex, deadline, forever);
    if (utv && r != -EFAULT) {
        // Linux reports the time left.
        u64 now = time::monotonic_ns();
        u64 left = deadline > now ? deadline - now : 0;
        KTimeval tv{(i64)(left / 1000000000ull), (i64)((left % 1000000000ull) / 1000)};
        copy_to_user(utv, &tv, sizeof(tv));
    }
    return r;
}

struct SigmaskArg {
    const u64* ss;
    usize len;
};

i64 sys_pselect6(int nfds, u64* rd, u64* wr, u64* ex, KTimespec* uts, const SigmaskArg* usm) {
    bool forever = !uts;
    u64 deadline = 0;
    if (uts) {
        u64 ns;
        i64 r = read_ts(uts, &ns);
        if (r < 0) return r;
        deadline = ns ? time::monotonic_ns() + ns : 0;
    }
    TempMask tm;
    if (usm) {
        SigmaskArg a;
        if (!copy_from_user(&a, usm, sizeof(a))) return -EFAULT;
        i64 r = tm.set(a.ss, a.len);
        if (r < 0) return r;
    }
    i64 r = do_select(nfds, rd, wr, ex, deadline, forever);
    tm.finish(r);
    if (uts && r != -EFAULT) {
        u64 now = time::monotonic_ns();
        KTimespec ts;
        ns_to_ts(deadline > now ? deadline - now : 0, &ts);
        copy_to_user(uts, &ts, sizeof(ts));
    }
    return r;
}

// ---- epoll ---------------------------------------------------------------------------------------
constexpr u32 EPOLLIN = 0x1, EPOLLPRI = 0x2, EPOLLOUT = 0x4, EPOLLERR = 0x8, EPOLLHUP = 0x10,
              EPOLLRDHUP = 0x2000, EPOLLEXCLUSIVE = 1u << 28, EPOLLWAKEUP = 1u << 29, EPOLLONESHOT = 1u << 30,
              EPOLLET = 1u << 31;

struct NSTD_PACKED EpollEvent {
    u32 events;
    u64 data;
};
static_assert(sizeof(EpollEvent) == 12);

struct EpItem {
    int fd;
    File* file;  // identity only (no reference: closing the descriptor ends the watch)
    u32 events;
    u64 data;
    u32 last_mask = 0;
    u64 last_gen = 0;
    bool disabled = false;
};

// Records the wait queues a File::poll() registers on, to detect wake-ups
// between epoll_wait() calls (edge-triggered mode).
u64 gen_sum(const PollTable& pt, usize from) {
    u64 g = 0;
    for (usize i = from; i < pt.entries.size(); i++) g += __atomic_load_n(&pt.entries[i]->wq->gen, __ATOMIC_ACQUIRE);
    return g;
}

class EpollFile : public File {
public:
    Mutex lock;
    nstd::Vector<EpItem> items;

    EpItem* find(int fd, File* f) {
        for (EpItem& it : items)
            if (it.fd == fd && it.file == f) return &it;
        return nullptr;
    }

    // Collects ready events; `out` may be null (poll of the epoll fd itself).
    // Caller holds `lock`.
    i64 scan(PollTable* pt, EpollEvent* out, int max) {
        i64 n = 0;
        PollTable local;
        PollTable* use = pt ? pt : &local;
        for (usize i = 0; i < items.size();) {
            EpItem& it = items[i];
            RefPtr<File> f = fd_get(it.fd);
            if (!f || f.get() != it.file) {
                // The descriptor was closed: drop the watch like Linux does
                // when the file is released.
                items.erase(i);
                continue;
            }
            i++;
            if (it.disabled) continue;
            usize mark = use->entries.size();
            u32 m = f->poll(use) & (it.events | EPOLLERR | EPOLLHUP);
            u64 g = gen_sum(*use, mark);
            bool report;
            if (it.events & EPOLLET) report = m && ((m & ~it.last_mask) || g != it.last_gen);
            else report = m != 0;
            if (out && report) {
                it.last_mask = m;
                it.last_gen = g;
                if (it.events & EPOLLONESHOT) it.disabled = true;
                out[n].events = m;
                out[n].data = it.data;
                n++;
                if (n >= max) break;
            } else if (!out && report) {
                n++;
            } else if (out) {
                it.last_mask = m;
                it.last_gen = g;
            }
        }
        return n;
    }

    u32 poll(PollTable* pt) override {
        MutexGuard g(lock);
        return scan(pt, nullptr, 0) ? (POLLIN | POLLRDNORM) : 0;
    }
};

i64 epoll_create_common(u32 flags) {
    if (flags & ~O_CLOEXEC) return -EINVAL;
    auto* ep = new EpollFile();
    if (!ep) return -ENOMEM;
    ep->flags = O_RDWR;
    ep->anon_name = nstd::String("anon_inode:[eventpoll]");
    return fd_install(RefPtr<File>::adopt(ep), flags & O_CLOEXEC);
}

i64 sys_epoll_create(int size) { return size <= 0 ? -EINVAL : epoll_create_common(0); }
i64 sys_epoll_create1(u32 flags) { return epoll_create_common(flags); }

EpollFile* as_epoll(File* f) {
    // anon_name identifies epoll instances without RTTI.
    if (!f || f->inode || f->anon_name.view() != nstd::StringView("anon_inode:[eventpoll]")) return nullptr;
    return static_cast<EpollFile*>(f);
}

i64 sys_epoll_ctl(int epfd, int op, int fd, const EpollEvent* uev) {
    RefPtr<File> epf = fd_get(epfd);
    if (!epf) return -EBADF;
    EpollFile* ep = as_epoll(epf.get());
    if (!ep) return -EINVAL;
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (f.get() == epf.get()) return -EINVAL;
    if (f->inode && (S_ISREG(f->inode->mode) || S_ISDIR(f->inode->mode))) return -EPERM;
    EpollEvent ev{};
    if (op != 2 && !copy_from_user(&ev, uev, sizeof(ev))) return -EFAULT;
    MutexGuard g(ep->lock);
    EpItem* it = ep->find(fd, f.get());
    switch (op) {
        case 1: {  // EPOLL_CTL_ADD
            if (it) return -EEXIST;
            EpItem n;
            n.fd = fd;
            n.file = f.get();
            n.events = ev.events & ~(EPOLLEXCLUSIVE | EPOLLWAKEUP);
            n.data = ev.data;
            if (!ep->items.push_back(n)) return -ENOMEM;
            break;
        }
        case 2:  // EPOLL_CTL_DEL
            if (!it) return -ENOENT;
            ep->items.erase((usize)(it - &ep->items[0]));
            break;
        case 3:  // EPOLL_CTL_MOD
            if (!it) return -ENOENT;
            it->events = ev.events & ~(EPOLLEXCLUSIVE | EPOLLWAKEUP);
            it->data = ev.data;
            it->disabled = false;
            it->last_mask = 0;
            it->last_gen = 0;
            break;
        default: return -EINVAL;
    }
    // Wake waiters so that they rescan with the new interest set.
    return 0;
}

i64 epoll_wait_common(int epfd, EpollEvent* uev, int maxevents, u64 deadline, bool forever) {
    if (maxevents <= 0 || maxevents > 0x7fffffff / 12) return -EINVAL;
    RefPtr<File> epf = fd_get(epfd);
    if (!epf) return -EBADF;
    EpollFile* ep = as_epoll(epf.get());
    if (!ep) return -EINVAL;
    int cap = maxevents < 256 ? maxevents : 256;
    auto* buf = static_cast<EpollEvent*>(kmalloc(sizeof(EpollEvent) * (usize)cap));
    if (!buf) return -ENOMEM;
    auto scan = [&](PollTable* pt) -> i64 {
        MutexGuard g(ep->lock);
        return ep->scan(pt, buf, cap);
    };
    i64 r;
    if (!forever && deadline == 0) {
        PollTable pt;
        r = scan(&pt);
    } else {
        r = poll_wait(scan, deadline, forever);
    }
    if (r > 0 && !copy_to_user(uev, buf, sizeof(EpollEvent) * (usize)r)) r = -EFAULT;
    kfree(buf);
    return r;
}

u64 ms_deadline(int timeout, bool* forever) {
    *forever = timeout < 0;
    if (timeout <= 0) return 0;
    return time::monotonic_ns() + (u64)timeout * 1000000ull;
}

i64 sys_epoll_wait(int epfd, EpollEvent* ev, int max, int timeout) {
    bool forever;
    u64 dl = ms_deadline(timeout, &forever);
    return epoll_wait_common(epfd, ev, max, dl, forever);
}

i64 sys_epoll_pwait(int epfd, EpollEvent* ev, int max, int timeout, const u64* umask, usize sz) {
    bool forever;
    u64 dl = ms_deadline(timeout, &forever);
    TempMask tm;
    i64 r = tm.set(umask, sz);
    if (r < 0) return r;
    r = epoll_wait_common(epfd, ev, max, dl, forever);
    tm.finish(r);
    return r;
}

i64 sys_epoll_pwait2(int epfd, EpollEvent* ev, int max, const KTimespec* uts, const u64* umask, usize sz) {
    bool forever = !uts;
    u64 dl = 0;
    if (uts) {
        u64 ns;
        i64 r = read_ts(uts, &ns);
        if (r < 0) return r;
        dl = ns ? time::monotonic_ns() + ns : 0;
    }
    TempMask tm;
    i64 r = tm.set(umask, sz);
    if (r < 0) return r;
    r = epoll_wait_common(epfd, ev, max, dl, forever);
    tm.finish(r);
    return r;
}

// ---- eventfd -------------------------------------------------------------------------------------
class EventFd : public File {
public:
    Spinlock lock{"eventfd"};
    u64 count = 0;
    bool semaphore = false;
    WaitQueue wq;

    i64 read(UBuf buf, usize n, u64*) override {
        if (n < 8) return -EINVAL;
        u64 v = 0;
        for (;;) {
            bool irq = lock.lock();
            if (count) {
                v = semaphore ? 1 : count;
                count -= v;
                lock.unlock(irq);
                break;
            }
            lock.unlock(irq);
            if (flags & O_NONBLOCK) return -EAGAIN;
            int r = wait_event(wq, [&] { return __atomic_load_n(&count, __ATOMIC_ACQUIRE) != 0; });
            if (r == WAIT_INTR) return -ERESTARTSYS;
        }
        wq.wake_all();
        if (!buf.write(0, &v, 8)) return -EFAULT;
        return 8;
    }

    i64 write(UBuf buf, usize n, u64*) override {
        if (n < 8) return -EINVAL;
        u64 v;
        if (!buf.read(0, &v, 8)) return -EFAULT;
        if (v == ~0ull) return -EINVAL;
        for (;;) {
            bool irq = lock.lock();
            if (~0ull - 1 - count >= v) {
                count += v;
                lock.unlock(irq);
                break;
            }
            lock.unlock(irq);
            if (flags & O_NONBLOCK) return -EAGAIN;
            int r = wait_event(wq, [&] { return ~0ull - 1 - __atomic_load_n(&count, __ATOMIC_ACQUIRE) >= v; });
            if (r == WAIT_INTR) return -ERESTARTSYS;
        }
        if (v) wq.wake_all();
        return 8;
    }

    u32 poll(PollTable* pt) override {
        if (pt) pt->add(wq);
        u64 c = __atomic_load_n(&count, __ATOMIC_ACQUIRE);
        u32 m = 0;
        if (c) m |= POLLIN | POLLRDNORM;
        if (c < ~0ull - 1) m |= POLLOUT | POLLWRNORM;
        return m;
    }
};

i64 sys_eventfd2(u32 initval, u32 flags) {
    if (flags & ~(1u | O_NONBLOCK | O_CLOEXEC)) return -EINVAL;
    auto* e = new EventFd();
    if (!e) return -ENOMEM;
    e->count = initval;
    e->semaphore = flags & 1;
    e->flags = O_RDWR | (flags & O_NONBLOCK);
    e->anon_name = nstd::String("anon_inode:[eventfd]");
    return fd_install(RefPtr<File>::adopt(e), flags & O_CLOEXEC);
}
i64 sys_eventfd(u32 initval) { return sys_eventfd2(initval, 0); }

// ---- timerfd -------------------------------------------------------------------------------------
struct KItimerspec {
    KTimespec interval, value;
};

class TimerFd : public File {
public:
    Spinlock lock{"timerfd"};
    Timer timer;
    int clockid = 1;
    u64 expirations = 0;
    u64 interval = 0;
    u64 deadline = 0;  // monotonic; 0 = disarmed
    WaitQueue wq;

    static void fire(Timer* t) {
        auto* self = static_cast<TimerFd*>(t->ctx);
        bool irq = self->lock.lock();
        self->expirations++;
        if (self->interval) {
            u64 now = time::monotonic_ns();
            u64 next = self->deadline + self->interval;
            if (next <= now) {
                u64 missed = (now - self->deadline) / self->interval;
                self->expirations += missed;
                next = self->deadline + (missed + 1) * self->interval;
            }
            self->deadline = next;
            timers::arm(t, next);
        } else {
            self->deadline = 0;
        }
        self->lock.unlock(irq);
        self->wq.wake_all();
    }

    void disarm() {
        bool irq = lock.lock();
        interval = 0;
        deadline = 0;
        lock.unlock(irq);
        timers::cancel(&timer);
        timers::cancel(&timer);
    }

    ~TimerFd() override { disarm(); }

    i64 read(UBuf buf, usize n, u64*) override {
        if (n < 8) return -EINVAL;
        u64 v;
        for (;;) {
            bool irq = lock.lock();
            v = expirations;
            expirations = 0;
            lock.unlock(irq);
            if (v) break;
            if (flags & O_NONBLOCK) return -EAGAIN;
            int r = wait_event(wq, [&] { return __atomic_load_n(&expirations, __ATOMIC_ACQUIRE) != 0; });
            if (r == WAIT_INTR) return -ERESTARTSYS;
        }
        if (!buf.write(0, &v, 8)) return -EFAULT;
        return 8;
    }

    u32 poll(PollTable* pt) override {
        if (pt) pt->add(wq);
        return __atomic_load_n(&expirations, __ATOMIC_ACQUIRE) ? (POLLIN | POLLRDNORM) : 0;
    }
};

TimerFd* as_timerfd(File* f) {
    if (!f || f->inode || f->anon_name.view() != nstd::StringView("anon_inode:[timerfd]")) return nullptr;
    return static_cast<TimerFd*>(f);
}

i64 sys_timerfd_create(int clockid, u32 flags) {
    if (clockid != 0 && clockid != 1 && clockid != 7 && clockid != 8 && clockid != 9) return -EINVAL;
    if (flags & ~(O_NONBLOCK | O_CLOEXEC)) return -EINVAL;
    auto* t = new TimerFd();
    if (!t) return -ENOMEM;
    t->clockid = clockid;
    t->timer.fn = TimerFd::fire;
    t->timer.ctx = t;
    t->flags = O_RDWR | (flags & O_NONBLOCK);
    t->anon_name = nstd::String("anon_inode:[timerfd]");
    return fd_install(RefPtr<File>::adopt(t), flags & O_CLOEXEC);
}

void timerfd_current(TimerFd* t, KItimerspec* out) {
    bool irq = t->lock.lock();
    u64 dl = t->deadline, iv = t->interval;
    t->lock.unlock(irq);
    u64 now = time::monotonic_ns();
    ns_to_ts(dl > now ? dl - now : (dl ? 1 : 0), &out->value);
    ns_to_ts(iv, &out->interval);
}

i64 sys_timerfd_settime(int fd, int flags, const KItimerspec* unew, KItimerspec* uold) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    TimerFd* t = as_timerfd(f.get());
    if (!t) return -EINVAL;
    if (flags & ~3) return -EINVAL;  // TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET
    KItimerspec n;
    if (!copy_from_user(&n, unew, sizeof(n))) return -EFAULT;
    u64 value, interval;
    i64 r = read_ts(&unew->value, &value);
    if (r < 0) return r;
    r = read_ts(&unew->interval, &interval);
    if (r < 0) return r;
    KItimerspec old;
    timerfd_current(t, &old);
    t->disarm();
    bool irq = t->lock.lock();
    t->expirations = 0;
    t->lock.unlock(irq);
    if (value) {
        u64 now = time::monotonic_ns();
        u64 dl;
        if (flags & 1) {
            bool realtime = t->clockid == 0 || t->clockid == 8;
            if (realtime) {
                u64 rt = time::realtime_ns();
                dl = value > rt ? now + (value - rt) : now;
            } else {
                dl = value > now ? value : now;
            }
        } else {
            dl = now + value;
        }
        irq = t->lock.lock();
        t->deadline = dl ? dl : 1;
        t->interval = interval;
        t->lock.unlock(irq);
        timers::arm(&t->timer, t->deadline);
    }
    if (uold && !copy_to_user(uold, &old, sizeof(old))) return -EFAULT;
    return 0;
}

i64 sys_timerfd_gettime(int fd, KItimerspec* ucur) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    TimerFd* t = as_timerfd(f.get());
    if (!t) return -EINVAL;
    KItimerspec cur;
    timerfd_current(t, &cur);
    return copy_to_user(ucur, &cur, sizeof(cur)) ? 0 : -EFAULT;
}

// ---- signalfd ------------------------------------------------------------------------------------
class SignalFd : public File {
public:
    u64 mask = 0;

    i64 read(UBuf buf, usize n, u64*) override {
        if (n < 128) return -EINVAL;
        usize done = 0;
        Process* p = current_process();
        while (done + 128 <= n) {
            sig::SigInfo si;
            int s = sig::dequeue_from(__atomic_load_n(&mask, __ATOMIC_RELAXED), &si);
            if (!s) {
                if (done) break;
                if (flags & O_NONBLOCK) return -EAGAIN;
                Thread* t = current_thread();
                int r = wait_event(p->signalfd_wq, [&] {
                    u64 pend = __atomic_load_n(&t->sigpending, __ATOMIC_RELAXED) |
                               __atomic_load_n(&p->shared_sigpending, __ATOMIC_RELAXED);
                    return (pend & mask) != 0;
                });
                if (r == WAIT_INTR) return -ERESTARTSYS;
                continue;
            }
            u8 out[128];
            memset(out, 0, sizeof(out));
            auto w32 = [&](int off, u32 v) { memcpy(out + off, &v, 4); };
            auto w64 = [&](int off, u64 v) { memcpy(out + off, &v, 8); };
            w32(0, (u32)si.signo);
            w32(4, (u32)si.errno_);
            w32(8, (u32)si.code);
            w32(12, (u32)si.pid);
            w32(16, si.uid);
            w32(20, (u32)si.fd);
            w32(24, (u32)si.timerid);
            w32(28, (u32)si.band);
            w32(32, (u32)si.overrun);
            w32(40, (u32)si.status);
            w32(44, (u32)si.value);
            w64(48, si.value);
            w64(56, (u64)si.utime);
            w64(64, (u64)si.stime);
            w64(72, si.addr);
            if (!buf.write(done, out, 128)) return done ? (i64)done : -EFAULT;
            done += 128;
        }
        return (i64)done;
    }

    u32 poll(PollTable* pt) override {
        Thread* t = current_thread();
        Process* p = t->process;
        if (pt) pt->add(p->signalfd_wq);
        u64 pend = __atomic_load_n(&t->sigpending, __ATOMIC_RELAXED) |
                   __atomic_load_n(&p->shared_sigpending, __ATOMIC_RELAXED);
        return (pend & mask) ? (POLLIN | POLLRDNORM) : 0;
    }
};

i64 sys_signalfd4(int fd, const u64* umask, usize sz, u32 flags) {
    if (sz != 8) return -EINVAL;
    if (flags & ~(O_NONBLOCK | O_CLOEXEC)) return -EINVAL;
    u64 m;
    if (!copy_from_user(&m, umask, 8)) return -EFAULT;
    m &= ~sig::UNBLOCKABLE;
    if (fd != -1) {
        RefPtr<File> f = fd_get(fd);
        if (!f) return -EBADF;
        if (f->inode || f->anon_name.view() != nstd::StringView("anon_inode:[signalfd]")) return -EINVAL;
        __atomic_store_n(&static_cast<SignalFd*>(f.get())->mask, m, __ATOMIC_RELAXED);
        return fd;
    }
    auto* s = new SignalFd();
    if (!s) return -ENOMEM;
    s->mask = m;
    s->flags = O_RDONLY | (flags & O_NONBLOCK);
    s->anon_name = nstd::String("anon_inode:[signalfd]");
    return fd_install(RefPtr<File>::adopt(s), flags & O_CLOEXEC);
}
i64 sys_signalfd(int fd, const u64* umask, usize sz) { return sys_signalfd4(fd, umask, sz, 0); }

}  // namespace

void register_poll() {
    set(7, &Wrap<sys_poll>::call);
    set(23, &Wrap<sys_select>::call);
    set(213, &Wrap<sys_epoll_create>::call);
    set(232, &Wrap<sys_epoll_wait>::call);
    set(233, &Wrap<sys_epoll_ctl>::call);
    set(270, &Wrap<sys_pselect6>::call);
    set(271, &Wrap<sys_ppoll>::call);
    set(281, &Wrap<sys_epoll_pwait>::call);
    set(282, &Wrap<sys_signalfd>::call);
    set(283, &Wrap<sys_timerfd_create>::call);
    set(284, &Wrap<sys_eventfd>::call);
    set(286, &Wrap<sys_timerfd_settime>::call);
    set(287, &Wrap<sys_timerfd_gettime>::call);
    set(289, &Wrap<sys_signalfd4>::call);
    set(290, &Wrap<sys_eventfd2>::call);
    set(291, &Wrap<sys_epoll_create1>::call);
    set(441, &Wrap<sys_epoll_pwait2>::call);
}

}  // namespace sys
