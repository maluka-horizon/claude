// TTY core: N_TTY-style line discipline, job control, console driver.
#include <kernel/drivers/serial.h>
#include <kernel/interrupts.h>
#include <kernel/fbcon.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/time.h>
#include <kernel/tty.h>
#include <kernel/vm.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);

using namespace err;
using namespace tio;

namespace tty {

namespace {

Tty* g_console = nullptr;
WaitQueue g_worker_wq;
volatile bool g_work_pending = false;
nstd::Vector<Tty*>* g_ttys;
Spinlock g_ttys_lock("ttys");

void default_termios(KTermios& t) {
    t.c_iflag = ICRNL | IXON | IUTF8;
    t.c_oflag = OPOST | ONLCR;
    t.c_cflag = B38400 | CS8 | CREAD | HUPCL;
    t.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN;
    t.c_line = 0;
    memset(t.c_cc, 0, sizeof(t.c_cc));
    t.c_cc[VINTR] = 3;
    t.c_cc[VQUIT] = 0x1c;
    t.c_cc[VERASE] = 0x7f;
    t.c_cc[VKILL] = 0x15;
    t.c_cc[VEOF] = 4;
    t.c_cc[VTIME] = 0;
    t.c_cc[VMIN] = 1;
    t.c_cc[VSTART] = 0x11;
    t.c_cc[VSTOP] = 0x13;
    t.c_cc[VSUSP] = 0x1a;
    t.c_cc[VREPRINT] = 0x12;
    t.c_cc[VDISCARD] = 0x0f;
    t.c_cc[VWERASE] = 0x17;
    t.c_cc[VLNEXT] = 0x16;
    t.ispeed = t.ospeed = 38400;
}

// ---- output ------------------------------------------------------------------
void output_locked(Tty* t, const u8* data, usize n) {
    if (!t->driver) return;
    if (!(t->termios.c_oflag & OPOST)) {
        t->driver->write(t, data, n);
        return;
    }
    u8 tmp[512];
    usize k = 0;
    for (usize i = 0; i < n; i++) {
        u8 c = data[i];
        if (c == '\n' && (t->termios.c_oflag & ONLCR)) {
            tmp[k++] = '\r';
            tmp[k++] = '\n';
            t->column = 0;
        } else if (c == '\r' && (t->termios.c_oflag & OCRNL)) {
            tmp[k++] = '\n';
            t->column = 0;
        } else {
            tmp[k++] = c;
            if (c == '\r') t->column = 0;
            else if (c == '\b') {
                if (t->column) t->column--;
            } else if (c >= 0x20 && (c & 0xC0) != 0x80) t->column++;
        }
        if (k >= sizeof(tmp) - 2) {
            t->driver->write(t, tmp, k);
            k = 0;
        }
    }
    if (k) t->driver->write(t, tmp, k);
}

void echo_str(Tty* t, const char* s, usize n) {
    MutexGuard g(t->out_lock);
    output_locked(t, reinterpret_cast<const u8*>(s), n);
}

void echo_char(Tty* t, u8 c) {
    if (!(t->termios.c_lflag & ECHO)) return;
    if ((t->termios.c_lflag & ECHOCTL) && c < 0x20 && c != '\n' && c != '\t' && c != '\r') {
        char s[2] = {'^', (char)(c + 0x40)};
        echo_str(t, s, 2);
    } else if (c == 0x7f && (t->termios.c_lflag & ECHOCTL)) {
        echo_str(t, "^?", 2);
    } else {
        echo_str(t, reinterpret_cast<const char*>(&c), 1);
    }
}

// ---- input buffer --------------------------------------------------------------
void buf_put(Tty* t, u8 c) {
    if (t->buf_count >= t->buf_cap) return;
    t->buf[(t->buf_head + t->buf_count) % t->buf_cap] = c;
    t->buf_count++;
    t->produced++;
}

void push_bound(Tty* t, bool eof) {
    if (t->nbounds < 64) {
        t->bounds[t->nbounds] = t->produced;
        t->bound_eof[t->nbounds] = eof;
        t->nbounds++;
    }
}

void push_line(Tty* t, bool eof) {
    for (usize i = 0; i < t->line_len; i++) buf_put(t, t->line[i]);
    t->line_len = 0;
    push_bound(t, eof);
}

void flush_input(Tty* t) {
    t->buf_head = 0;
    t->buf_count = 0;
    t->consumed = t->produced = 0;
    t->nbounds = 0;
    t->line_len = 0;
}

usize char_width(u8 c, Tty* t) {
    if (c == '\t') return 8 - (t->column % 8);  // approximation
    if (c < 0x20 || c == 0x7f) return (t->termios.c_lflag & ECHOCTL) ? 2 : 0;
    if ((c & 0xC0) == 0x80) return 0;  // UTF-8 continuation
    return 1;
}

// Removes the last character of the edit line; echoes the erase.
bool erase_one(Tty* t) {
    if (!t->line_len) return false;
    usize n = t->line_len;
    // UTF-8: remove continuation bytes together with the lead byte.
    usize start = n - 1;
    if (t->termios.c_iflag & IUTF8)
        while (start > 0 && (t->line[start] & 0xC0) == 0x80) start--;
    usize w = 0;
    for (usize i = start; i < n; i++) w += char_width(t->line[i], t);
    if (t->line[start] == '\t') w = 1;
    t->line_len = start;
    if ((t->termios.c_lflag & ECHO) && (t->termios.c_lflag & ECHOE)) {
        for (usize i = 0; i < w; i++) echo_str(t, "\b \b", 3);
    }
    return true;
}

void isig(Tty* t, int signo, u8 c) {
    if (!(t->termios.c_lflag & NOFLSH)) flush_input(t);
    echo_char(t, c);
    if (t->pgrp > 0) {
        sig::SigInfo si;
        si.signo = signo;
        si.code = sig::SI_KERNEL;
        sig::send_group(t->pgrp, signo, &si);
    }
}

void ldisc_char(Tty* t, u8 c) {
    KTermios& tm = t->termios;
    u32 lf = tm.c_lflag;
    if (tm.c_iflag & ISTRIP) c &= 0x7f;
    if (t->lnext) {
        t->lnext = false;
        if (lf & ICANON) {
            if (t->line_len < sizeof(t->line) - 1) t->line[t->line_len++] = c;
        } else {
            buf_put(t, c);
        }
        echo_char(t, c);
        return;
    }
    if (lf & ISIG) {
        if (c == tm.c_cc[VINTR] && c) return isig(t, sig::SIGINT, c);
        if (c == tm.c_cc[VQUIT] && c) return isig(t, sig::SIGQUIT, c);
        if (c == tm.c_cc[VSUSP] && c) return isig(t, sig::SIGTSTP, c);
    }
    if (c == '\r') {
        if (tm.c_iflag & IGNCR) return;
        if (tm.c_iflag & ICRNL) c = '\n';
    } else if (c == '\n' && (tm.c_iflag & INLCR)) {
        c = '\r';
    }
    if (lf & ICANON) {
        if ((lf & IEXTEN) && c == tm.c_cc[VLNEXT] && c) {
            t->lnext = true;
            if (lf & ECHO) echo_str(t, "^\b", 2);
            return;
        }
        if (c == tm.c_cc[VERASE] && c) {
            erase_one(t);
            return;
        }
        if ((lf & IEXTEN) && c == tm.c_cc[VWERASE] && c) {
            while (t->line_len && (t->line[t->line_len - 1] == ' ' || t->line[t->line_len - 1] == '\t'))
                erase_one(t);
            while (t->line_len && t->line[t->line_len - 1] != ' ' && t->line[t->line_len - 1] != '\t')
                erase_one(t);
            return;
        }
        if (c == tm.c_cc[VKILL] && c) {
            while (erase_one(t)) {
            }
            return;
        }
        if ((lf & IEXTEN) && c == tm.c_cc[VREPRINT] && c) {
            echo_char(t, c);
            echo_str(t, "\n", 1);
            if (lf & ECHO) echo_str(t, reinterpret_cast<char*>(t->line), t->line_len);
            return;
        }
        if (c == tm.c_cc[VEOF] && c) {
            push_line(t, t->line_len == 0);
            return;
        }
        bool eol = c == '\n' || (c == tm.c_cc[VEOL] && c) || (c == tm.c_cc[VEOL2] && c);
        if (t->line_len < sizeof(t->line) - 1 || eol) {
            if (t->line_len >= sizeof(t->line)) t->line_len = sizeof(t->line) - 1;
            t->line[t->line_len++] = c;
        }
        if (eol) {
            if ((lf & ECHO) || (c == '\n' && (lf & ECHONL))) echo_str(t, "\n", 1);
            push_line(t, false);
        } else {
            echo_char(t, c);
        }
        return;
    }
    buf_put(t, c);
    echo_char(t, c);
}

void process_input(Tty* t) {
    for (;;) {
        u8 chunk[256];
        usize k = 0;
        {
            bool irq = t->raw_lock.lock();
            while (k < sizeof(chunk) && t->raw_count) {
                chunk[k++] = t->raw[t->raw_head];
                t->raw_head = (t->raw_head + 1) % sizeof(t->raw);
                t->raw_count--;
            }
            t->raw_lock.unlock(irq);
        }
        if (!k) break;
        {
            MutexGuard g(t->lock);
            for (usize i = 0; i < k; i++) ldisc_char(t, chunk[i]);
        }
        t->read_wq.wake_all();
    }
}

i64 worker_main(void*) {
    for (;;) {
        wait_event(g_worker_wq, [] { return g_work_pending; }, false);
        g_work_pending = false;
        nstd::Vector<Tty*> list;
        {
            bool irq = g_ttys_lock.lock();
            for (Tty* t : *g_ttys) list.push_back(t);
            g_ttys_lock.unlock(irq);
        }
        for (Tty* t : list) process_input(t);
    }
}

// ---- console driver --------------------------------------------------------------
struct ConsoleDriver : TtyDriver {
    void write(Tty*, const u8* data, usize n) override {
        const char* s = reinterpret_cast<const char*>(data);
        if (fbcon::active() && !fbcon::suspended()) fbcon::write(s, n);
        if (serial::present()) serial::write_raw(s, n);
    }
};
ConsoleDriver g_console_driver;

void serial_rx(char c) {
    u8 b = (u8)c;
    if (g_console) receive(g_console, &b, 1);
}

// ---- file object -------------------------------------------------------------------
class TtyFile : public File {
public:
    explicit TtyFile(Tty* t) : t_(t) {
        tty::get(t);
        __atomic_add_fetch(&t->opens, 1, __ATOMIC_RELAXED);
    }
    ~TtyFile() override {
        if (__atomic_sub_fetch(&t_->opens, 1, __ATOMIC_ACQ_REL) == 0 && t_->driver) t_->driver->last_close(t_);
        tty::put(t_);
    }
    i64 read(UBuf buf, usize n, u64*) override { return tty::read(t_, buf, n, flags & O_NONBLOCK, this); }
    i64 write(UBuf buf, usize n, u64*) override { return tty::write(t_, buf, n, flags & O_NONBLOCK); }
    i64 ioctl(u32 cmd, u64 arg) override { return tty::ioctl(t_, this, cmd, arg); }
    u32 poll(PollTable* pt) override { return tty::poll(t_, pt); }
    bool is_stream() const override { return true; }
    bool can_mmap() const override { return false; }
    Tty* t_;
};

i64 tty_dev_open(Inode* ino, u32 flags, File** out) {
    u32 maj = dev_major(ino->rdev), min = dev_minor(ino->rdev);
    Tty* t = nullptr;
    if (maj == 5 && min == 0) {
        Thread* th = current_thread();
        t = th->kernel_thread ? nullptr : th->process->ctty;
        if (!t) return -ENXIO;
    } else {
        t = g_console;
    }
    if (!t) return -ENXIO;
    *out = open_file(t, flags);
    if (!(maj == 5 && min == 0)) maybe_set_ctty(t, flags);
    return 0;
}

bool is_background(Tty* t) {
    Thread* th = current_thread();
    if (th->kernel_thread) return false;
    Process* p = th->process;
    return p->ctty == t && t->pgrp > 0 && p->pgid != t->pgrp;
}

bool sig_blocked_or_ignored(int s) {
    Thread* th = current_thread();
    Process* p = th->process;
    return (th->sigmask & sig::bit(s)) || p->sighand->action[s - 1].handler == sig::SIG_IGN;
}

}  // namespace

File* open_file(Tty* t, u32 flags) {
    auto* f = new TtyFile(t);
    f->flags = flags;
    return f;
}

void maybe_set_ctty(Tty* t, u32 flags) {
    if (flags & O_NOCTTY) return;
    Thread* th = current_thread();
    if (th->kernel_thread) return;
    Process* p = th->process;
    if (p->pid == p->sid && !p->ctty && t->session == 0) {
        t->session = p->sid;
        t->pgrp = p->pgid;
        get(t);
        p->ctty = t;
    }
}

Tty* alloc(const char* name, TtyDriver* drv, bool async_input) {
    auto* t = new Tty();
    t->name = nstd::String(name);
    t->driver = drv;
    t->async_input = async_input;
    default_termios(t->termios);
    t->buf = static_cast<u8*>(kmalloc(t->buf_cap));
    if (async_input) {
        bool irq = g_ttys_lock.lock();
        g_ttys->push_back(t);
        g_ttys_lock.unlock(irq);
    }
    return t;
}

void get(Tty* t) { __atomic_add_fetch(&t->refs, 1, __ATOMIC_RELAXED); }

void put(Tty* t) {
    if (__atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (t->async_input) return;  // registered with the input worker: kept
    if (t->driver) t->driver->destroy(t);
    kfree(t->buf);
    delete t;
}

Tty* console() { return g_console; }

void receive(Tty* t, const u8* data, usize n) {
    bool irq = t->raw_lock.lock();
    for (usize i = 0; i < n; i++) {
        if (t->raw_count >= sizeof(t->raw)) break;
        t->raw[(t->raw_head + t->raw_count) % sizeof(t->raw)] = data[i];
        t->raw_count++;
    }
    t->raw_lock.unlock(irq);
    g_work_pending = true;
    g_worker_wq.wake_all();
}

i64 write(Tty* t, UBuf buf, usize n, bool nonblock) {
    if (t->hung_up) return -EIO;
    if ((t->termios.c_lflag & TOSTOP) && is_background(t) && !sig_blocked_or_ignored(sig::SIGTTOU)) {
        sig::send_group(current_process()->pgid, sig::SIGTTOU, nullptr);
        return -ERESTARTSYS;
    }
    u8 tmp[512];
    usize done = 0;
    while (done < n) {
        // OPOST may double the size (ONLCR); reserve room for that.
        usize room = t->driver ? t->driver->write_room(t) : 0;
        if (room < 2) {
            if (t->hung_up) return done ? (i64)done : -EIO;
            if (nonblock) return done ? (i64)done : -EAGAIN;
            int r = wait_event(t->write_wq, [&] { return t->hung_up || t->driver->write_room(t) >= 2; });
            if (r == WAIT_INTR) return done ? (i64)done : -ERESTARTSYS;
            continue;
        }
        usize k = n - done;
        if (k > sizeof(tmp)) k = sizeof(tmp);
        if (k > room / 2) k = room / 2;
        if (!buf.read(done, tmp, k)) return done ? (i64)done : -EFAULT;
        {
            MutexGuard g(t->out_lock);
            output_locked(t, tmp, k);
        }
        done += k;
    }
    return (i64)done;
}

// Unlocked estimate (safe inside wait conditions; callers re-check).
static usize input_room_racy(Tty* t) {
    usize used = __atomic_load_n(&t->buf_count, __ATOMIC_RELAXED) + __atomic_load_n(&t->line_len, __ATOMIC_RELAXED);
    return used >= t->buf_cap ? 0 : t->buf_cap - used;
}

usize input_room(Tty* t) {
    MutexGuard g(t->lock);
    return input_room_racy(t);
}

i64 input_from(Tty* t, UBuf buf, usize n, bool nonblock) {
    u8 tmp[256];
    usize done = 0;
    while (done < n) {
        usize room = input_room(t);
        if (room == 0) {
            // In canonical mode a full buffer without a line end can never
            // drain; accept (and drop) input like Linux does.
            bool canon = t->termios.c_lflag & ICANON;
            if (canon && t->nbounds == 0) room = sizeof(tmp);
            else {
                if (done) break;
                if (nonblock) return -EAGAIN;
                int r = wait_event(t->write_wq, [&] { return t->hung_up || input_room_racy(t) > 0; });
                if (r == WAIT_INTR) return -ERESTARTSYS;
                continue;
            }
        }
        usize k = n - done;
        if (k > sizeof(tmp)) k = sizeof(tmp);
        if (k > room) k = room;
        if (!buf.read(done, tmp, k)) return done ? (i64)done : -EFAULT;
        {
            MutexGuard g(t->lock);
            for (usize i = 0; i < k; i++) ldisc_char(t, tmp[i]);
        }
        t->read_wq.wake_all();
        done += k;
    }
    return (i64)done;
}

i64 read(Tty* t, UBuf buf, usize n, bool nonblock, File*) {
    if (is_background(t)) {
        if (sig_blocked_or_ignored(sig::SIGTTIN)) return -EIO;
        sig::send_group(current_process()->pgid, sig::SIGTTIN, nullptr);
        return -ERESTARTSYS;
    }
    if (!n) return 0;
    u64 deadline = 0;
    for (;;) {
        {
            MutexGuard g(t->lock);
            KTermios& tm = t->termios;
            usize avail = 0;
            bool canon = tm.c_lflag & ICANON;
            if (canon) {
                if (t->nbounds) {
                    u64 end = t->bounds[0];
                    avail = (usize)(end - t->consumed);
                } else if (t->hung_up) {
                    return 0;
                }
            } else {
                usize vmin = tm.c_cc[VMIN];
                if (t->buf_count && (t->buf_count >= (vmin < n ? vmin : n) || deadline || vmin == 0))
                    avail = t->buf_count;
                else if (vmin == 0 && tm.c_cc[VTIME] == 0)
                    return 0;
                else if (t->hung_up)
                    return 0;
            }
            if (avail || (canon && t->nbounds)) {
                usize k = avail < n ? avail : n;
                usize done = 0;
                while (done < k) {
                    usize chunk = t->buf_cap - t->buf_head;
                    if (chunk > k - done) chunk = k - done;
                    if (!buf.write(done, t->buf + t->buf_head, chunk)) return done ? (i64)done : -EFAULT;
                    t->buf_head = (t->buf_head + chunk) % t->buf_cap;
                    t->buf_count -= chunk;
                    done += chunk;
                }
                t->consumed += k;
                if (canon && t->nbounds && t->consumed >= t->bounds[0]) {
                    for (usize i = 1; i < t->nbounds; i++) {
                        t->bounds[i - 1] = t->bounds[i];
                        t->bound_eof[i - 1] = t->bound_eof[i];
                    }
                    t->nbounds--;
                }
                t->write_wq.wake_all();
                return (i64)k;
            }
        }
        if (nonblock) return -EAGAIN;
        u64 vtime = t->termios.c_cc[VTIME];
        if (!(t->termios.c_lflag & ICANON) && vtime && !deadline) deadline = time::monotonic_ns() + vtime * 100'000'000ull;
        int r = wait_event(
            t->read_wq,
            [&] {
                if (t->hung_up) return true;
                if (t->termios.c_lflag & ICANON) return t->nbounds > 0;
                return t->buf_count > 0;
            },
            true, deadline);
        if (r == WAIT_INTR) return -ERESTARTSYS;
        if (r == WAIT_TIMEOUT) return 0;
    }
}

u32 poll(Tty* t, PollTable* pt) {
    if (pt) pt->add(t->read_wq);
    MutexGuard g(t->lock);
    u32 m = POLLOUT | POLLWRNORM;
    bool readable = (t->termios.c_lflag & ICANON) ? t->nbounds > 0 : t->buf_count > 0;
    if (readable) m |= POLLIN | POLLRDNORM;
    if (t->hung_up) m |= POLLHUP | POLLIN;
    return m;
}

void hangup(Tty* t) {
    t->hung_up = true;
    if (t->pgrp > 0) {
        sig::send_group(t->pgrp, sig::SIGHUP, nullptr);
        sig::send_group(t->pgrp, sig::SIGCONT, nullptr);
    }
    t->read_wq.wake_all();
    t->write_wq.wake_all();
}

void session_leader_exit(Process* p) {
    Tty* t = p->ctty;
    if (!t || t->session != p->sid) return;
    if (t->pgrp > 0) {
        sig::send_group(t->pgrp, sig::SIGHUP, nullptr);
        sig::send_group(t->pgrp, sig::SIGCONT, nullptr);
    }
    t->session = 0;
    t->pgrp = 0;
    MutexGuard g(proc::g_tree_lock);
    for (Process* q : proc::g_all)
        if (q->sid == p->sid && q->ctty == t) {
            q->ctty = nullptr;
            put(t);
        }
}

i64 ioctl(Tty* t, File*, u32 cmd, u64 arg) {
    void* uarg = reinterpret_cast<void*>(arg);
    Thread* th = current_thread();
    Process* p = th->process;
    switch (cmd) {
        case 0x5401:        // TCGETS
        case 0x802C542A: {  // TCGETS2
            KTermios tm;
            {
                MutexGuard g(t->lock);
                tm = t->termios;
            }
            usize sz = cmd == 0x5401 ? 36 : 44;
            return copy_to_user(uarg, &tm, sz) ? 0 : -EFAULT;
        }
        case 0x5402:  // TCSETS
        case 0x5403:  // TCSETSW
        case 0x5404:  // TCSETSF
        case 0x402C542B:
        case 0x402C542C:
        case 0x402C542D: {
            KTermios tm;
            bool t2 = cmd >= 0x402C542B;
            {
                MutexGuard g(t->lock);
                tm = t->termios;
            }
            if (!copy_from_user(&tm, uarg, t2 ? 44 : 36)) return -EFAULT;
            if (is_background(t) && !sig_blocked_or_ignored(sig::SIGTTOU)) {
                sig::send_group(p->pgid, sig::SIGTTOU, nullptr);
                return -ERESTARTSYS;
            }
            MutexGuard g(t->lock);
            bool was_canon = t->termios.c_lflag & ICANON;
            if (!t2) {
                tm.ispeed = t->termios.ispeed;
                tm.ospeed = t->termios.ospeed;
            }
            t->termios = tm;
            bool canon = tm.c_lflag & ICANON;
            if (cmd == 0x5404 || cmd == 0x402C542D) flush_input(t);
            if (was_canon && !canon) {
                for (usize i = 0; i < t->line_len; i++) buf_put(t, t->line[i]);
                t->line_len = 0;
                t->nbounds = 0;
            } else if (!was_canon && canon && t->buf_count) {
                push_bound(t, false);
            }
            t->read_wq.wake_all();
            return 0;
        }
        case 0x5409:  // TCSBRK (tcdrain)
        case 0x540A:  // TCXONC
        case 0x5425:  // TCSBRKP
            return 0;
        case 0x540B: {  // TCFLSH
            if (arg == 0 || arg == 2) {
                MutexGuard g(t->lock);
                flush_input(t);
            }
            return 0;
        }
        case 0x540E: {  // TIOCSCTTY
            if (p->pid != p->sid) return -EPERM;
            if (p->ctty == t) return 0;
            if (p->ctty) return -EPERM;
            if (t->session && t->session != p->sid && !(arg == 1 && p->cred.euid == 0)) return -EPERM;
            if (t->session && t->session != p->sid) {
                // Steal (root with arg 1): detach the old session.
                MutexGuard g(proc::g_tree_lock);
                for (Process* q : proc::g_all)
                    if (q->ctty == t) {
                        q->ctty = nullptr;
                        put(t);
                    }
            }
            t->session = p->sid;
            t->pgrp = p->pgid;
            get(t);
            p->ctty = t;
            return 0;
        }
        case 0x540F: {  // TIOCGPGRP
            i32 v = t->pgrp;
            return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
        }
        case 0x5410: {  // TIOCSPGRP
            i32 v;
            if (!copy_from_user(&v, uarg, 4)) return -EFAULT;
            if (p->ctty != t || t->session != p->sid) return -ENOTTY;
            if (v <= 0) return -EINVAL;
            if (is_background(t) && !sig_blocked_or_ignored(sig::SIGTTOU)) {
                sig::send_group(p->pgid, sig::SIGTTOU, nullptr);
                return -ERESTARTSYS;
            }
            t->pgrp = v;
            return 0;
        }
        case 0x5429: {  // TIOCGSID
            if (!t->session) return -ENOTTY;
            i32 v = t->session;
            return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
        }
        case 0x5411: {  // TIOCOUTQ
            int v = 0;
            return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
        }
        case 0x541B: {  // FIONREAD
            int v;
            {
                MutexGuard g(t->lock);
                v = (int)t->buf_count;
            }
            return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
        }
        case 0x5413: {  // TIOCGWINSZ
            Winsize w = t->ws;
            return copy_to_user(uarg, &w, sizeof(w)) ? 0 : -EFAULT;
        }
        case 0x5414: {  // TIOCSWINSZ
            Winsize w;
            if (!copy_from_user(&w, uarg, sizeof(w))) return -EFAULT;
            bool changed = w.rows != t->ws.rows || w.cols != t->ws.cols;
            t->ws = w;
            if (changed && t->pgrp > 0) sig::send_group(t->pgrp, sig::SIGWINCH, nullptr);
            return 0;
        }
        case 0x5422: {  // TIOCNOTTY
            if (p->ctty != t) return -ENOTTY;
            if (p->pid == p->sid) session_leader_exit(p);
            else {
                p->ctty = nullptr;
                put(t);
            }
            return 0;
        }
        case 0x5423:  // TIOCSETD
        case 0x5424: {  // TIOCGETD
            if (cmd == 0x5424) {
                int v = 0;
                return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
            }
            return 0;
        }
        case 0x4B44: {  // KDGKBMODE
            int v = 1;  // K_XLATE
            return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
        }
        case 0x4B3B: {  // KDGETMODE
            int v = 0;  // KD_TEXT
            return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
        }
        case 0x4B45:  // KDSKBMODE
        case 0x4B3A:  // KDSETMODE
            return 0;
        case 0x5603: {  // VT_GETSTATE
            u16 st[3] = {1, 0, 2};
            return copy_to_user(uarg, st, 6) ? 0 : -EFAULT;
        }
    }
    return -ENOTTY;
}

void set_console_size(u16 rows, u16 cols) {
    if (g_console) {
        g_console->ws.rows = rows;
        g_console->ws.cols = cols;
    }
}

void init() {
    g_ttys = new nstd::Vector<Tty*>();
    g_console = alloc("console", &g_console_driver);
    g_console->index = 1;
    if (fbcon::active()) set_console_size((u16)fbcon::rows(), (u16)fbcon::cols());
    else set_console_size(25, 80);
    register_chrdev(5, 0, 2, tty_dev_open);   // /dev/tty, /dev/console
    register_chrdev(4, 0, 64, tty_dev_open);  // /dev/tty0..63
    register_chrdev(4, 64, 4, tty_dev_open);  // /dev/ttyS0..3
    sched::create_kernel_thread("tty", worker_main, nullptr, 0);
    if (serial::present()) {
        u8 v = irq::alloc_vector();
        if (v) {
            irq::set_handler(v, [](TrapFrame*, void*) { serial::handle_irq(); });
            serial::enable_rx_interrupt(serial_rx);
            irq::route_isa_irq(4, v);
        } else {
            LOGW("tty", "no interrupt vector for the serial port");
        }
    }
    pty_init();
}

}  // namespace tty
