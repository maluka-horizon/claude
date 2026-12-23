// i386 Linux system calls (int 0x80) for 32-bit programs.
//
// Most i386 calls have an x86-64 counterpart with identical semantics and
// argument layout; they are forwarded through the x86-64 table (`fwd<NR>`),
// sign-extending the arguments the x86-64 handler reads as signed 64-bit
// values. Calls whose structures differ between the ABIs (time, stat,
// rusage, iovec, sigaction, ...) get a conversion wrapper: the 32-bit
// structure is converted into a kernel bounce buffer which the x86-64
// handler may access as if it were user memory (Thread::kwin_lo/kwin_hi,
// checked by user_range_ok()). This cannot be abused by the program: its own
// pointers are zero-extended 32-bit values and never reach kernel addresses.
//
// Structure layouts follow the Linux ia32 compat ABI
// (arch/x86/include/asm/compat.h, include/uapi/asm-generic/*).
#include <kernel/lifecycle.h>
#include <kernel/log.h>
#include <kernel/signal.h>
#include <kernel/syscall.h>
#include <kernel/time.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);
extern "C" size_t strlen(const char*);

using namespace err;
using sig::SigInfo;

namespace sys {
void set32(u32 nr, Fn f);

namespace {

// ---- helpers ------------------------------------------------------------------------------------

inline void* up(u64 p) { return reinterpret_cast<void*>((u64)(u32)p); }
inline u64 off64(u64 lo, u64 hi) { return (u64)(u32)lo | ((u64)(u32)hi << 32); }

i64 call64(u32 nr, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0) {
    Fn f = table64(nr);
    if (!f) return -ENOSYS;
    Args a{{a0, a1, a2, a3, a4, a5}};
    return f(a);
}

template <class T> u64 kp(T* p) { return reinterpret_cast<u64>(p); }

// Makes [p, p + n) accessible to copy_{from,to}_user for the current thread.
class KWin {
public:
    KWin(const void* p, usize n) : t_(current_thread()), lo_(t_->kwin_lo), hi_(t_->kwin_hi) {
        t_->kwin_lo = reinterpret_cast<u64>(p);
        t_->kwin_hi = reinterpret_cast<u64>(p) + n;
    }
    ~KWin() {
        t_->kwin_lo = lo_;
        t_->kwin_hi = hi_;
    }
    KWin(const KWin&) = delete;
    KWin& operator=(const KWin&) = delete;

private:
    Thread* t_;
    u64 lo_, hi_;
};

// Forwards an i386 call unchanged to x86-64 handler NR; bit i of SEXT
// sign-extends argument i from 32 bits.
template <u32 NR, u32 SEXT = 0> i64 fwd(const Args& a) {
    Args b = a;
    for (int i = 0; i < 6; i++)
        if (SEXT & (1u << i)) b.a[i] = (u64)(i64)(i32)(u32)a.a[i];
    Fn f = table64(NR);
    return f ? f(b) : -ENOSYS;
}

i64 enosys32() { return -ENOSYS; }

// ---- 32-bit structures --------------------------------------------------------------------------

struct Timespec32 {
    i32 sec, nsec;
};
struct Timeval32 {
    i32 sec, usec;
};
struct Timespec64 {
    i64 sec, nsec;
};
struct Timeval64 {
    i64 sec, usec;
};
struct Itimerval32 {
    Timeval32 interval, value;
};
struct Itimerval64 {
    Timeval64 interval, value;
};
struct Itimerspec32 {
    Timespec32 interval, value;
};
struct Itimerspec64 {
    Timespec64 interval, value;
};

void ts_in(const Timespec32& s, Timespec64* d) {
    d->sec = s.sec;
    d->nsec = s.nsec;
}
void ts_out(const Timespec64& s, Timespec32* d) {
    d->sec = (i32)s.sec;
    d->nsec = (i32)s.nsec;
}
void tv_in(const Timeval32& s, Timeval64* d) {
    d->sec = s.sec;
    d->usec = s.usec;
}
void tv_out(const Timeval64& s, Timeval32* d) {
    d->sec = (i32)s.sec;
    d->usec = (i32)s.usec;
}

// Reads a timespec of an i386 program: old 32-bit layout or the 64-bit time
// layout, whose upper tv_nsec half is padding that libc may leave unset.
bool get_ts(u64 uptr, bool time64, Timespec64* out) {
    if (time64) {
        if (!copy_from_user(out, up(uptr), sizeof(*out))) return false;
        out->nsec = (i64)(u32)out->nsec;
        return true;
    }
    Timespec32 t;
    if (!copy_from_user(&t, up(uptr), sizeof(t))) return false;
    ts_in(t, out);
    return true;
}

bool put_ts(u64 uptr, bool time64, const Timespec64& ts) {
    if (time64) return copy_to_user(up(uptr), &ts, sizeof(ts));
    Timespec32 t;
    ts_out(ts, &t);
    return copy_to_user(up(uptr), &t, sizeof(t));
}

constexpr i64 MAX_NON_LFS = 0x7fffffff;
u32 high2low(u64 id) { return id > 0xffff ? 65534 : (u32)id; }  // overflowuid
u64 low2high(u32 id) { return (u16)id == 0xffff ? 0xffffffffull : (u16)id; }

// ---- process --------------------------------------------------------------------------------------

i64 c_execve(u32 path, u32 argv, u32 envp) {
    return exec::execve(frame(), static_cast<const char*>(up(path)), argv, envp, true);
}

i64 c_execveat(i32 dirfd, u32 path, u32 argv, u32 envp, u32 flags) {
    return execveat_common(dirfd, static_cast<const char*>(up(path)), argv, envp, flags, true);
}

// i386 clone(flags, newsp, parent_tid, tls, child_tid); tls points to a user_desc.
i64 c_clone(u32 flags, u32 newsp, u32 ptid, u32 tls, u32 ctid) { return call64(56, flags, newsp, ptid, ctid, tls); }

struct Rusage64 {
    Timeval64 utime, stime;
    i64 v[14];
};
struct Rusage32 {
    Timeval32 utime, stime;
    i32 v[14];
};
static_assert(sizeof(Rusage64) == 144 && sizeof(Rusage32) == 72);

bool put_rusage(u32 uru, const Rusage64& k) {
    Rusage32 r;
    tv_out(k.utime, &r.utime);
    tv_out(k.stime, &r.stime);
    for (int i = 0; i < 14; i++) r.v[i] = (i32)k.v[i];
    return copy_to_user(up(uru), &r, sizeof(r));
}

i64 c_waitpid(i32 pid, u32 status, u32 options) { return call64(61, (u64)(i64)pid, status, options, 0); }

i64 c_wait4(i32 pid, u32 status, u32 options, u32 uru) {
    if (!uru) return call64(61, (u64)(i64)pid, status, options, 0);
    Rusage64 k{};
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(61, (u64)(i64)pid, status, options, kp(&k));
    }
    if (r > 0 && !put_rusage(uru, k)) return -EFAULT;
    return r;
}

i64 c_waitid(i32 idtype, i32 id, u32 uinfo, u32 options, u32 uru) {
    struct {
        u8 si[128];
        Rusage64 ru;
    } k{};
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(247, idtype, (u64)(i64)id, uinfo ? kp(k.si) : 0, options, uru ? kp(&k.ru) : 0);
    }
    if (r < 0) return r;
    if (uinfo) {
        // SIGCHLD layout: x86-64 pid/uid/status at 16/20/24, i386 at 12/16/20.
        u8 o[128];
        memset(o, 0, sizeof(o));
        memcpy(o, k.si, 12);
        memcpy(o + 12, k.si + 16, 12);
        if (!copy_to_user(up(uinfo), o, sizeof(o))) return -EFAULT;
    }
    if (uru && !put_rusage(uru, k.ru)) return -EFAULT;
    return r;
}

i64 c_getrusage(i32 who, u32 uru) {
    Rusage64 k{};
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(98, (u64)(i64)who, kp(&k));
    }
    if (r < 0) return r;
    return put_rusage(uru, k) ? 0 : -EFAULT;
}

i64 c_times(u32 ubuf) {
    u64 k[4] = {};
    i64 r;
    {
        KWin w(k, sizeof(k));
        r = call64(100, ubuf ? kp(k) : 0);
    }
    if (ubuf) {
        i32 o[4] = {(i32)k[0], (i32)k[1], (i32)k[2], (i32)k[3]};
        if (!copy_to_user(up(ubuf), o, sizeof(o))) return -EFAULT;
    }
    return r;
}

i64 c_nice(i32 inc) {
    if (inc < -40) inc = -40;
    if (inc > 40) inc = 40;
    i64 cur = 20 - call64(140, 0, 0);  // getpriority() returns 20 - nice
    i64 n = cur + inc;
    if (n < -20) n = -20;
    if (n > 19) n = 19;
    i64 r = call64(141, 0, 0, (u64)n);
    return r == -EACCES ? -EPERM : r;
}

struct RLimit64 {
    u64 cur, max;
};

i64 c_getrlimit_common(u32 res, u32 urlim, bool old) {
    RLimit64 k{};
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(97, res, kp(&k));
    }
    if (r < 0) return r;
    u64 lim = old ? 0x7fffffffull : 0xffffffffull;  // old getrlimit vs ugetrlimit
    u32 o[2] = {(u32)(k.cur > lim ? lim : k.cur), (u32)(k.max > lim ? lim : k.max)};
    return copy_to_user(up(urlim), o, sizeof(o)) ? 0 : -EFAULT;
}
i64 c_old_getrlimit(u32 res, u32 u) { return c_getrlimit_common(res, u, true); }
i64 c_ugetrlimit(u32 res, u32 u) { return c_getrlimit_common(res, u, false); }

i64 c_setrlimit(u32 res, u32 urlim) {
    u32 i[2];
    if (!copy_from_user(i, up(urlim), sizeof(i))) return -EFAULT;
    RLimit64 k{i[0] == 0xffffffffu ? ~0ull : i[0], i[1] == 0xffffffffu ? ~0ull : i[1]};
    KWin w(&k, sizeof(k));
    return call64(160, res, kp(&k));
}

i64 c_sysinfo(u32 uinfo) {
    struct SysInfo64 {
        i64 uptime;
        u64 loads[3];
        u64 totalram, freeram, sharedram, bufferram, totalswap, freeswap;
        u16 procs, pad;
        u32 pad2;
        u64 totalhigh, freehigh;
        u32 mem_unit;
        char f[4];
    } k{};
    static_assert(sizeof(SysInfo64) == 112);
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(99, kp(&k));
    }
    if (r < 0) return r;
    // Like Linux: scale the memory fields when they do not fit in 32 bits.
    if ((k.totalram >> 32) || (k.totalswap >> 32)) {
        int shift = 0;
        while (k.mem_unit < 4096) {
            k.mem_unit <<= 1;
            shift++;
        }
        k.totalram >>= shift;
        k.freeram >>= shift;
        k.sharedram >>= shift;
        k.bufferram >>= shift;
        k.totalswap >>= shift;
        k.freeswap >>= shift;
        k.totalhigh >>= shift;
        k.freehigh >>= shift;
    }
    u8 o[64];
    memset(o, 0, sizeof(o));
    auto w32 = [&](int off, u64 v) {
        u32 x = (u32)v;
        memcpy(o + off, &x, 4);
    };
    w32(0, (u64)k.uptime);
    for (int i = 0; i < 3; i++) w32(4 + 4 * i, k.loads[i]);
    w32(16, k.totalram);
    w32(20, k.freeram);
    w32(24, k.sharedram);
    w32(28, k.bufferram);
    w32(32, k.totalswap);
    w32(36, k.freeswap);
    memcpy(o + 40, &k.procs, 2);
    w32(44, k.totalhigh);
    w32(48, k.freehigh);
    w32(52, k.mem_unit);
    return copy_to_user(up(uinfo), o, sizeof(o)) ? 0 : -EFAULT;
}

// 16-bit uid/gid calls of the original i386 ABI.
i64 c_getuid16() { return high2low((u64)call64(102)); }
i64 c_geteuid16() { return high2low((u64)call64(107)); }
i64 c_getgid16() { return high2low((u64)call64(104)); }
i64 c_getegid16() { return high2low((u64)call64(108)); }
i64 c_setuid16(u32 id) { return call64(105, low2high(id)); }
i64 c_setgid16(u32 id) { return call64(106, low2high(id)); }
i64 c_setreuid16(u32 r, u32 e) { return call64(113, low2high(r), low2high(e)); }
i64 c_setregid16(u32 r, u32 e) { return call64(114, low2high(r), low2high(e)); }
i64 c_setresuid16(u32 r, u32 e, u32 s) { return call64(117, low2high(r), low2high(e), low2high(s)); }
i64 c_setresgid16(u32 r, u32 e, u32 s) { return call64(119, low2high(r), low2high(e), low2high(s)); }
i64 c_setfsuid16(u32 id) { return call64(122, low2high(id)); }
i64 c_setfsgid16(u32 id) { return call64(123, low2high(id)); }
i64 c_chown16(u32 path, u32 u, u32 g) { return call64(92, path, low2high(u), low2high(g)); }
i64 c_lchown16(u32 path, u32 u, u32 g) { return call64(94, path, low2high(u), low2high(g)); }
i64 c_fchown16(i32 fd, u32 u, u32 g) { return call64(93, (u64)(i64)fd, low2high(u), low2high(g)); }

i64 c_getres16(u32 nr, u32 ur, u32 ue, u32 us) {
    u32 k[3] = {};
    i64 r;
    {
        KWin w(k, sizeof(k));
        r = call64(nr, kp(&k[0]), kp(&k[1]), kp(&k[2]));
    }
    if (r < 0) return r;
    u16 a = (u16)high2low(k[0]), b = (u16)high2low(k[1]), c = (u16)high2low(k[2]);
    if (!copy_to_user(up(ur), &a, 2) || !copy_to_user(up(ue), &b, 2) || !copy_to_user(up(us), &c, 2))
        return -EFAULT;
    return 0;
}
i64 c_getresuid16(u32 r, u32 e, u32 s) { return c_getres16(118, r, e, s); }
i64 c_getresgid16(u32 r, u32 e, u32 s) { return c_getres16(120, r, e, s); }

i64 c_getgroups16(i32 size, u32 ulist) {
    if (size < 0) return -EINVAL;
    if (size == 0) return call64(115, 0, 0);
    if (size > 65536) size = 65536;
    u32* k = static_cast<u32*>(kmalloc((usize)size * 4));
    if (!k) return -ENOMEM;
    i64 r;
    {
        KWin w(k, (usize)size * 4);
        r = call64(115, (u64)size, kp(k));
    }
    for (i64 i = 0; r > 0 && i < r; i++) {
        u16 g = (u16)high2low(k[i]);
        if (!copy_to_user(static_cast<u8*>(up(ulist)) + 2 * i, &g, 2)) r = -EFAULT;
    }
    kfree(k);
    return r;
}

i64 c_setgroups16(i32 size, u32 ulist) {
    if (size < 0 || size > 65536) return -EINVAL;
    u32* k = static_cast<u32*>(kmalloc((usize)(size ? size : 1) * 4));
    if (!k) return -ENOMEM;
    i64 r = 0;
    for (i32 i = 0; i < size; i++) {
        u16 g;
        if (!copy_from_user(&g, static_cast<u8*>(up(ulist)) + 2 * i, 2)) {
            r = -EFAULT;
            break;
        }
        k[i] = (u32)low2high(g);
    }
    if (r == 0) {
        KWin w(k, (usize)(size ? size : 1) * 4);
        r = call64(116, (u64)size, kp(k));
    }
    kfree(k);
    return r;
}

// ---- robust futex list, futex ---------------------------------------------------------------------

i64 c_set_robust_list(u32 head, u32 len) {
    if (len != 12) return -EINVAL;  // struct robust_list_head of i386
    Thread* t = current_thread();
    t->robust_list = head;
    t->robust_len = 12;
    return 0;
}

i64 c_get_robust_list(i32 pid, u32 uhead, u32 ulen) {
    Thread* t = current_thread();
    if (pid && pid != (i32)t->tid) return -EPERM;
    u32 h = (u32)t->robust_list, l = 12;
    if (!copy_to_user(up(uhead), &h, 4) || !copy_to_user(up(ulen), &l, 4)) return -EFAULT;
    return 0;
}

i64 futex_common(u32 uaddr, i32 op, u32 val, u32 utime, u32 uaddr2, u32 val3, bool time64) {
    int cmd = op & 127;
    // FUTEX_WAIT, LOCK_PI, WAIT_BITSET, WAIT_REQUEUE_PI and LOCK_PI2 take a timeout;
    // the other operations use the argument as an integer (val2).
    bool has_timeout = cmd == 0 || cmd == 6 || cmd == 9 || cmd == 11 || cmd == 13;
    if (!has_timeout || !utime) return call64(202, uaddr, (u64)(i64)op, val, utime, uaddr2, val3);
    Timespec64 ts;
    if (!get_ts(utime, time64, &ts)) return -EFAULT;
    KWin w(&ts, sizeof(ts));
    return call64(202, uaddr, (u64)(i64)op, val, kp(&ts), uaddr2, val3);
}
i64 c_futex(u32 a, i32 op, u32 v, u32 t, u32 a2, u32 v3) { return futex_common(a, op, v, t, a2, v3, false); }
i64 c_futex64(u32 a, i32 op, u32 v, u32 t, u32 a2, u32 v3) { return futex_common(a, op, v, t, a2, v3, true); }

// ---- time -----------------------------------------------------------------------------------------

i64 c_time(u32 ut) {
    i64 v = (i64)(time::realtime_ns() / time::NS_PER_SEC);
    i32 v32 = (i32)v;
    if (ut && !copy_to_user(up(ut), &v32, 4)) return -EFAULT;
    return v32;
}

i64 c_gettimeofday(u32 utv, u32 utz) {
    Timeval64 tv{};
    i64 r;
    {
        KWin w(&tv, sizeof(tv));
        r = call64(96, utv ? kp(&tv) : 0, utz);
    }
    if (r < 0 || !utv) return r;
    Timeval32 o;
    tv_out(tv, &o);
    return copy_to_user(up(utv), &o, sizeof(o)) ? 0 : -EFAULT;
}

i64 c_settimeofday(u32 utv, u32 utz) {
    Timeval64 tv{};
    if (utv) {
        Timeval32 i;
        if (!copy_from_user(&i, up(utv), sizeof(i))) return -EFAULT;
        tv_in(i, &tv);
    }
    KWin w(&tv, sizeof(tv));
    return call64(164, utv ? kp(&tv) : 0, utz);
}

i64 clock_get_common(u32 nr, i32 clk, u32 uts) {
    Timespec64 ts{};
    i64 r;
    {
        KWin w(&ts, sizeof(ts));
        r = call64(nr, (u64)(i64)clk, uts ? kp(&ts) : 0);
    }
    if (r < 0 || !uts) return r;
    return put_ts(uts, false, ts) ? 0 : -EFAULT;
}
i64 c_clock_gettime(i32 clk, u32 uts) { return clock_get_common(228, clk, uts); }
i64 c_clock_getres(i32 clk, u32 uts) { return clock_get_common(229, clk, uts); }

i64 clock_settime_common(i32 clk, u32 uts, bool time64) {
    Timespec64 ts;
    if (!get_ts(uts, time64, &ts)) return -EFAULT;
    KWin w(&ts, sizeof(ts));
    return call64(227, (u64)(i64)clk, kp(&ts));
}
i64 c_clock_settime(i32 clk, u32 uts) { return clock_settime_common(clk, uts, false); }
i64 c_clock_settime64(i32 clk, u32 uts) { return clock_settime_common(clk, uts, true); }

// nanosleep/clock_nanosleep: like the x86-64 versions, but the remaining
// time is stored in the caller's format and restart_syscall continues here.
i64 sleep32_restart(Thread* t);

i64 sleep32(u64 deadline, u32 urem, bool time64) {
    int r = sched::sleep_until(deadline, true);
    if (r == WAIT_OK) return 0;
    u64 now = time::monotonic_ns();
    u64 left = deadline > now ? deadline - now : 0;
    if (urem) {
        Timespec64 ts{(i64)(left / time::NS_PER_SEC), (i64)(left % time::NS_PER_SEC)};
        if (!put_ts(urem, time64, ts)) return -EFAULT;
    }
    Thread* t = current_thread();
    t->restart_fn = sleep32_restart;
    t->restart_data[0] = deadline;
    t->restart_data[1] = urem;
    t->restart_data[2] = time64;
    return -ERESTART_RESTARTBLOCK;
}

i64 sleep32_restart(Thread* t) {
    return sleep32(t->restart_data[0], (u32)t->restart_data[1], t->restart_data[2] != 0);
}

i64 read_req(u32 ureq, bool time64, u64* ns) {
    Timespec64 ts;
    if (!get_ts(ureq, time64, &ts)) return -EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= (i64)time::NS_PER_SEC) return -EINVAL;
    *ns = (u64)ts.sec * time::NS_PER_SEC + (u64)ts.nsec;
    return 0;
}

i64 c_nanosleep(u32 ureq, u32 urem) {
    u64 ns;
    i64 r = read_req(ureq, false, &ns);
    if (r < 0) return r;
    return sleep32(time::monotonic_ns() + ns, urem, false);
}

i64 clock_nanosleep_common(i32 clk, i32 flags, u32 ureq, u32 urem, bool time64) {
    bool realtime;
    switch (clk) {
        case 0:   // CLOCK_REALTIME
        case 11:  // CLOCK_TAI
            realtime = true;
            break;
        case 1:  // CLOCK_MONOTONIC
        case 7:  // CLOCK_BOOTTIME
            realtime = false;
            break;
        case 2:
        case 3: return -EOPNOTSUPP;  // CPU-time clocks
        default: return -EINVAL;
    }
    u64 ns;
    i64 r = read_req(ureq, time64, &ns);
    if (r < 0) return r;
    u64 now = time::monotonic_ns();
    if (flags & 1) {  // TIMER_ABSTIME
        u64 deadline;
        if (realtime) {
            u64 rt = time::realtime_ns();
            if (ns <= rt) return 0;
            deadline = now + (ns - rt);
        } else {
            if (ns <= now) return 0;
            deadline = ns;
        }
        return sched::sleep_until(deadline, true) == WAIT_OK ? 0 : -ERESTARTNOHAND;
    }
    return sleep32(now + ns, urem, time64);
}
i64 c_clock_nanosleep(i32 c, i32 f, u32 q, u32 m) { return clock_nanosleep_common(c, f, q, m, false); }
i64 c_clock_nanosleep64(i32 c, i32 f, u32 q, u32 m) { return clock_nanosleep_common(c, f, q, m, true); }

i64 c_sched_rr_get_interval(i32 pid, u32 uts) {
    Timespec64 ts{};
    i64 r;
    {
        KWin w(&ts, sizeof(ts));
        r = call64(148, (u64)(i64)pid, kp(&ts));
    }
    if (r < 0) return r;
    return put_ts(uts, false, ts) ? 0 : -EFAULT;
}

i64 c_getitimer(i32 which, u32 uv) {
    Itimerval64 k{};
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(36, (u64)(i64)which, kp(&k));
    }
    if (r < 0) return r;
    Itimerval32 o;
    tv_out(k.interval, &o.interval);
    tv_out(k.value, &o.value);
    return copy_to_user(up(uv), &o, sizeof(o)) ? 0 : -EFAULT;
}

i64 c_setitimer(i32 which, u32 unew, u32 uold) {
    struct {
        Itimerval64 n, o;
    } k{};
    if (unew) {
        Itimerval32 i;
        if (!copy_from_user(&i, up(unew), sizeof(i))) return -EFAULT;
        tv_in(i.interval, &k.n.interval);
        tv_in(i.value, &k.n.value);
    }
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(38, (u64)(i64)which, unew ? kp(&k.n) : 0, uold ? kp(&k.o) : 0);
    }
    if (r < 0 || !uold) return r;
    Itimerval32 o;
    tv_out(k.o.interval, &o.interval);
    tv_out(k.o.value, &o.value);
    return copy_to_user(up(uold), &o, sizeof(o)) ? 0 : -EFAULT;
}

i64 timerfd_settime_common(i32 fd, i32 flags, u32 unew, u32 uold, bool time64) {
    struct {
        Itimerspec64 n, o;
    } k{};
    if (!get_ts(unew, time64, &k.n.interval) ||
        !get_ts(unew + (time64 ? sizeof(Timespec64) : sizeof(Timespec32)), time64, &k.n.value))
        return -EFAULT;
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(286, (u64)(i64)fd, (u64)(i64)flags, kp(&k.n), uold ? kp(&k.o) : 0);
    }
    if (r < 0 || !uold) return r;
    usize half = time64 ? sizeof(Timespec64) : sizeof(Timespec32);
    if (!put_ts(uold, time64, k.o.interval) || !put_ts(uold + half, time64, k.o.value)) return -EFAULT;
    return r;
}
i64 c_timerfd_settime(i32 fd, i32 fl, u32 n, u32 o) { return timerfd_settime_common(fd, fl, n, o, false); }
i64 c_timerfd_settime64(i32 fd, i32 fl, u32 n, u32 o) { return timerfd_settime_common(fd, fl, n, o, true); }

i64 c_timerfd_gettime(i32 fd, u32 ucur) {
    Itimerspec64 k{};
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(287, (u64)(i64)fd, kp(&k));
    }
    if (r < 0) return r;
    if (!put_ts(ucur, false, k.interval) || !put_ts(ucur + sizeof(Timespec32), false, k.value)) return -EFAULT;
    return r;
}

// utime(path, struct utimbuf32*), utimes/futimesat (timeval32[2]), utimensat (timespec[2]).
i64 c_utime(u32 path, u32 ubuf) {
    if (!ubuf) return call64(132, path, 0);
    i32 i[2];
    if (!copy_from_user(i, up(ubuf), sizeof(i))) return -EFAULT;
    i64 k[2] = {i[0], i[1]};
    KWin w(k, sizeof(k));
    return call64(132, path, kp(k));
}

i64 futimesat_common(u32 nr, i32 dirfd, u32 path, u32 utv) {
    u64 a0 = nr == 261 ? (u64)(i64)dirfd : path;
    u64 a1 = nr == 261 ? path : 0;
    if (!utv) return nr == 261 ? call64(nr, a0, a1, 0) : call64(nr, a0, 0);
    Timeval32 i[2];
    if (!copy_from_user(i, up(utv), sizeof(i))) return -EFAULT;
    Timeval64 k[2];
    tv_in(i[0], &k[0]);
    tv_in(i[1], &k[1]);
    KWin w(k, sizeof(k));
    return nr == 261 ? call64(nr, a0, a1, kp(k)) : call64(nr, a0, kp(k));
}
i64 c_utimes(u32 path, u32 utv) { return futimesat_common(235, 0, path, utv); }
i64 c_futimesat(i32 dirfd, u32 path, u32 utv) { return futimesat_common(261, dirfd, path, utv); }

i64 utimensat_common(i32 dirfd, u32 path, u32 uts, i32 flags, bool time64) {
    if (!uts) return call64(280, (u64)(i64)dirfd, path, 0, (u64)(i64)flags);
    Timespec64 k[2];
    usize half = time64 ? sizeof(Timespec64) : sizeof(Timespec32);
    if (!get_ts(uts, time64, &k[0]) || !get_ts(uts + half, time64, &k[1])) return -EFAULT;
    KWin w(k, sizeof(k));
    return call64(280, (u64)(i64)dirfd, path, kp(k), (u64)(i64)flags);
}
i64 c_utimensat(i32 d, u32 p, u32 t, i32 f) { return utimensat_common(d, p, t, f, false); }
i64 c_utimensat64(i32 d, u32 p, u32 t, i32 f) { return utimensat_common(d, p, t, f, true); }

// ---- signals --------------------------------------------------------------------------------------

struct KSigAction64 {
    u64 handler, flags, restorer, mask;
};

i64 c_rt_sigaction(i32 s, u32 uact, u32 uoact, u32 sz) {
    struct {
        KSigAction64 n, o;
    } k{};
    if (uact) {
        u32 a[5];  // handler, flags, restorer, mask[2]
        if (!copy_from_user(a, up(uact), sizeof(a))) return -EFAULT;
        k.n = {a[0], a[1], a[2], (u64)a[3] | ((u64)a[4] << 32)};
    }
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(13, (u64)(i64)s, uact ? kp(&k.n) : 0, uoact ? kp(&k.o) : 0, sz);
    }
    if (r < 0 || !uoact) return r;
    u32 o[5] = {(u32)k.o.handler, (u32)k.o.flags, (u32)k.o.restorer, (u32)k.o.mask, (u32)(k.o.mask >> 32)};
    return copy_to_user(up(uoact), o, sizeof(o)) ? 0 : -EFAULT;
}

// Old sigaction(2): struct { handler; old_sigset_t mask; flags; restorer; }.
i64 c_sigaction(i32 s, u32 uact, u32 uoact) {
    struct {
        KSigAction64 n, o;
    } k{};
    if (uact) {
        u32 a[4];
        if (!copy_from_user(a, up(uact), sizeof(a))) return -EFAULT;
        k.n = {a[0], a[2], a[3], a[1]};
    }
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(13, (u64)(i64)s, uact ? kp(&k.n) : 0, uoact ? kp(&k.o) : 0, 8);
    }
    if (r < 0 || !uoact) return r;
    u32 o[4] = {(u32)k.o.handler, (u32)k.o.mask, (u32)k.o.flags, (u32)k.o.restorer};
    return copy_to_user(up(uoact), o, sizeof(o)) ? 0 : -EFAULT;
}

// Old sigprocmask/sigpending/sigsuspend work on the low 32 signals only.
i64 c_sigprocmask(i32 how, u32 uset, u32 uoset) {
    struct {
        u64 old, n;
    } k{};
    KWin w(&k, sizeof(k));
    i64 r = call64(14, 0, 0, kp(&k.old), 8);
    if (r < 0) return r;
    if (uset) {
        u32 n;
        if (!copy_from_user(&n, up(uset), 4)) return -EFAULT;
        switch (how) {
            case 0:  // SIG_BLOCK
            case 1:  // SIG_UNBLOCK
                k.n = n;
                break;
            case 2: k.n = (k.old & ~0xffffffffull) | n; break;  // SIG_SETMASK
            default: return -EINVAL;
        }
        r = call64(14, (u64)how, kp(&k.n), 0, 8);
        if (r < 0) return r;
    }
    if (uoset) {
        u32 o = (u32)k.old;
        if (!copy_to_user(up(uoset), &o, 4)) return -EFAULT;
    }
    return 0;
}

i64 c_sigpending(u32 uset) {
    u64 k = 0;
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(127, kp(&k), 8);
    }
    if (r < 0) return r;
    u32 o = (u32)k;
    return copy_to_user(up(uset), &o, 4) ? 0 : -EFAULT;
}

i64 c_sigsuspend(u32, u32, u32 mask) {
    u64 k = mask;
    KWin w(&k, sizeof(k));
    return call64(130, kp(&k), 8);
}

i64 c_sigaltstack(u32 uss, u32 uoss) {
    struct KStack64 {
        u64 sp;
        i32 flags, pad;
        u64 size;
    };
    struct {
        KStack64 n, o;
    } k{};
    if (uss) {
        u32 i[3];  // ss_sp, ss_flags, ss_size
        if (!copy_from_user(i, up(uss), sizeof(i))) return -EFAULT;
        k.n.sp = i[0];
        k.n.flags = (i32)i[1];
        k.n.size = i[2];
    }
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(131, uss ? kp(&k.n) : 0, uoss ? kp(&k.o) : 0);
    }
    if (r < 0 || !uoss) return r;
    u32 o[3] = {(u32)k.o.sp, (u32)k.o.flags, (u32)k.o.size};
    return copy_to_user(up(uoss), o, sizeof(o)) ? 0 : -EFAULT;
}

i64 sigtimedwait_common(u32 uset, u32 uinfo, u32 uts, u32 sz, bool time64) {
    if (sz != 8) return -EINVAL;
    u64 set;
    if (!copy_from_user(&set, up(uset), 8)) return -EFAULT;
    u64 ns = 0;
    if (uts) {
        i64 r = read_req(uts, time64, &ns);
        if (r < 0) return r;
    }
    SigInfo info;
    i64 s = do_sigtimedwait(set, uts ? &ns : nullptr, &info);
    if (s > 0 && uinfo) {
        u8 buf[128];
        sig::siginfo_to_user32(info, buf);
        if (!copy_to_user(up(uinfo), buf, sizeof(buf))) return -EFAULT;
    }
    return s;
}
i64 c_rt_sigtimedwait(u32 s, u32 i, u32 t, u32 z) { return sigtimedwait_common(s, i, t, z, false); }
i64 c_rt_sigtimedwait64(u32 s, u32 i, u32 t, u32 z) { return sigtimedwait_common(s, i, t, z, true); }

// i386 siginfo (pid/uid/value at 12/16/20) to the x86-64 layout (16/20/24).
bool siginfo_in(u32 uinfo, u8* k) {
    u8 i[128];
    if (!copy_from_user(i, up(uinfo), sizeof(i))) return false;
    memset(k, 0, 128);
    memcpy(k, i, 12);
    memcpy(k + 16, i + 12, 8);
    u32 v;
    memcpy(&v, i + 20, 4);
    u64 v64 = v;
    memcpy(k + 24, &v64, 8);
    return true;
}

i64 c_rt_sigqueueinfo(i32 tgid, i32 s, u32 uinfo) {
    u8 k[128];
    if (!siginfo_in(uinfo, k)) return -EFAULT;
    KWin w(k, sizeof(k));
    return call64(129, (u64)(i64)tgid, (u64)(i64)s, kp(k));
}

i64 c_rt_tgsigqueueinfo(i32 tgid, i32 tid, i32 s, u32 uinfo) {
    u8 k[128];
    if (!siginfo_in(uinfo, k)) return -EFAULT;
    KWin w(k, sizeof(k));
    return call64(297, (u64)(i64)tgid, (u64)(i64)tid, (u64)(i64)s, kp(k));
}

// ---- files --------------------------------------------------------------------------------------

// struct stat of x86-64 (what the x86-64 handlers produce).
struct Stat64k {
    u64 dev, ino, nlink;
    u32 mode, uid, gid, pad0;
    u64 rdev;
    i64 size, blksize, blocks;
    u64 atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
    i64 unused[3];
};
static_assert(sizeof(Stat64k) == 144);

// i386 struct stat64 (packed, 96 bytes).
struct __attribute__((packed)) Stat64u {
    u64 dev;
    u8 pad0[4];
    u32 ino32;
    u32 mode, nlink, uid, gid;
    u64 rdev;
    u8 pad3[4];
    i64 size;
    u32 blksize;
    u64 blocks;
    u32 atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
    u64 ino;
};
static_assert(sizeof(Stat64u) == 96);

// i386 struct stat (old, 64 bytes).
struct Stat32u {
    u32 dev, ino;
    u16 mode, nlink, uid, gid;
    u32 rdev, size, blksize, blocks;
    u32 atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
    u32 unused4, unused5;
};
static_assert(sizeof(Stat32u) == 64);

// Runs an x86-64 stat call (fstat 5 / stat 4 / lstat 6 / newfstatat 262) into `st`.
i64 stat64k(u32 nr, u64 a0, u64 a1, u64 a2, Stat64k* st) {
    KWin w(st, sizeof(*st));
    switch (nr) {
        case 262: return call64(262, a0, a1, kp(st), a2);
        default: return call64(nr, a0, kp(st));
    }
}

i64 put_stat64(u32 ubuf, const Stat64k& k) {
    Stat64u o;
    memset(&o, 0, sizeof(o));
    o.dev = k.dev;
    o.ino32 = (u32)k.ino;
    o.mode = k.mode;
    o.nlink = (u32)k.nlink;
    o.uid = k.uid;
    o.gid = k.gid;
    o.rdev = k.rdev;
    o.size = k.size;
    o.blksize = (u32)k.blksize;
    o.blocks = (u64)k.blocks;
    o.atime = (u32)k.atime;
    o.atime_nsec = (u32)k.atime_nsec;
    o.mtime = (u32)k.mtime;
    o.mtime_nsec = (u32)k.mtime_nsec;
    o.ctime = (u32)k.ctime;
    o.ctime_nsec = (u32)k.ctime_nsec;
    o.ino = k.ino;
    return copy_to_user(up(ubuf), &o, sizeof(o)) ? 0 : -EFAULT;
}

i64 put_stat32(u32 ubuf, const Stat64k& k) {
    // old_valid_dev(): major and minor below 256, i.e. the encoding fits in 16 bits.
    if (k.dev > 0xffff || k.rdev > 0xffff) return -EOVERFLOW;
    if (k.size > MAX_NON_LFS || k.ino > 0xffffffffull) return -EOVERFLOW;
    Stat32u o;
    memset(&o, 0, sizeof(o));
    o.dev = (u32)k.dev;
    o.ino = (u32)k.ino;
    o.mode = (u16)k.mode;
    o.nlink = (u16)(k.nlink > 0xffff ? 0xffff : k.nlink);
    o.uid = (u16)high2low(k.uid);
    o.gid = (u16)high2low(k.gid);
    o.rdev = (u32)k.rdev;
    o.size = (u32)k.size;
    o.blksize = (u32)k.blksize;
    o.blocks = (u32)k.blocks;
    o.atime = (u32)k.atime;
    o.atime_nsec = (u32)k.atime_nsec;
    o.mtime = (u32)k.mtime;
    o.mtime_nsec = (u32)k.mtime_nsec;
    o.ctime = (u32)k.ctime;
    o.ctime_nsec = (u32)k.ctime_nsec;
    return copy_to_user(up(ubuf), &o, sizeof(o)) ? 0 : -EFAULT;
}

template <u32 NR, bool BIG> i64 c_statpath(u32 path, u32 ubuf) {
    Stat64k k;
    i64 r = stat64k(NR, path, 0, 0, &k);
    if (r < 0) return r;
    return BIG ? put_stat64(ubuf, k) : put_stat32(ubuf, k);
}
template <bool BIG> i64 c_fstat(i32 fd, u32 ubuf) {
    Stat64k k;
    i64 r = stat64k(5, (u64)(i64)fd, 0, 0, &k);
    if (r < 0) return r;
    return BIG ? put_stat64(ubuf, k) : put_stat32(ubuf, k);
}
i64 c_fstatat64(i32 dirfd, u32 path, u32 ubuf, u32 flags) {
    Stat64k k;
    i64 r = stat64k(262, (u64)(i64)dirfd, path, flags, &k);
    if (r < 0) return r;
    return put_stat64(ubuf, k);
}

// struct statfs of x86-64 (120 bytes).
struct Statfs64k {
    i64 type, bsize;
    u64 blocks, bfree, bavail, files, ffree;
    i32 fsid[2];
    i64 namelen, frsize, flags, spare[4];
};
static_assert(sizeof(Statfs64k) == 120);

i64 statfs64k(u32 nr, u64 a0, Statfs64k* k) {
    memset(k, 0, sizeof(*k));
    KWin w(k, sizeof(*k));
    return call64(nr, a0, kp(k));
}

i64 put_statfs32(u32 ubuf, const Statfs64k& k) {
    if (((u64)k.bsize | (u64)k.frsize | k.blocks | k.bfree | k.bavail) >> 32) return -EOVERFLOW;
    if ((k.files != ~0ull && (k.files >> 32)) || (k.ffree != ~0ull && (k.ffree >> 32))) return -EOVERFLOW;
    u32 o[16];
    memset(o, 0, sizeof(o));
    o[0] = (u32)k.type;
    o[1] = (u32)k.bsize;
    o[2] = (u32)k.blocks;
    o[3] = (u32)k.bfree;
    o[4] = (u32)k.bavail;
    o[5] = (u32)k.files;
    o[6] = (u32)k.ffree;
    o[7] = (u32)k.fsid[0];
    o[8] = (u32)k.fsid[1];
    o[9] = (u32)k.namelen;
    o[10] = (u32)k.frsize;
    o[11] = (u32)k.flags;
    return copy_to_user(up(ubuf), o, sizeof(o)) ? 0 : -EFAULT;
}

i64 put_statfs64(u32 ubuf, const Statfs64k& k) {
    if (((u64)k.bsize | (u64)k.frsize) >> 32) return -EOVERFLOW;
    struct __attribute__((packed)) {
        u32 type, bsize;
        u64 blocks, bfree, bavail, files, ffree;
        i32 fsid[2];
        u32 namelen, frsize, flags, spare[4];
    } o;
    static_assert(sizeof(o) == 84);
    memset(&o, 0, sizeof(o));
    o.type = (u32)k.type;
    o.bsize = (u32)k.bsize;
    o.blocks = k.blocks;
    o.bfree = k.bfree;
    o.bavail = k.bavail;
    o.files = k.files;
    o.ffree = k.ffree;
    o.fsid[0] = k.fsid[0];
    o.fsid[1] = k.fsid[1];
    o.namelen = (u32)k.namelen;
    o.frsize = (u32)k.frsize;
    o.flags = (u32)k.flags;
    return copy_to_user(up(ubuf), &o, sizeof(o)) ? 0 : -EFAULT;
}

i64 c_statfs(u32 path, u32 ubuf) {
    Statfs64k k;
    i64 r = statfs64k(137, path, &k);
    return r < 0 ? r : put_statfs32(ubuf, k);
}
i64 c_fstatfs(i32 fd, u32 ubuf) {
    Statfs64k k;
    i64 r = statfs64k(138, (u64)(i64)fd, &k);
    return r < 0 ? r : put_statfs32(ubuf, k);
}
i64 c_statfs64(u32 path, u32 sz, u32 ubuf) {
    if (sz != 84 && sz != 88) return -EINVAL;
    Statfs64k k;
    i64 r = statfs64k(137, path, &k);
    return r < 0 ? r : put_statfs64(ubuf, k);
}
i64 c_fstatfs64(i32 fd, u32 sz, u32 ubuf) {
    if (sz != 84 && sz != 88) return -EINVAL;
    Statfs64k k;
    i64 r = statfs64k(138, (u64)(i64)fd, &k);
    return r < 0 ? r : put_statfs64(ubuf, k);
}

// getdents(2) with struct linux_dirent of i386, converted from getdents64
// records. A 32-bit record is never longer than the 64-bit one, so whatever
// getdents64 returned for `count` bytes always fits.
i64 c_getdents(i32 fd, u32 udirp, u32 count) {
    if (count > 65536) count = 65536;
    u8* k = static_cast<u8*>(kmalloc(count ? count : 1));
    if (!k) return -ENOMEM;
    i64 r;
    {
        KWin w(k, count);
        r = call64(217, (u64)(i64)fd, kp(k), count);
    }
    if (r <= 0) {
        kfree(k);
        return r;
    }
    u8* o = static_cast<u8*>(kmalloc((usize)r));
    if (!o) {
        kfree(k);
        return -ENOMEM;
    }
    usize in = 0, out = 0;
    while (in < (usize)r) {
        u64 ino, off;
        u16 reclen;
        memcpy(&ino, k + in, 8);
        memcpy(&off, k + in + 8, 8);
        memcpy(&reclen, k + in + 16, 2);
        u8 type = k[in + 18];
        const char* name = reinterpret_cast<const char*>(k + in + 19);
        usize nlen = strlen(name);
        if (ino > 0xffffffffull) {
            r = -EOVERFLOW;
            break;
        }
        usize rl = (10 + nlen + 2 + 3) & ~(usize)3;
        memset(o + out, 0, rl);
        u32 ino32 = (u32)ino, off32 = (u32)off;
        u16 rl16 = (u16)rl;
        memcpy(o + out, &ino32, 4);
        memcpy(o + out + 4, &off32, 4);
        memcpy(o + out + 8, &rl16, 2);
        memcpy(o + out + 10, name, nlen);
        o[out + rl - 1] = type;
        out += rl;
        in += reclen;
    }
    if (r > 0) r = copy_to_user(up(udirp), o, out) ? (i64)out : -EFAULT;
    kfree(o);
    kfree(k);
    return r;
}

i64 c_llseek(i32 fd, u32 hi, u32 lo, u32 uresult, u32 whence) {
    i64 r = call64(8, (u64)(i64)fd, off64(lo, hi), whence);
    if (r < 0) return r;
    return copy_to_user(up(uresult), &r, 8) ? 0 : -EFAULT;
}

i64 c_pread64(i32 fd, u32 buf, u32 n, u32 lo, u32 hi) { return call64(17, (u64)(i64)fd, buf, n, off64(lo, hi)); }
i64 c_pwrite64(i32 fd, u32 buf, u32 n, u32 lo, u32 hi) { return call64(18, (u64)(i64)fd, buf, n, off64(lo, hi)); }
i64 c_truncate64(u32 path, u32 lo, u32 hi) { return call64(76, path, off64(lo, hi)); }
i64 c_ftruncate64(i32 fd, u32 lo, u32 hi) { return call64(77, (u64)(i64)fd, off64(lo, hi)); }
i64 c_fallocate(i32 fd, i32 mode, u32 ol, u32 oh, u32 ll, u32 lh) {
    return call64(285, (u64)(i64)fd, (u64)(i64)mode, off64(ol, oh), off64(ll, lh));
}
i64 c_fadvise64(i32 fd, u32 lo, u32 hi, u32 len, i32 advice) {
    return call64(221, (u64)(i64)fd, off64(lo, hi), len, (u64)(i64)advice);
}
i64 c_fadvise64_64(i32 fd, u32 ol, u32 oh, u32 ll, u32 lh, i32 advice) {
    return call64(221, (u64)(i64)fd, off64(ol, oh), off64(ll, lh), (u64)(i64)advice);
}
i64 c_readahead(i32 fd, u32 lo, u32 hi, u32 count) { return call64(187, (u64)(i64)fd, off64(lo, hi), count); }
i64 c_sync_file_range(i32 fd, u32 ol, u32 oh, u32 nl, u32 nh, u32 flags) {
    return call64(277, (u64)(i64)fd, off64(ol, oh), off64(nl, nh), flags);
}

i64 c_sendfile(i32 out, i32 in, u32 uoff, u32 count) {
    if (!uoff) return call64(40, (u64)(i64)out, (u64)(i64)in, 0, count);
    i32 o32;
    if (!copy_from_user(&o32, up(uoff), 4)) return -EFAULT;
    i64 k = o32;
    i64 r;
    {
        KWin w(&k, sizeof(k));
        r = call64(40, (u64)(i64)out, (u64)(i64)in, kp(&k), count);
    }
    o32 = (i32)k;
    if (!copy_to_user(up(uoff), &o32, 4)) return -EFAULT;
    return r;
}

// readv/writev family: struct iovec { u32 base; u32 len; }.
i64 rw_vec(u32 nr, i32 fd, u32 uiov, i32 cnt, u64 a3, u64 a4, u64 a5) {
    if (cnt < 0 || cnt > 1024) return -EINVAL;
    if (cnt == 0) return call64(nr, (u64)(i64)fd, 0, 0, a3, a4, a5);
    u32* i = static_cast<u32*>(kmalloc((usize)cnt * 8));
    u64* k = static_cast<u64*>(kmalloc((usize)cnt * 16));
    i64 r = 0;
    if (!i || !k) r = -ENOMEM;
    else if (!copy_from_user(i, up(uiov), (usize)cnt * 8)) r = -EFAULT;
    for (i32 n = 0; r == 0 && n < cnt; n++) {
        if ((i32)i[2 * n + 1] < 0) r = -EINVAL;
        k[2 * n] = i[2 * n];
        k[2 * n + 1] = i[2 * n + 1];
    }
    if (r == 0) {
        KWin w(k, (usize)cnt * 16);
        r = call64(nr, (u64)(i64)fd, kp(k), (u64)cnt, a3, a4, a5);
    }
    kfree(i);
    kfree(k);
    return r;
}
i64 c_readv(i32 fd, u32 iov, i32 cnt) { return rw_vec(19, fd, iov, cnt, 0, 0, 0); }
i64 c_writev(i32 fd, u32 iov, i32 cnt) { return rw_vec(20, fd, iov, cnt, 0, 0, 0); }
i64 c_preadv(i32 fd, u32 iov, i32 cnt, u32 lo, u32 hi) { return rw_vec(295, fd, iov, cnt, off64(lo, hi), 0, 0); }
i64 c_pwritev(i32 fd, u32 iov, i32 cnt, u32 lo, u32 hi) { return rw_vec(296, fd, iov, cnt, off64(lo, hi), 0, 0); }
i64 c_preadv2(i32 fd, u32 iov, i32 cnt, u32 lo, u32 hi, u32 flags) {
    return rw_vec(327, fd, iov, cnt, off64(lo, hi), 0, flags);
}
i64 c_pwritev2(i32 fd, u32 iov, i32 cnt, u32 lo, u32 hi, u32 flags) {
    return rw_vec(328, fd, iov, cnt, off64(lo, hi), 0, flags);
}

// fcntl: record locks are advisory no-ops in Nordlys (only l_type, the first
// field of both flock layouts, is ever written), so the 64-bit lock commands
// of fcntl64 just map onto the plain ones.
i64 c_fcntl64(i32 fd, i32 cmd, u32 arg) {
    switch (cmd) {
        case 12: cmd = 5; break;  // F_GETLK64
        case 13: cmd = 6; break;  // F_SETLK64
        case 14: cmd = 7; break;  // F_SETLKW64
        case 8:                   // F_SETOWN takes a (negative = process group) pid
            return call64(72, (u64)(i64)fd, (u64)(i64)cmd, (u64)(i64)(i32)arg);
    }
    return call64(72, (u64)(i64)fd, (u64)(i64)cmd, arg);
}
i64 c_fcntl(i32 fd, i32 cmd, u32 arg) {
    if (cmd == 12 || cmd == 13 || cmd == 14) return -EINVAL;
    return c_fcntl64(fd, cmd, arg);
}

// ---- memory -----------------------------------------------------------------------------------------

i64 c_mmap2(u32 addr, u32 len, u32 prot, u32 flags, i32 fd, u32 pgoff) {
    return call64(9, addr, len, prot, flags, (u64)(i64)fd, (u64)pgoff << 12);
}

// Old mmap(2): a pointer to { addr, len, prot, flags, fd, offset }.
i64 c_old_mmap(u32 uargs) {
    u32 a[6];
    if (!copy_from_user(a, up(uargs), sizeof(a))) return -EFAULT;
    if (a[5] & 0xfff) return -EINVAL;
    return call64(9, a[0], a[1], a[2], a[3], (u64)(i64)(i32)a[4], a[5]);
}

// ---- select / poll ----------------------------------------------------------------------------------

// Runs select/pselect6 with the three fd_sets bounced through the kernel.
// i386 fd_sets are arrays of 32-bit words; the bit layout is the same as on
// x86-64, only the number of bytes copied differs.
i64 select_common(i32 n, u32 uin, u32 uout, u32 uex, u32 utime, bool pselect, bool time64, u32 usig) {
    if (n < 0) return -EINVAL;
    u32 lim = nofile_limit();
    if ((u32)n > lim) n = (i32)lim;
    usize bytes32 = (((usize)n + 31) / 32) * 4;
    usize bytes64 = (((usize)n + 63) / 64) * 8;
    struct Hdr {
        Timespec64 ts;  // or Timeval64 for select
        u64 sig[2];
    };
    usize total = sizeof(Hdr) + 3 * bytes64;
    u8* k = static_cast<u8*>(kzalloc(total));
    if (!k) return -ENOMEM;
    Hdr* h = reinterpret_cast<Hdr*>(k);
    u8* sets[3] = {k + sizeof(Hdr), k + sizeof(Hdr) + bytes64, k + sizeof(Hdr) + 2 * bytes64};
    u32 user[3] = {uin, uout, uex};
    i64 r = 0;
    for (int i = 0; i < 3 && r == 0; i++)
        if (user[i] && bytes32 && !copy_from_user(sets[i], up(user[i]), bytes32)) r = -EFAULT;
    if (r == 0 && utime) {
        if (pselect) {
            if (!get_ts(utime, time64, &h->ts)) r = -EFAULT;
        } else {
            Timeval32 tv;
            if (!copy_from_user(&tv, up(utime), sizeof(tv))) r = -EFAULT;
            h->ts.sec = tv.sec;
            h->ts.nsec = tv.usec;  // Timeval64 has the same shape
        }
    }
    if (r == 0 && pselect && usig) {
        u32 s[2];  // { const sigset_t* ss; size_t ss_len; }
        if (!copy_from_user(s, up(usig), sizeof(s))) r = -EFAULT;
        h->sig[0] = s[0];
        h->sig[1] = s[1];
    }
    if (r == 0) {
        KWin w(k, total);
        u64 a[3];
        for (int i = 0; i < 3; i++) a[i] = user[i] ? kp(sets[i]) : 0;
        if (pselect)
            r = call64(270, (u64)n, a[0], a[1], a[2], utime ? kp(&h->ts) : 0, usig ? kp(h->sig) : 0);
        else
            r = call64(23, (u64)n, a[0], a[1], a[2], utime ? kp(&h->ts) : 0);
    }
    if (r >= 0)
        for (int i = 0; i < 3; i++)
            if (user[i] && bytes32 && !copy_to_user(up(user[i]), sets[i], bytes32)) r = -EFAULT;
    if (utime && r != -EFAULT) {
        // Linux updates the timeout with the time left.
        if (pselect) {
            put_ts(utime, time64, h->ts);
        } else {
            Timeval32 tv{(i32)h->ts.sec, (i32)h->ts.nsec};
            copy_to_user(up(utime), &tv, sizeof(tv));
        }
    }
    kfree(k);
    return r;
}

i64 c_select(i32 n, u32 in, u32 out, u32 ex, u32 tv) { return select_common(n, in, out, ex, tv, false, false, 0); }

i64 c_old_select(u32 uargs) {
    u32 a[5];
    if (!copy_from_user(a, up(uargs), sizeof(a))) return -EFAULT;
    return select_common((i32)a[0], a[1], a[2], a[3], a[4], false, false, 0);
}

i64 c_pselect6(i32 n, u32 in, u32 out, u32 ex, u32 ts, u32 sig) {
    return select_common(n, in, out, ex, ts, true, false, sig);
}
i64 c_pselect6_64(i32 n, u32 in, u32 out, u32 ex, u32 ts, u32 sig) {
    return select_common(n, in, out, ex, ts, true, true, sig);
}

i64 ppoll_common(u32 ufds, u32 nfds, u32 uts, u32 umask, u32 sz, bool time64) {
    if (!uts) return call64(271, ufds, nfds, 0, umask, sz);
    Timespec64 ts;
    if (!get_ts(uts, time64, &ts)) return -EFAULT;
    KWin w(&ts, sizeof(ts));
    return call64(271, ufds, nfds, kp(&ts), umask, sz);
}
i64 c_ppoll(u32 f, u32 n, u32 t, u32 m, u32 s) { return ppoll_common(f, n, t, m, s, false); }
i64 c_ppoll64(u32 f, u32 n, u32 t, u32 m, u32 s) { return ppoll_common(f, n, t, m, s, true); }

i64 c_epoll_pwait2(i32 epfd, u32 ev, i32 max, u32 uts, u32 umask, u32 sz) {
    if (!uts) return call64(441, (u64)(i64)epfd, ev, (u64)(i64)max, 0, umask, sz);
    Timespec64 ts;
    if (!get_ts(uts, true, &ts)) return -EFAULT;
    KWin w(&ts, sizeof(ts));
    return call64(441, (u64)(i64)epfd, ev, (u64)(i64)max, kp(&ts), umask, sz);
}

// ---- sockets --------------------------------------------------------------------------------------

// sendmsg/recvmsg and friends need struct msghdr conversion; there are no
// sockets they could operate on yet (only the socket(2) family check exists).
i64 c_sock_nomsg(i32 fd) { return call64(72, (u64)(i64)fd, 1, 0) < 0 ? -EBADF : -ENOTSOCK; }

// socketcall(call, args): i386 multiplexer for the socket calls.
i64 c_socketcall(i32 call, u32 uargs) {
    static constexpr u8 nargs[21] = {0, 3, 3, 3, 2, 3, 3, 3, 4, 4, 4, 6, 6, 2, 5, 5, 3, 3, 4, 5, 4};
    static constexpr u16 nr64[21] = {0, 41, 49, 42, 50, 43, 51, 52, 53, 44, 45, 44, 45, 48, 54, 55, 0, 0, 288, 0, 0};
    if (call < 1 || call > 20) return -EINVAL;
    u32 a[6] = {};
    if (!copy_from_user(a, up(uargs), nargs[call] * 4u)) return -EFAULT;
    switch (call) {
        case 9:   // send(fd, buf, len, flags) = sendto(..., NULL, 0)
        case 10:  // recv(fd, buf, len, flags) = recvfrom(..., NULL, 0)
            a[4] = a[5] = 0;
            break;
        case 16:  // sendmsg
        case 17:  // recvmsg
        case 19:  // recvmmsg
        case 20:  // sendmmsg
            return c_sock_nomsg((i32)a[0]);
    }
    return call64(nr64[call], (u64)(i64)(i32)a[0], a[1], a[2], a[3], a[4], a[5]);
}

i64 c_arch_prctl(i32, u32) { return -EINVAL; }

// umount(path): the original i386 call without flags.
i64 c_umount(u32 path) { return call64(166, path, 0); }

}  // namespace

// Registers the i386 system call table (Linux numbering, arch/x86/entry/syscalls/syscall_32.tbl).
void register_sys32() {
    // Unchanged forwards: i386 number -> x86-64 number.
    set32(0, &fwd<219>);   // restart_syscall
    set32(2, &fwd<57>);    // fork
    set32(3, &fwd<0>);     // read
    set32(4, &fwd<1>);     // write
    set32(5, &fwd<2>);     // open
    set32(6, &fwd<3>);     // close
    set32(8, &fwd<85>);    // creat
    set32(9, &fwd<86>);    // link
    set32(10, &fwd<87>);   // unlink
    set32(12, &fwd<80>);   // chdir
    set32(14, &fwd<133>);  // mknod
    set32(15, &fwd<90>);   // chmod
    set32(19, &fwd<8, 0b10>);    // lseek (off_t offset)
    set32(20, &fwd<39>);   // getpid
    set32(21, &fwd<165>);  // mount
    set32(22, &Wrap<c_umount>::call);
    set32(26, &fwd<101>);  // ptrace
    set32(27, &fwd<37>);   // alarm
    set32(29, &fwd<34>);   // pause
    set32(33, &fwd<21>);   // access
    set32(36, &fwd<162>);  // sync
    set32(37, &fwd<62>);   // kill
    set32(38, &fwd<82>);   // rename
    set32(39, &fwd<83>);   // mkdir
    set32(40, &fwd<84>);   // rmdir
    set32(41, &fwd<32>);   // dup
    set32(42, &fwd<22>);   // pipe
    set32(45, &fwd<12>);   // brk
    set32(51, &fwd<163>);  // acct
    set32(52, &fwd<166>);  // umount2
    set32(54, &fwd<16>);   // ioctl
    set32(57, &fwd<109>);  // setpgid
    set32(60, &fwd<95>);   // umask
    set32(61, &fwd<161>);  // chroot
    set32(63, &fwd<33>);   // dup2
    set32(64, &fwd<110>);  // getppid
    set32(65, &fwd<111>);  // getpgrp
    set32(66, &fwd<112>);  // setsid
    set32(74, &fwd<170>);  // sethostname
    set32(83, &fwd<88>);   // symlink
    set32(85, &fwd<89>);   // readlink
    set32(88, &fwd<169>);  // reboot
    set32(91, &fwd<11>);   // munmap
    set32(92, &fwd<76, 0b10>);   // truncate (off_t length)
    set32(93, &fwd<77, 0b10>);   // ftruncate
    set32(94, &fwd<91>);   // fchmod
    set32(96, &fwd<140>);  // getpriority
    set32(97, &fwd<141>);  // setpriority
    set32(103, &fwd<103>);  // syslog
    set32(111, &fwd<153>);  // vhangup
    set32(118, &fwd<74>);   // fsync
    set32(121, &fwd<171>);  // setdomainname
    set32(122, &fwd<63>);   // uname
    set32(125, &fwd<10>);   // mprotect
    set32(132, &fwd<121>);  // getpgid
    set32(133, &fwd<81>);   // fchdir
    set32(136, &fwd<135>);  // personality
    set32(143, &fwd<73>);   // flock
    set32(144, &fwd<26>);   // msync
    set32(147, &fwd<124>);  // getsid
    set32(148, &fwd<75>);   // fdatasync
    set32(150, &fwd<149>);  // mlock
    set32(151, &fwd<150>);  // munlock
    set32(152, &fwd<151>);  // mlockall
    set32(153, &fwd<152>);  // munlockall
    set32(154, &fwd<142>);  // sched_setparam
    set32(155, &fwd<143>);  // sched_getparam
    set32(156, &fwd<144>);  // sched_setscheduler
    set32(157, &fwd<145>);  // sched_getscheduler
    set32(158, &fwd<24>);   // sched_yield
    set32(159, &fwd<146>);  // sched_get_priority_max
    set32(160, &fwd<147>);  // sched_get_priority_min
    set32(163, &fwd<25>);   // mremap
    set32(168, &fwd<7>);    // poll
    set32(172, &fwd<157>);  // prctl
    set32(175, &fwd<14>);   // rt_sigprocmask
    set32(176, &fwd<127>);  // rt_sigpending
    set32(179, &fwd<130>);  // rt_sigsuspend
    set32(183, &fwd<79>);   // getcwd
    set32(184, &fwd<125>);  // capget
    set32(185, &fwd<126>);  // capset
    set32(190, &fwd<58>);   // vfork
    set32(198, &fwd<94>);   // lchown32
    set32(199, &fwd<102>);  // getuid32
    set32(200, &fwd<104>);  // getgid32
    set32(201, &fwd<107>);  // geteuid32
    set32(202, &fwd<108>);  // getegid32
    set32(203, &fwd<113>);  // setreuid32
    set32(204, &fwd<114>);  // setregid32
    set32(205, &fwd<115>);  // getgroups32
    set32(206, &fwd<116>);  // setgroups32
    set32(207, &fwd<93>);   // fchown32
    set32(208, &fwd<117>);  // setresuid32
    set32(209, &fwd<118>);  // getresuid32
    set32(210, &fwd<119>);  // setresgid32
    set32(211, &fwd<120>);  // getresgid32
    set32(212, &fwd<92>);   // chown32
    set32(213, &fwd<105>);  // setuid32
    set32(214, &fwd<106>);  // setgid32
    set32(215, &fwd<122>);  // setfsuid32
    set32(216, &fwd<123>);  // setfsgid32
    set32(217, &fwd<155>);  // pivot_root
    set32(218, &fwd<27>);   // mincore
    set32(219, &fwd<28>);   // madvise
    set32(220, &fwd<217>);  // getdents64
    set32(224, &fwd<186>);  // gettid
    for (u32 i = 0; i < 12; i++) {
        static constexpr Fn xattr[12] = {&fwd<188>, &fwd<189>, &fwd<190>, &fwd<191>, &fwd<192>, &fwd<193>,
                                         &fwd<194>, &fwd<195>, &fwd<196>, &fwd<197>, &fwd<198>, &fwd<199>};
        set32(226 + i, xattr[i]);  // setxattr .. fremovexattr
    }
    set32(238, &fwd<200>);  // tkill
    set32(239, &fwd<40>);   // sendfile64
    set32(241, &fwd<203>);  // sched_setaffinity
    set32(242, &fwd<204>);  // sched_getaffinity
    set32(254, &fwd<213>);  // epoll_create
    set32(255, &fwd<233>);  // epoll_ctl (struct epoll_event is 12 bytes in both ABIs)
    set32(256, &fwd<232>);  // epoll_wait
    set32(258, &fwd<218>);  // set_tid_address
    set32(270, &fwd<234>);  // tgkill
    set32(289, &fwd<251>);  // ioprio_set
    set32(290, &fwd<252>);  // ioprio_get
    set32(295, &fwd<257>);  // openat
    set32(296, &fwd<258>);  // mkdirat
    set32(297, &fwd<259>);  // mknodat
    set32(298, &fwd<260>);  // fchownat
    set32(301, &fwd<263>);  // unlinkat
    set32(302, &fwd<264>);  // renameat
    set32(303, &fwd<265>);  // linkat
    set32(304, &fwd<266>);  // symlinkat
    set32(305, &fwd<267>);  // readlinkat
    set32(306, &fwd<268>);  // fchmodat
    set32(307, &fwd<269>);  // faccessat
    set32(310, &fwd<272>);  // unshare
    set32(318, &fwd<309>);  // getcpu
    set32(319, &fwd<281>);  // epoll_pwait
    set32(321, &fwd<282>);  // signalfd
    set32(322, &fwd<283>);  // timerfd_create
    set32(323, &fwd<284>);  // eventfd
    set32(327, &fwd<289>);  // signalfd4
    set32(328, &fwd<290>);  // eventfd2
    set32(329, &fwd<291>);  // epoll_create1
    set32(330, &fwd<292>);  // dup3
    set32(331, &fwd<293>);  // pipe2
    set32(340, &fwd<302>);  // prlimit64
    set32(344, &fwd<306>);  // syncfs
    set32(353, &fwd<316>);  // renameat2
    set32(355, &fwd<318>);  // getrandom
    set32(356, &fwd<319>);  // memfd_create
    set32(359, &fwd<41>);   // socket
    set32(360, &fwd<53>);   // socketpair
    set32(361, &fwd<49>);   // bind
    set32(362, &fwd<42>);   // connect
    set32(363, &fwd<50>);   // listen
    set32(364, &fwd<288>);  // accept4
    set32(365, &fwd<55>);   // getsockopt
    set32(366, &fwd<54>);   // setsockopt
    set32(367, &fwd<51>);   // getsockname
    set32(368, &fwd<52>);   // getpeername
    set32(369, &fwd<44>);   // sendto
    set32(371, &fwd<45>);   // recvfrom
    set32(373, &fwd<48>);   // shutdown
    set32(375, &fwd<324>);  // membarrier
    set32(377, &fwd<326>);  // copy_file_range
    set32(383, &fwd<332>);  // statx
    set32(386, &fwd<334>);  // rseq
    set32(403, &fwd<228>);  // clock_gettime64
    set32(406, &fwd<229>);  // clock_getres_time64
    set32(410, &fwd<287>);  // timerfd_gettime64
    set32(423, &fwd<148>);  // sched_rr_get_interval_time64
    set32(435, &fwd<435>);  // clone3 (struct clone_args has 64-bit fields only)
    set32(436, &fwd<436>);  // close_range
    set32(437, &fwd<437>);  // openat2
    set32(439, &fwd<439>);  // faccessat2

    // Conversions.
    set32(7, &Wrap<c_waitpid>::call);
    set32(11, &Wrap<c_execve>::call);
    set32(13, &Wrap<c_time>::call);
    set32(16, &Wrap<c_lchown16>::call);
    set32(23, &Wrap<c_setuid16>::call);
    set32(24, &Wrap<c_getuid16>::call);
    set32(30, &Wrap<c_utime>::call);
    set32(34, &Wrap<c_nice>::call);
    set32(43, &Wrap<c_times>::call);
    set32(46, &Wrap<c_setgid16>::call);
    set32(47, &Wrap<c_getgid16>::call);
    set32(49, &Wrap<c_geteuid16>::call);
    set32(50, &Wrap<c_getegid16>::call);
    set32(55, &Wrap<c_fcntl>::call);
    set32(67, &Wrap<c_sigaction>::call);
    set32(70, &Wrap<c_setreuid16>::call);
    set32(71, &Wrap<c_setregid16>::call);
    set32(72, &Wrap<c_sigsuspend>::call);
    set32(73, &Wrap<c_sigpending>::call);
    set32(75, &Wrap<c_setrlimit>::call);
    set32(76, &Wrap<c_old_getrlimit>::call);
    set32(77, &Wrap<c_getrusage>::call);
    set32(78, &Wrap<c_gettimeofday>::call);
    set32(79, &Wrap<c_settimeofday>::call);
    set32(80, &Wrap<c_getgroups16>::call);
    set32(81, &Wrap<c_setgroups16>::call);
    set32(82, &Wrap<c_old_select>::call);
    set32(90, &Wrap<c_old_mmap>::call);
    set32(95, &Wrap<c_fchown16>::call);
    set32(99, &Wrap<c_statfs>::call);
    set32(100, &Wrap<c_fstatfs>::call);
    set32(102, &Wrap<c_socketcall>::call);
    set32(104, &Wrap<c_setitimer>::call);
    set32(105, &Wrap<c_getitimer>::call);
    set32(106, &Wrap<c_statpath<4, false>>::call);
    set32(107, &Wrap<c_statpath<6, false>>::call);
    set32(108, &Wrap<c_fstat<false>>::call);
    set32(114, &Wrap<c_wait4>::call);
    set32(116, &Wrap<c_sysinfo>::call);
    set32(117, &Wrap<enosys32>::call);  // ipc: System V IPC is not implemented
    set32(120, &Wrap<c_clone>::call);
    set32(126, &Wrap<c_sigprocmask>::call);
    set32(138, &Wrap<c_setfsuid16>::call);
    set32(139, &Wrap<c_setfsgid16>::call);
    set32(140, &Wrap<c_llseek>::call);
    set32(141, &Wrap<c_getdents>::call);
    set32(142, &Wrap<c_select>::call);
    set32(145, &Wrap<c_readv>::call);
    set32(146, &Wrap<c_writev>::call);
    set32(161, &Wrap<c_sched_rr_get_interval>::call);
    set32(162, &Wrap<c_nanosleep>::call);
    set32(164, &Wrap<c_setresuid16>::call);
    set32(165, &Wrap<c_getresuid16>::call);
    set32(170, &Wrap<c_setresgid16>::call);
    set32(171, &Wrap<c_getresgid16>::call);
    set32(174, &Wrap<c_rt_sigaction>::call);
    set32(177, &Wrap<c_rt_sigtimedwait>::call);
    set32(178, &Wrap<c_rt_sigqueueinfo>::call);
    set32(180, &Wrap<c_pread64>::call);
    set32(181, &Wrap<c_pwrite64>::call);
    set32(182, &Wrap<c_chown16>::call);
    set32(186, &Wrap<c_sigaltstack>::call);
    set32(187, &Wrap<c_sendfile>::call);
    set32(191, &Wrap<c_ugetrlimit>::call);
    set32(192, &Wrap<c_mmap2>::call);
    set32(193, &Wrap<c_truncate64>::call);
    set32(194, &Wrap<c_ftruncate64>::call);
    set32(195, &Wrap<c_statpath<4, true>>::call);
    set32(196, &Wrap<c_statpath<6, true>>::call);
    set32(197, &Wrap<c_fstat<true>>::call);
    set32(221, &Wrap<c_fcntl64>::call);
    set32(225, &Wrap<c_readahead>::call);
    set32(240, &Wrap<c_futex>::call);
    set32(250, &Wrap<c_fadvise64>::call);
    set32(264, &Wrap<c_clock_settime>::call);
    set32(265, &Wrap<c_clock_gettime>::call);
    set32(266, &Wrap<c_clock_getres>::call);
    set32(267, &Wrap<c_clock_nanosleep>::call);
    set32(268, &Wrap<c_statfs64>::call);
    set32(269, &Wrap<c_fstatfs64>::call);
    set32(271, &Wrap<c_utimes>::call);
    set32(272, &Wrap<c_fadvise64_64>::call);
    set32(284, &Wrap<c_waitid>::call);
    set32(299, &Wrap<c_futimesat>::call);
    set32(300, &Wrap<c_fstatat64>::call);
    set32(308, &Wrap<c_pselect6>::call);
    set32(309, &Wrap<c_ppoll>::call);
    set32(311, &Wrap<c_set_robust_list>::call);
    set32(312, &Wrap<c_get_robust_list>::call);
    set32(314, &Wrap<c_sync_file_range>::call);
    set32(320, &Wrap<c_utimensat>::call);
    set32(324, &Wrap<c_fallocate>::call);
    set32(325, &Wrap<c_timerfd_settime>::call);
    set32(326, &Wrap<c_timerfd_gettime>::call);
    set32(333, &Wrap<c_preadv>::call);
    set32(334, &Wrap<c_pwritev>::call);
    set32(335, &Wrap<c_rt_tgsigqueueinfo>::call);
    set32(358, &Wrap<c_execveat>::call);
    set32(370, &Wrap<c_sock_nomsg>::call);  // sendmsg
    set32(372, &Wrap<c_sock_nomsg>::call);  // recvmsg
    set32(378, &Wrap<c_preadv2>::call);
    set32(379, &Wrap<c_pwritev2>::call);
    set32(384, &Wrap<c_arch_prctl>::call);
    set32(404, &Wrap<c_clock_settime64>::call);
    set32(407, &Wrap<c_clock_nanosleep64>::call);
    set32(411, &Wrap<c_timerfd_settime64>::call);
    set32(412, &Wrap<c_utimensat64>::call);
    set32(413, &Wrap<c_pselect6_64>::call);
    set32(414, &Wrap<c_ppoll64>::call);
    set32(421, &Wrap<c_rt_sigtimedwait64>::call);
    set32(422, &Wrap<c_futex64>::call);
    set32(441, &Wrap<c_epoll_pwait2>::call);
}

}  // namespace sys
