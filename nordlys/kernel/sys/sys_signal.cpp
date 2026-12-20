// Signal system calls: sigaction, masks, kill family, sigtimedwait,
// sigsuspend, sigaltstack, alarm and interval timers.
#include <kernel/log.h>
#include <kernel/signal.h>
#include <kernel/syscall.h>
#include <kernel/time.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);

using namespace err;
using sig::SigInfo;
using sig::KSigAction;

namespace sys {
void set(u32 nr, Fn f);

// rt_sigtimedwait() core shared with the i386 layer: waits for a signal in
// `set`; `timeout_ns` nullptr = no timeout, 0 = poll. Returns the signal
// number, -EAGAIN on timeout or -EINTR when another signal arrived.
i64 do_sigtimedwait(u64 set, const u64* timeout_ns, SigInfo* info) {
    set &= ~sig::UNBLOCKABLE;
    u64 deadline = 0;
    bool poll = false;
    if (timeout_ns) {
        if (*timeout_ns == 0) poll = true;
        else deadline = time::monotonic_ns() + *timeout_ns;
    }
    int s = sig::dequeue_from(set, info);
    if (!s && !poll) {
        Thread* t = current_thread();
        Process* p = t->process;
        // Temporarily unblock the awaited signals so that they wake us.
        bool irq = p->lock.lock();
        // real_blocked keeps them "blocked" for the generation-time ignore
        // check (an ignored signal that is waited for must still queue).
        u64 saved = t->sigmask;
        t->real_blocked = saved | set;
        t->sigmask &= ~set;
        p->lock.unlock(irq);
        WaitQueue wq;
        int r = wait_event(wq, [] { return false; }, true, deadline);
        irq = p->lock.lock();
        t->sigmask = saved;
        t->real_blocked = 0;
        p->lock.unlock(irq);
        s = sig::dequeue_from(set, info);
        if (!s) return r == WAIT_TIMEOUT ? -EAGAIN : -EINTR;
    }
    if (!s) return -EAGAIN;
    return s;
}

namespace {

struct KTimespec {
    i64 sec, nsec;
};
struct KTimeval {
    i64 sec, usec;
};
struct KItimerval {
    KTimeval interval, value;
};

bool valid_signo(int s) { return s >= 1 && s <= sig::NSIG; }

// ---- sigaction / masks -----------------------------------------------------------------------
i64 sys_rt_sigaction(int s, const KSigAction* uact, KSigAction* uold, usize sz) {
    if (sz != 8) return -EINVAL;
    if (!valid_signo(s)) return -EINVAL;
    KSigAction n;
    if (uact) {
        if (s == sig::SIGKILL || s == sig::SIGSTOP) return -EINVAL;
        if (!copy_from_user(&n, uact, sizeof(n))) return -EFAULT;
        n.mask &= ~sig::UNBLOCKABLE;
    }
    Process* p = current_process();
    sig::SignalHandlers* h = p->sighand;
    KSigAction old;
    bool irq = h->lock.lock();
    old = h->action[s - 1];
    if (uact) h->action[s - 1] = n;
    h->lock.unlock(irq);
    if (uact && (n.handler == sig::SIG_IGN || (n.handler == sig::SIG_DFL && sig::default_ignored(s))))
        sig::discard_pending(p, s);
    if (uold && !copy_to_user(uold, &old, sizeof(old))) return -EFAULT;
    return 0;
}

i64 sys_rt_sigprocmask(int how, const u64* uset, u64* uold, usize sz) {
    if (sz != 8) return -EINVAL;
    Thread* t = current_thread();
    Process* p = t->process;
    u64 n = 0;
    if (uset) {
        if (how < 0 || how > 2) return -EINVAL;
        if (!copy_from_user(&n, uset, 8)) return -EFAULT;
    }
    bool irq = p->lock.lock();
    u64 old = t->sigmask;
    if (uset) {
        if (how == 0) t->sigmask |= n;        // SIG_BLOCK
        else if (how == 1) t->sigmask &= ~n;  // SIG_UNBLOCK
        else t->sigmask = n;                  // SIG_SETMASK
        t->sigmask &= ~sig::UNBLOCKABLE;
    }
    p->lock.unlock(irq);
    if (uold && !copy_to_user(uold, &old, 8)) return -EFAULT;
    return 0;
}

i64 sys_rt_sigreturn() { return sig::rt_sigreturn(frame()); }

i64 sys_rt_sigpending(u64* uset, usize sz) {
    if (sz > 8) return -EINVAL;
    Thread* t = current_thread();
    Process* p = t->process;
    bool irq = p->lock.lock();
    u64 pend = (t->sigpending | p->shared_sigpending) & t->sigmask;
    p->lock.unlock(irq);
    return copy_to_user(uset, &pend, sz) ? 0 : -EFAULT;
}

i64 timespec_to_ns(const KTimespec* uts, u64* out) {
    KTimespec ts;
    if (!copy_from_user(&ts, uts, sizeof(ts))) return -EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000) return -EINVAL;
    *out = (u64)ts.sec * 1000000000ull + (u64)ts.nsec;
    return 0;
}

i64 sys_rt_sigtimedwait(const u64* uset, u8* uinfo, const KTimespec* uts, usize sz) {
    if (sz != 8) return -EINVAL;
    u64 set;
    if (!copy_from_user(&set, uset, 8)) return -EFAULT;
    u64 ns = 0;
    if (uts) {
        i64 r = timespec_to_ns(uts, &ns);
        if (r < 0) return r;
    }
    SigInfo info;
    i64 s = do_sigtimedwait(set, uts ? &ns : nullptr, &info);
    if (s > 0 && uinfo) {
        u8 buf[128];
        sig::siginfo_to_user64(info, buf);
        if (!copy_to_user(uinfo, buf, sizeof(buf))) return -EFAULT;
    }
    return s;
}

i64 sys_rt_sigsuspend(const u64* umask, usize sz) {
    if (sz != 8) return -EINVAL;
    u64 m;
    if (!copy_from_user(&m, umask, 8)) return -EFAULT;
    Thread* t = current_thread();
    Process* p = t->process;
    bool irq = p->lock.lock();
    t->saved_sigmask = t->sigmask;
    t->restore_sigmask = true;
    t->sigmask = m & ~sig::UNBLOCKABLE;
    p->lock.unlock(irq);
    WaitQueue wq;
    wait_event(wq, [] { return false; }, true);
    return -ERESTARTNOHAND;
}

i64 sys_pause() {
    WaitQueue wq;
    wait_event(wq, [] { return false; }, true);
    return -ERESTARTNOHAND;
}

struct KStack {
    u64 sp;
    i32 flags;
    i32 pad;
    u64 size;
};

i64 sys_sigaltstack(const KStack* uss, KStack* uoss) {
    Thread* t = current_thread();
    u64 sp = frame()->rsp;
    bool on = t->altstack_size && sp > t->altstack_sp && sp - t->altstack_sp <= t->altstack_size;
    KStack old{};
    old.sp = t->altstack_sp;
    old.size = t->altstack_size;
    old.flags = on ? sig::SS_ONSTACK : (i32)(t->altstack_flags & sig::SS_DISABLE);
    if (uss) {
        KStack n;
        if (!copy_from_user(&n, uss, sizeof(n))) return -EFAULT;
        if (on) return -EPERM;
        u32 mode = (u32)n.flags & ~0x80000000u;  // SS_AUTODISARM accepted
        if (mode != 0 && mode != (u32)sig::SS_DISABLE && mode != (u32)sig::SS_ONSTACK) return -EINVAL;
        if (mode == (u32)sig::SS_DISABLE) {
            t->altstack_sp = 0;
            t->altstack_size = 0;
            t->altstack_flags = sig::SS_DISABLE;
        } else {
            if (n.size < 2048) return -ENOMEM;  // MINSIGSTKSZ
            t->altstack_sp = n.sp;
            t->altstack_size = n.size;
            t->altstack_flags = 0;
        }
    }
    if (uoss && !copy_to_user(uoss, &old, sizeof(old))) return -EFAULT;
    return 0;
}

// ---- kill family -------------------------------------------------------------------------------
bool may_signal(Process* target, int s) {
    Process* self = current_process();
    const Credentials& c = self->cred;
    if (c.euid == 0 || target == self) return true;
    const Credentials& tc = target->cred;
    if (c.uid == tc.uid || c.uid == tc.suid || c.euid == tc.uid || c.euid == tc.suid) return true;
    return s == sig::SIGCONT && target->sid == self->sid;
}

SigInfo user_info(int s, int code) {
    Process* self = current_process();
    SigInfo si;
    si.signo = s;
    si.code = code;
    si.pid = self->pid;
    si.uid = self->cred.uid;
    return si;
}

Process* get_process(i32 pid) {
    MutexGuard g(proc::g_tree_lock);
    Process* p = proc::find(pid);
    if (!p || p->reaped || p->is_kernel) return nullptr;
    proc::get(p);
    return p;
}

i64 sys_kill(i32 pid, int s) {
    if (s < 0 || s > sig::NSIG) return -EINVAL;
    SigInfo si = user_info(s, sig::SI_USER);
    if (pid > 0) {
        Process* p = get_process(pid);
        if (!p) return -ESRCH;
        i64 r = 0;
        if (!may_signal(p, s)) r = -EPERM;
        else if (s) r = sig::send_process(p, s, &si);
        proc::put(p);
        return r;
    }
    if (pid == (i32)0x80000000) return -ESRCH;
    Process* self = current_process();
    nstd::Vector<Process*> targets;
    {
        MutexGuard g(proc::g_tree_lock);
        i32 pg = pid == 0 ? self->pgid : -pid;
        for (Process* p : proc::g_all) {
            if (p->is_kernel || p->reaped) continue;
            if (pid == -1) {
                if (p->pid == 1 || p == self) continue;
            } else if (p->pgid != pg) {
                continue;
            }
            proc::get(p);
            if (!targets.push_back(p)) {
                proc::put(p);
                break;
            }
        }
    }
    int sent = 0, denied = 0;
    for (Process* p : targets) {
        if (may_signal(p, s)) {
            if (s) sig::send_process(p, s, &si);
            sent++;
        } else {
            denied++;
        }
        proc::put(p);
    }
    if (!sent && !denied) return -ESRCH;
    return sent ? 0 : -EPERM;
}

i64 sys_tgkill(i32 tgid, i32 tid, int s) {
    if (tgid <= 0 || tid <= 0 || s < 0 || s > sig::NSIG) return -EINVAL;
    Process* p = get_process(tgid);
    if (!p) return -ESRCH;
    SigInfo si = user_info(s, sig::SI_TKILL);
    i64 r = may_signal(p, s) ? sig::send_tid(p, (u32)tid, s, &si) : -EPERM;
    proc::put(p);
    return r;
}

Process* owner_of_tid(i32 tid) {
    MutexGuard g(proc::g_tree_lock);
    for (Process* p : proc::g_all) {
        if (p->is_kernel || p->zombie) continue;
        bool has = false;
        bool irq = p->lock.lock();
        for (Thread* t : p->threads)
            if ((i32)t->tid == tid) {
                has = true;
                break;
            }
        p->lock.unlock(irq);
        if (has) {
            proc::get(p);
            return p;
        }
    }
    return nullptr;
}

i64 sys_tkill(i32 tid, int s) {
    if (tid <= 0 || s < 0 || s > sig::NSIG) return -EINVAL;
    Process* p = owner_of_tid(tid);
    if (!p) return -ESRCH;
    SigInfo si = user_info(s, sig::SI_TKILL);
    i64 r = may_signal(p, s) ? sig::send_tid(p, (u32)tid, s, &si) : -EPERM;
    proc::put(p);
    return r;
}

i64 read_user_siginfo(int s, const u8* uinfo, i32 target_pid, SigInfo* out) {
    u8 buf[128];
    if (!copy_from_user(buf, uinfo, sizeof(buf))) return -EFAULT;
    SigInfo si;
    si.signo = s;
    memcpy(&si.errno_, buf + 4, 4);
    memcpy(&si.code, buf + 8, 4);
    memcpy(&si.pid, buf + 16, 4);
    memcpy(&si.uid, buf + 20, 4);
    memcpy(&si.value, buf + 24, 8);
    // Only the kernel may send signals that look like kill() or kernel ones.
    if ((si.code >= 0 || si.code == sig::SI_TKILL) && target_pid != current_process()->pid) return -EPERM;
    *out = si;
    return 0;
}

i64 sys_rt_sigqueueinfo(i32 tgid, int s, const u8* uinfo) {
    if (!valid_signo(s)) return -EINVAL;
    SigInfo si;
    i64 r = read_user_siginfo(s, uinfo, tgid, &si);
    if (r < 0) return r;
    Process* p = get_process(tgid);
    if (!p) return -ESRCH;
    r = may_signal(p, s) ? sig::send_process(p, s, &si) : -EPERM;
    proc::put(p);
    return r;
}

i64 sys_rt_tgsigqueueinfo(i32 tgid, i32 tid, int s, const u8* uinfo) {
    if (tgid <= 0 || tid <= 0 || !valid_signo(s)) return -EINVAL;
    SigInfo si;
    i64 r = read_user_siginfo(s, uinfo, tgid, &si);
    if (r < 0) return r;
    Process* p = get_process(tgid);
    if (!p) return -ESRCH;
    r = may_signal(p, s) ? sig::send_tid(p, (u32)tid, s, &si) : -EPERM;
    proc::put(p);
    return r;
}

i64 sys_restart_syscall() {
    Thread* t = current_thread();
    auto fn = t->restart_fn;
    t->restart_fn = nullptr;
    return fn ? fn(t) : -EINTR;
}

// ---- alarm / interval timers (ITIMER_REAL) ------------------------------------------------------
Mutex g_itimer_lock;

void alarm_fire(Timer* tm) {
    Process* p = static_cast<Process*>(tm->ctx);
    SigInfo si;
    si.signo = sig::SIGALRM;
    si.code = sig::SI_KERNEL;
    sig::send_process(p, sig::SIGALRM, &si);
    u64 iv = __atomic_load_n(&p->itimer_interval_ns, __ATOMIC_ACQUIRE);
    if (iv) {
        u64 now = time::monotonic_ns();
        u64 next = tm->deadline + iv;
        if (next <= now) next = now + iv;
        p->alarm_deadline = next;
        timers::arm(tm, next);
    } else {
        p->alarm_deadline = 0;
    }
}

// Sets ITIMER_REAL; returns the previous remaining time and interval.
void set_real_timer(u64 value_ns, u64 interval_ns, u64* old_value, u64* old_interval) {
    Process* p = current_process();
    MutexGuard g(g_itimer_lock);
    __atomic_store_n(&p->itimer_interval_ns, 0, __ATOMIC_RELEASE);
    timers::cancel(&p->alarm_timer);
    timers::cancel(&p->alarm_timer);
    u64 now = time::monotonic_ns();
    u64 dl = p->alarm_deadline;
    if (old_value) *old_value = dl > now ? dl - now : 0;
    if (old_interval) *old_interval = p->itimer_interval_saved;
    p->itimer_interval_saved = interval_ns;
    if (value_ns) {
        p->alarm_timer.fn = alarm_fire;
        p->alarm_timer.ctx = p;
        p->alarm_deadline = now + value_ns;
        __atomic_store_n(&p->itimer_interval_ns, interval_ns, __ATOMIC_RELEASE);
        timers::arm(&p->alarm_timer, p->alarm_deadline);
    } else {
        p->alarm_deadline = 0;
        p->itimer_interval_saved = 0;
    }
}

void get_real_timer(u64* value, u64* interval) {
    Process* p = current_process();
    MutexGuard g(g_itimer_lock);
    u64 now = time::monotonic_ns();
    u64 dl = p->alarm_deadline;
    *value = dl > now ? dl - now : 0;
    *interval = p->itimer_interval_saved;
}

u64 tv_to_ns(const KTimeval& tv) { return (u64)tv.sec * 1000000000ull + (u64)tv.usec * 1000ull; }
void ns_to_tv(u64 ns, KTimeval* tv) {
    tv->sec = (i64)(ns / 1000000000ull);
    tv->usec = (i64)((ns % 1000000000ull) / 1000);
}

i64 sys_alarm(u32 seconds) {
    u64 old;
    set_real_timer((u64)seconds * 1000000000ull, 0, &old, nullptr);
    u64 secs = old / 1000000000ull;
    u64 rem = old % 1000000000ull;
    if ((secs == 0 && rem) || rem >= 500000000ull) secs++;
    return (i64)secs;
}

i64 sys_getitimer(int which, KItimerval* u) {
    KItimerval v{};
    if (which == 0) {
        u64 val, iv;
        get_real_timer(&val, &iv);
        ns_to_tv(val, &v.value);
        ns_to_tv(iv, &v.interval);
    } else if (which != 1 && which != 2) {
        return -EINVAL;
    }
    return copy_to_user(u, &v, sizeof(v)) ? 0 : -EFAULT;
}

i64 sys_setitimer(int which, const KItimerval* unew, KItimerval* uold) {
    KItimerval n{}, o{};
    if (unew && !copy_from_user(&n, unew, sizeof(n))) return -EFAULT;
    if (n.value.usec < 0 || n.value.usec >= 1000000 || n.interval.usec < 0 || n.interval.usec >= 1000000 ||
        n.value.sec < 0 || n.interval.sec < 0)
        return -EINVAL;
    if (which == 0) {
        u64 ov, oi;
        set_real_timer(tv_to_ns(n.value), tv_to_ns(n.interval), &ov, &oi);
        ns_to_tv(ov, &o.value);
        ns_to_tv(oi, &o.interval);
    } else if (which == 1 || which == 2) {
        // ITIMER_VIRTUAL / ITIMER_PROF are not implemented: only disarming succeeds.
        if (n.value.sec || n.value.usec) return -EINVAL;
    } else {
        return -EINVAL;
    }
    if (uold && !copy_to_user(uold, &o, sizeof(o))) return -EFAULT;
    return 0;
}

}  // namespace

void register_signal() {
    set(13, &Wrap<sys_rt_sigaction>::call);
    set(14, &Wrap<sys_rt_sigprocmask>::call);
    set(15, &Wrap<sys_rt_sigreturn>::call);
    set(34, &Wrap<sys_pause>::call);
    set(36, &Wrap<sys_getitimer>::call);
    set(37, &Wrap<sys_alarm>::call);
    set(38, &Wrap<sys_setitimer>::call);
    set(62, &Wrap<sys_kill>::call);
    set(127, &Wrap<sys_rt_sigpending>::call);
    set(128, &Wrap<sys_rt_sigtimedwait>::call);
    set(129, &Wrap<sys_rt_sigqueueinfo>::call);
    set(130, &Wrap<sys_rt_sigsuspend>::call);
    set(131, &Wrap<sys_sigaltstack>::call);
    set(200, &Wrap<sys_tkill>::call);
    set(219, &Wrap<sys_restart_syscall>::call);
    set(234, &Wrap<sys_tgkill>::call);
    set(297, &Wrap<sys_rt_tgsigqueueinfo>::call);
}

}  // namespace sys
