// Clocks and sleeping: clock_gettime/getres/settime, nanosleep,
// clock_nanosleep, gettimeofday, settimeofday, time.
#include <kernel/log.h>
#include <kernel/syscall.h>
#include <kernel/time.h>

using namespace err;

namespace sys {
void set(u32 nr, Fn f);

// Shared with other system call files (timerfd, POSIX timers).
u64 thread_cpu_ns(Thread* t) {
    u64 v = t->utime_ns + t->stime_ns;
    if (t == current_thread()) v += time::monotonic_ns() - t->last_switch_in;
    return v;
}

u64 process_cpu_ns(Process* p) {
    u64 v = p->utime_ns + p->stime_ns;
    bool irq = p->lock.lock();
    for (Thread* t : p->threads) v += t->utime_ns + t->stime_ns;
    p->lock.unlock(irq);
    Thread* cur = current_thread();
    if (cur->process == p) v += time::monotonic_ns() - cur->last_switch_in;
    return v;
}

constexpr int CLOCK_REALTIME = 0, CLOCK_MONOTONIC = 1, CLOCK_PROCESS_CPUTIME_ID = 2, CLOCK_THREAD_CPUTIME_ID = 3,
              CLOCK_MONOTONIC_RAW = 4, CLOCK_REALTIME_COARSE = 5, CLOCK_MONOTONIC_COARSE = 6, CLOCK_BOOTTIME = 7,
              CLOCK_REALTIME_ALARM = 8, CLOCK_BOOTTIME_ALARM = 9, CLOCK_TAI = 11;

// Reads clock `clk`; returns 0 or -EINVAL.
i64 clock_read(int clk, u64* ns) {
    switch (clk) {
        case CLOCK_REALTIME:
        case CLOCK_REALTIME_COARSE:
        case CLOCK_REALTIME_ALARM:
        case CLOCK_TAI: *ns = time::realtime_ns(); return 0;
        case CLOCK_MONOTONIC:
        case CLOCK_MONOTONIC_RAW:
        case CLOCK_MONOTONIC_COARSE:
        case CLOCK_BOOTTIME:
        case CLOCK_BOOTTIME_ALARM: *ns = time::monotonic_ns(); return 0;
        case CLOCK_PROCESS_CPUTIME_ID: *ns = process_cpu_ns(current_process()); return 0;
        case CLOCK_THREAD_CPUTIME_ID: *ns = thread_cpu_ns(current_thread()); return 0;
    }
    if (clk < 0) {
        // Dynamic CPU clocks: ~pid << 3 | type, bit 2 = per thread.
        i32 id = ~(clk >> 3);
        bool per_thread = clk & 4;
        if ((clk & 3) == 3) return -EINVAL;
        Thread* t = current_thread();
        if (per_thread) {
            if (id != 0 && id != (i32)t->tid) return -EINVAL;
            *ns = thread_cpu_ns(t);
        } else {
            if (id != 0 && id != t->process->pid) return -EINVAL;
            *ns = process_cpu_ns(t->process);
        }
        return 0;
    }
    return -EINVAL;
}

namespace {

struct KTimespec {
    i64 sec, nsec;
};
struct KTimeval {
    i64 sec, usec;
};

void ns_to_ts(u64 ns, KTimespec* ts) {
    ts->sec = (i64)(ns / 1000000000ull);
    ts->nsec = (i64)(ns % 1000000000ull);
}

i64 read_ts(const KTimespec* uts, u64* ns) {
    KTimespec ts;
    if (!copy_from_user(&ts, uts, sizeof(ts))) return -EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000) return -EINVAL;
    *ns = (u64)ts.sec * 1000000000ull + (u64)ts.nsec;
    return 0;
}

bool is_root() { return current_process()->cred.euid == 0; }

i64 sys_clock_gettime(int clk, KTimespec* uts) {
    u64 ns;
    i64 r = clock_read(clk, &ns);
    if (r < 0) return r;
    KTimespec ts;
    ns_to_ts(ns, &ts);
    return copy_to_user(uts, &ts, sizeof(ts)) ? 0 : -EFAULT;
}

i64 sys_clock_getres(int clk, KTimespec* uts) {
    u64 dummy;
    i64 r = clock_read(clk, &dummy);
    if (r < 0) return r;
    if (!uts) return 0;
    KTimespec ts{0, 1};
    return copy_to_user(uts, &ts, sizeof(ts)) ? 0 : -EFAULT;
}

i64 sys_clock_settime(int clk, const KTimespec* uts) {
    if (clk != CLOCK_REALTIME) return -EINVAL;
    if (!is_root()) return -EPERM;
    u64 ns;
    i64 r = read_ts(uts, &ns);
    if (r < 0) return r;
    time::set_realtime_ns(ns);
    return 0;
}

i64 sys_gettimeofday(KTimeval* utv, i32* utz) {
    if (utv) {
        u64 ns = time::realtime_ns();
        KTimeval tv{(i64)(ns / 1000000000ull), (i64)((ns % 1000000000ull) / 1000)};
        if (!copy_to_user(utv, &tv, sizeof(tv))) return -EFAULT;
    }
    if (utz) {
        i32 tz[2] = {0, 0};
        if (!copy_to_user(utz, tz, sizeof(tz))) return -EFAULT;
    }
    return 0;
}

i64 sys_settimeofday(const KTimeval* utv, const i32*) {
    if (!is_root()) return -EPERM;
    if (!utv) return 0;
    KTimeval tv;
    if (!copy_from_user(&tv, utv, sizeof(tv))) return -EFAULT;
    if (tv.sec < 0 || tv.usec < 0 || tv.usec >= 1000000) return -EINVAL;
    time::set_realtime_ns((u64)tv.sec * 1000000000ull + (u64)tv.usec * 1000ull);
    return 0;
}

i64 sys_time(i64* ut) {
    i64 v = (i64)(time::realtime_ns() / 1000000000ull);
    if (ut && !copy_to_user(ut, &v, sizeof(v))) return -EFAULT;
    return v;
}

// Sleeps until the monotonic `deadline`; on a signal stores the remaining
// time and arranges for restart_syscall(2) to continue the sleep.
i64 nanosleep_restart(Thread* t);

i64 sleep_relative(u64 deadline, u64 urem) {
    int r = sched::sleep_until(deadline, true);
    if (r == WAIT_OK) return 0;
    u64 now = time::monotonic_ns();
    u64 left = deadline > now ? deadline - now : 0;
    if (urem) {
        KTimespec ts;
        ns_to_ts(left, &ts);
        if (!copy_to_user(reinterpret_cast<void*>(urem), &ts, sizeof(ts))) return -EFAULT;
    }
    Thread* t = current_thread();
    t->restart_fn = nanosleep_restart;
    t->restart_data[0] = deadline;
    t->restart_data[1] = urem;
    return -ERESTART_RESTARTBLOCK;
}

i64 nanosleep_restart(Thread* t) { return sleep_relative(t->restart_data[0], t->restart_data[1]); }

i64 sys_nanosleep(const KTimespec* ureq, KTimespec* urem) {
    u64 ns;
    i64 r = read_ts(ureq, &ns);
    if (r < 0) return r;
    return sleep_relative(time::monotonic_ns() + ns, reinterpret_cast<u64>(urem));
}

i64 sys_clock_nanosleep(int clk, int flags, const KTimespec* ureq, KTimespec* urem) {
    bool realtime;
    switch (clk) {
        case CLOCK_REALTIME:
        case CLOCK_TAI: realtime = true; break;
        case CLOCK_MONOTONIC:
        case CLOCK_BOOTTIME: realtime = false; break;
        case CLOCK_PROCESS_CPUTIME_ID:
        case CLOCK_THREAD_CPUTIME_ID: return -EOPNOTSUPP;
        default: return -EINVAL;
    }
    u64 ns;
    i64 r = read_ts(ureq, &ns);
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
        int w = sched::sleep_until(deadline, true);
        return w == WAIT_OK ? 0 : -ERESTARTNOHAND;
    }
    return sleep_relative(now + ns, reinterpret_cast<u64>(urem));
}

}  // namespace

void register_time() {
    set(35, &Wrap<sys_nanosleep>::call);
    set(96, &Wrap<sys_gettimeofday>::call);
    set(164, &Wrap<sys_settimeofday>::call);
    set(201, &Wrap<sys_time>::call);
    set(227, &Wrap<sys_clock_settime>::call);
    set(228, &Wrap<sys_clock_gettime>::call);
    set(229, &Wrap<sys_clock_getres>::call);
    set(230, &Wrap<sys_clock_nanosleep>::call);
}

}  // namespace sys
