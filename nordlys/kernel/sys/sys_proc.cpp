// Process, thread, identity and resource system calls.
#include <kernel/futex.h>
#include <kernel/lifecycle.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/signal.h>
#include <kernel/syscall.h>
#include <kernel/time.h>
#include <kernel/tty.h>
#include <kernel/uts.h>
#include <kernel/version.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);
extern "C" size_t strlcpy(char*, const char*, size_t);
void random_fill(void* buf, usize n);
u64 sched_loadavg_fixed(int which);

using namespace err;
using nstd::RefPtr;
using nstd::String;

Utsname g_uts;

namespace sys {
void set(u32 nr, Fn f);

// execveat(2); `compat` selects 32-bit argv/envp pointer arrays (i386 programs).
i64 execveat_common(int dirfd, const char* upath, u64 argv, u64 envp, u32 flags, bool compat) {
    if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) return -EINVAL;
    String path;
    i64 r = get_path(upath, &path, flags & AT_EMPTY_PATH);
    if (r < 0) return r;
    if (!path.empty() && path[0] == '/') return exec::execve_path(frame(), nstd::move(path), argv, envp, compat);
    Path base;
    r = dirfd_base(dirfd, &base);
    if (r < 0) return r;
    if (!base.valid()) {
        if (path.empty()) return -ENOENT;
        return exec::execve_path(frame(), nstd::move(path), argv, envp, compat);
    }
    Process* p = current_process();
    String abs;
    r = vfs::path_of(base, p->fs->root, &abs);
    if (r < 0) return r;
    if (!path.empty()) {
        if (abs.size() > 1) abs.append('/');
        abs.append(path.view());
    }
    return exec::execve_path(frame(), nstd::move(abs), argv, envp, compat);
}

namespace {

// ---- clone / exec / exit / wait ----------------------------------------------------------
i64 sys_clone(u64 flags, u64 stack, u64 ptid, u64 ctid, u64 tls) {
    CloneArgs a;
    a.flags = flags & ~0xffull;
    a.exit_signal = flags & 0xff;
    a.stack = stack;
    a.parent_tid = ptid;
    a.child_tid = ctid;
    a.tls = tls;
    return proc::do_clone(frame(), a);
}

struct CloneArgsUser {
    u64 flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls, set_tid, set_tid_size, cgroup;
};

i64 sys_clone3(const CloneArgsUser* uargs, usize size) {
    if (size < 64 || size > 4096) return -EINVAL;
    CloneArgsUser u{};
    if (!copy_from_user(&u, uargs, size < sizeof(u) ? size : sizeof(u))) return -EFAULT;
    if (u.exit_signal > 64 || u.set_tid_size) return -EINVAL;
    if (u.flags & CLONE_PIDFD) return -EINVAL;
    CloneArgs a;
    a.flags = u.flags;
    a.exit_signal = u.exit_signal;
    a.stack = u.stack ? u.stack + u.stack_size : 0;
    a.parent_tid = u.parent_tid;
    a.child_tid = u.child_tid;
    a.tls = u.tls;
    return proc::do_clone(frame(), a);
}

i64 sys_fork() { return sys_clone(17, 0, 0, 0, 0); }
i64 sys_vfork() { return sys_clone(CLONE_VM | CLONE_VFORK | 17, 0, 0, 0, 0); }

i64 sys_execve(const char* path, u64 argv, u64 envp) { return exec::execve(frame(), path, argv, envp, false); }

i64 sys_execveat(int dirfd, const char* upath, u64 argv, u64 envp, u32 flags) {
    return execveat_common(dirfd, upath, argv, envp, flags, false);
}

i64 sys_exit(int code) { proc::exit_thread(code); }
i64 sys_exit_group(int code) { proc::exit_group((code & 0xff) << 8); }

struct Timeval {
    i64 sec, usec;
};
struct Rusage {
    Timeval utime, stime;
    i64 maxrss, ixrss, idrss, isrss, minflt, majflt, nswap, inblock, oublock, msgsnd, msgrcv, nsignals, nvcsw,
        nivcsw;
};
static_assert(sizeof(Rusage) == 144);

void ns_to_tv(u64 ns, Timeval* tv) {
    tv->sec = (i64)(ns / 1000000000ull);
    tv->usec = (i64)((ns % 1000000000ull) / 1000);
}

i64 sys_wait4(i64 pid, int* ustatus, u32 options, Rusage* uru) {
    if (options & ~(WNOHANG | WUNTRACED | WCONTINUED | WALL | WCLONE | WNOTHREAD)) return -EINVAL;
    if (pid == (i64)0x80000000ll * -1) return -ESRCH;
    WaitResult res;
    i64 r = proc::do_wait((i64)(i32)pid, options | WEXITED, &res);
    if (r <= 0) return r;
    if (ustatus && !copy_to_user(ustatus, &res.status, 4)) return -EFAULT;
    if (uru) {
        Rusage ru{};
        ns_to_tv(res.utime_ns, &ru.utime);
        ns_to_tv(res.stime_ns, &ru.stime);
        if (!copy_to_user(uru, &ru, sizeof(ru))) return -EFAULT;
    }
    return r;
}

i64 sys_waitid(int idtype, i64 id, u8* uinfo, u32 options, Rusage* uru) {
    if (!(options & (WEXITED | WUNTRACED | WCONTINUED))) return -EINVAL;
    i64 pid;
    switch (idtype) {
        case 0: pid = -1; break;  // P_ALL
        case 1: pid = (i32)id; if (pid <= 0) return -EINVAL; break;
        case 2: pid = id ? -(i64)(i32)id : 0; break;  // P_PGID
        default: return -EINVAL;
    }
    WaitResult res;
    i64 r = proc::do_wait(pid, options, &res);
    if (r < 0) return r;
    u8 si[128];
    memset(si, 0, sizeof(si));
    if (r > 0) {
        int signo = 17;
        memcpy(si, &signo, 4);
        memcpy(si + 8, &res.code, 4);
        memcpy(si + 16, &res.pid, 4);
        memcpy(si + 20, &res.uid, 4);
        memcpy(si + 24, &res.si_status, 4);
    }
    if (uinfo && !copy_to_user(uinfo, si, sizeof(si))) return -EFAULT;
    if (uru) {
        Rusage ru{};
        ns_to_tv(res.utime_ns, &ru.utime);
        ns_to_tv(res.stime_ns, &ru.stime);
        if (!copy_to_user(uru, &ru, sizeof(ru))) return -EFAULT;
    }
    return 0;
}

// ---- ids ---------------------------------------------------------------------------------
i64 sys_getpid() { return current_process()->pid; }
i64 sys_gettid() { return current_thread()->tid; }
i64 sys_getppid() {
    MutexGuard g(proc::g_tree_lock);
    Process* p = current_process()->parent;
    return p ? p->pid : 0;
}
i64 sys_getuid() { return current_process()->cred.uid; }
i64 sys_geteuid() { return current_process()->cred.euid; }
i64 sys_getgid() { return current_process()->cred.gid; }
i64 sys_getegid() { return current_process()->cred.egid; }

bool is_root() { return current_process()->cred.euid == 0; }

i64 sys_setuid(u32 uid) {
    Credentials& c = current_process()->cred;
    if (c.euid == 0) c.uid = c.euid = c.suid = c.fsuid = uid;
    else if (uid == c.uid || uid == c.suid) c.euid = c.fsuid = uid;
    else return -EPERM;
    return 0;
}

i64 sys_setgid(u32 gid) {
    Credentials& c = current_process()->cred;
    if (c.euid == 0) c.gid = c.egid = c.sgid = c.fsgid = gid;
    else if (gid == c.gid || gid == c.sgid) c.egid = c.fsgid = gid;
    else return -EPERM;
    return 0;
}

i64 sys_setresuid(u32 r, u32 e, u32 s) {
    Credentials& c = current_process()->cred;
    auto ok = [&](u32 v) { return v == (u32)-1 || c.euid == 0 || v == c.uid || v == c.euid || v == c.suid; };
    if (!ok(r) || !ok(e) || !ok(s)) return -EPERM;
    if (r != (u32)-1) c.uid = r;
    if (e != (u32)-1) c.euid = e;
    if (s != (u32)-1) c.suid = s;
    c.fsuid = c.euid;
    return 0;
}

i64 sys_setresgid(u32 r, u32 e, u32 s) {
    Credentials& c = current_process()->cred;
    auto ok = [&](u32 v) { return v == (u32)-1 || c.euid == 0 || v == c.gid || v == c.egid || v == c.sgid; };
    if (!ok(r) || !ok(e) || !ok(s)) return -EPERM;
    if (r != (u32)-1) c.gid = r;
    if (e != (u32)-1) c.egid = e;
    if (s != (u32)-1) c.sgid = s;
    c.fsgid = c.egid;
    return 0;
}

i64 sys_setreuid(u32 r, u32 e) {
    Credentials& c = current_process()->cred;
    u32 old_ruid = c.uid;
    i64 res = sys_setresuid(r, e, (u32)-1);
    if (res == 0 && (r != (u32)-1 || (e != (u32)-1 && e != old_ruid))) c.suid = c.euid;
    return res;
}

i64 sys_setregid(u32 r, u32 e) {
    Credentials& c = current_process()->cred;
    u32 old_rgid = c.gid;
    i64 res = sys_setresgid(r, e, (u32)-1);
    if (res == 0 && (r != (u32)-1 || (e != (u32)-1 && e != old_rgid))) c.sgid = c.egid;
    return res;
}

i64 sys_getresuid(u32* r, u32* e, u32* s) {
    const Credentials& c = current_process()->cred;
    if (!put_user(r, c.uid) || !put_user(e, c.euid) || !put_user(s, c.suid)) return -EFAULT;
    return 0;
}

i64 sys_getresgid(u32* r, u32* e, u32* s) {
    const Credentials& c = current_process()->cred;
    if (!put_user(r, c.gid) || !put_user(e, c.egid) || !put_user(s, c.sgid)) return -EFAULT;
    return 0;
}

i64 sys_setfsuid(u32 uid) {
    Credentials& c = current_process()->cred;
    u32 old = c.fsuid;
    if (c.euid == 0 || uid == c.uid || uid == c.euid || uid == c.suid) c.fsuid = uid;
    return old;
}

i64 sys_setfsgid(u32 gid) {
    Credentials& c = current_process()->cred;
    u32 old = c.fsgid;
    if (c.euid == 0 || gid == c.gid || gid == c.egid || gid == c.sgid) c.fsgid = gid;
    return old;
}

i64 sys_getgroups(int size, u32* list) {
    const Credentials& c = current_process()->cred;
    if (size < 0) return -EINVAL;
    if (size == 0) return c.ngroups;
    if ((u32)size < c.ngroups) return -EINVAL;
    if (c.ngroups && !copy_to_user(list, c.groups, c.ngroups * 4)) return -EFAULT;
    return c.ngroups;
}

i64 sys_setgroups(int size, const u32* list) {
    if (!is_root()) return -EPERM;
    if (size < 0 || size > 16) return -EINVAL;
    Credentials& c = current_process()->cred;
    u32 g[16];
    if (size && !copy_from_user(g, list, (usize)size * 4)) return -EFAULT;
    memcpy(c.groups, g, (usize)size * 4);
    c.ngroups = (u32)size;
    return 0;
}

// ---- sessions and process groups -----------------------------------------------------------
i64 sys_setpgid(i32 pid, i32 pgid) {
    Process* self = current_process();
    if (pgid < 0) return -EINVAL;
    MutexGuard g(proc::g_tree_lock);
    Process* p = pid == 0 ? self : proc::find(pid);
    if (!p || p->reaped) return -ESRCH;
    if (p != self) {
        if (p->parent != self) return -ESRCH;
        if (p->sid != self->sid) return -EPERM;
        if (p->did_exec) return -EACCES;
    }
    if (p->pid == p->sid) return -EPERM;  // session leader
    if (pgid == 0) pgid = p->pid;
    if (pgid != p->pid) {
        bool found = false;
        for (Process* q : proc::g_all)
            if (q->pgid == pgid && q->sid == p->sid && !q->zombie) {
                found = true;
                break;
            }
        if (!found) return -EPERM;
    }
    p->pgid = pgid;
    return 0;
}

i64 sys_getpgid(i32 pid) {
    if (pid == 0) return current_process()->pgid;
    MutexGuard g(proc::g_tree_lock);
    Process* p = proc::find(pid);
    if (!p || p->reaped) return -ESRCH;
    return p->pgid;
}
i64 sys_getpgrp() { return current_process()->pgid; }

i64 sys_getsid(i32 pid) {
    if (pid == 0) return current_process()->sid;
    MutexGuard g(proc::g_tree_lock);
    Process* p = proc::find(pid);
    if (!p || p->reaped) return -ESRCH;
    return p->sid;
}

i64 sys_setsid() {
    Process* p = current_process();
    Tty* old = nullptr;
    {
        MutexGuard g(proc::g_tree_lock);
        for (Process* q : proc::g_all)
            if (q->pgid == p->pid && !q->reaped) return -EPERM;
        p->sid = p->pid;
        p->pgid = p->pid;
        old = p->ctty;
        p->ctty = nullptr;
    }
    if (old) tty::put(old);
    return p->pid;
}

// ---- system information ------------------------------------------------------------------------
i64 sys_uname(Utsname* u) {
    Utsname v = g_uts;
    Personality pers = current_process()->personality;
    if (pers == Personality::Linux64 || pers == Personality::Linux32) {
        strlcpy(v.sysname, "Linux", sizeof(v.sysname));
        strlcpy(v.release, LINUX_COMPAT_RELEASE, sizeof(v.release));
    }
    return copy_to_user(u, &v, sizeof(v)) ? 0 : -EFAULT;
}

i64 set_uts_field(char* field, const char* ustr, int len) {
    if (!is_root()) return -EPERM;
    if (len < 0 || len > 64) return -EINVAL;
    char buf[65];
    if (!copy_from_user(buf, ustr, (usize)len)) return -EFAULT;
    buf[len] = 0;
    memcpy(field, buf, (usize)len + 1);
    return 0;
}
i64 sys_sethostname(const char* name, int len) { return set_uts_field(g_uts.nodename, name, len); }
i64 sys_setdomainname(const char* name, int len) { return set_uts_field(g_uts.domainname, name, len); }

struct SysInfo {
    i64 uptime;
    u64 loads[3];
    u64 totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    u16 procs, pad;
    u32 pad2;
    u64 totalhigh, freehigh;
    u32 mem_unit;
    char f[4];
};
static_assert(sizeof(SysInfo) == 112);

i64 sys_sysinfo(SysInfo* u) {
    SysInfo s{};
    s.uptime = (i64)(time::monotonic_ns() / 1000000000ull);
    for (int i = 0; i < 3; i++) s.loads[i] = sched_loadavg_fixed(i) << 5;  // SI_LOAD_SHIFT 16
    s.totalram = pmm::total_pages() * 4096;
    s.freeram = pmm::free_page_count() * 4096;
    s.procs = (u16)proc::count();
    s.mem_unit = 1;
    return copy_to_user(u, &s, sizeof(s)) ? 0 : -EFAULT;
}

i64 sys_times(u64* ubuf) {
    Process* p = current_process();
    u64 ut = p->utime_ns, st = p->stime_ns;
    {
        bool irq = p->lock.lock();
        for (Thread* t : p->threads) {
            ut += t->utime_ns;
            st += t->stime_ns;
        }
        p->lock.unlock(irq);
    }
    if (ubuf) {
        u64 v[4] = {ut / 10000000ull, st / 10000000ull, p->cutime_ns / 10000000ull, p->cstime_ns / 10000000ull};
        if (!copy_to_user(ubuf, v, sizeof(v))) return -EFAULT;
    }
    return (i64)(time::monotonic_ns() / 10000000ull);
}

i64 sys_getrusage(int who, Rusage* uru) {
    Process* p = current_process();
    Rusage ru{};
    u64 ut = 0, st = 0;
    if (who == 0 || who == 1) {  // RUSAGE_SELF / RUSAGE_THREAD
        Thread* cur = current_thread();
        if (who == 1) {
            ut = cur->utime_ns;
            st = cur->stime_ns;
        } else {
            ut = p->utime_ns;
            st = p->stime_ns;
            bool irq = p->lock.lock();
            for (Thread* t : p->threads) {
                ut += t->utime_ns;
                st += t->stime_ns;
            }
            p->lock.unlock(irq);
        }
        ru.maxrss = p->mm ? (i64)(p->mm->resident_pages() * 4) : 0;
        ru.minflt = (i64)p->minflt;
        ru.majflt = (i64)p->majflt;
        ru.nvcsw = (i64)cur->nvcsw;
        ru.nivcsw = (i64)cur->nivcsw;
    } else if (who == -1) {  // RUSAGE_CHILDREN
        ut = p->cutime_ns;
        st = p->cstime_ns;
    } else {
        return -EINVAL;
    }
    ns_to_tv(ut, &ru.utime);
    ns_to_tv(st, &ru.stime);
    return copy_to_user(uru, &ru, sizeof(ru)) ? 0 : -EFAULT;
}

i64 sys_prlimit64(i32 pid, u32 res, const RLimit* unew, RLimit* uold) {
    if (res >= (u32)RLIMIT_COUNT) return -EINVAL;
    Process* p = current_process();
    if (pid && pid != p->pid) {
        // Only our own process is supported.
        MutexGuard g(proc::g_tree_lock);
        Process* q = proc::find(pid);
        if (!q || q->reaped) return -ESRCH;
        if (!is_root()) return -EPERM;
        p = q;
    }
    RLimit old = p->rlimits[res];
    if (unew) {
        RLimit n;
        if (!copy_from_user(&n, unew, sizeof(n))) return -EFAULT;
        if (n.cur > n.max) return -EINVAL;
        if (n.max > old.max && !is_root()) return -EPERM;
        if (res == 7 && n.max > 1048576) return -EPERM;  // RLIMIT_NOFILE above nr_open
        p->rlimits[res] = n;
    }
    if (uold && !copy_to_user(uold, &old, sizeof(old))) return -EFAULT;
    return 0;
}
i64 sys_getrlimit(u32 res, RLimit* u) { return sys_prlimit64(0, res, nullptr, u); }
i64 sys_setrlimit(u32 res, const RLimit* u) { return sys_prlimit64(0, res, u, nullptr); }

i64 sys_personality(u64 persona) {
    Process* p = current_process();
    u64 old = p->personality_flags;
    if (persona != 0xffffffffull) p->personality_flags = persona;
    return (i64)old;
}

i64 sys_getpriority(int which, int who) {
    if (which != 0 || (who != 0 && who != current_process()->pid)) {
        if (which < 0 || which > 2) return -EINVAL;
    }
    return 20 - current_process()->nice;
}

i64 sys_setpriority(int which, int who, int prio) {
    if (which < 0 || which > 2) return -EINVAL;
    if (prio < -20) prio = -20;
    if (prio > 19) prio = 19;
    Process* p = current_process();
    if (prio < p->nice && !is_root()) return -EACCES;
    (void)who;
    p->nice = prio;
    return 0;
}

// ---- prctl / arch_prctl ----------------------------------------------------------------------
i64 sys_prctl(int option, u64 a2, u64, u64, u64) {
    Thread* t = current_thread();
    Process* p = t->process;
    switch (option) {
        case 15: {  // PR_SET_NAME
            char name[16];
            i64 n = strncpy_from_user(name, reinterpret_cast<const char*>(a2), sizeof(name));
            if (n == -ENAMETOOLONG) {
                if (!copy_from_user(name, reinterpret_cast<const char*>(a2), 15)) return -EFAULT;
                name[15] = 0;
            } else if (n < 0) {
                return n;
            }
            strlcpy(t->name, name, sizeof(t->name));
            if ((i32)t->tid == p->pid) strlcpy(p->comm, name, sizeof(p->comm));
            return 0;
        }
        case 16: {  // PR_GET_NAME
            char name[16];
            strlcpy(name, (i32)t->tid == p->pid ? p->comm : t->name, sizeof(name));
            return copy_to_user(reinterpret_cast<void*>(a2), name, 16) ? 0 : -EFAULT;
        }
        case 1:   // PR_SET_PDEATHSIG
        case 4:   // PR_SET_DUMPABLE
        case 8:   // PR_SET_KEEPCAPS
        case 29:  // PR_SET_TIMERSLACK
        case 36:  // PR_SET_CHILD_SUBREAPER
        case 38:  // PR_SET_NO_NEW_PRIVS
        case 0x53564d41:  // PR_SET_VMA
            return 0;
        case 2: {  // PR_GET_PDEATHSIG
            int v = 0;
            return copy_to_user(reinterpret_cast<void*>(a2), &v, 4) ? 0 : -EFAULT;
        }
        case 3: return 1;   // PR_GET_DUMPABLE
        case 7: return 0;   // PR_GET_KEEPCAPS
        case 23: return a2 <= 40 ? 1 : -EINVAL;  // PR_CAPBSET_READ
        case 37: {  // PR_GET_CHILD_SUBREAPER
            int v = 0;
            return copy_to_user(reinterpret_cast<void*>(a2), &v, 4) ? 0 : -EFAULT;
        }
        case 39: return 0;  // PR_GET_NO_NEW_PRIVS
        case 40:  // PR_GET_TID_ADDRESS
            return copy_to_user(reinterpret_cast<void*>(a2), &t->clear_child_tid, 8) ? 0 : -EFAULT;
        case 22: return -EINVAL;  // PR_SET_SECCOMP (not supported)
        case 21: return 0;        // PR_GET_SECCOMP
    }
    return -EINVAL;
}

i64 sys_arch_prctl(int code, u64 addr) {
    Thread* t = current_thread();
    switch (code) {
        case 0x1002: {  // ARCH_SET_FS
            if (addr >= 0x800000000000ull) return -EPERM;
            u16 z = 0;
            asm volatile("mov %0, %%fs" : : "r"(z));
            t->fsindex = 0;
            t->fs_base = addr;
            arch::wrmsr(arch::MSR_FS_BASE, addr);
            return 0;
        }
        case 0x1001: {  // ARCH_SET_GS
            if (addr >= 0x800000000000ull) return -EPERM;
            u16 z = 0;
            bool irq = arch::irq_save();
            asm volatile("swapgs; mov %0, %%gs; swapgs" : : "r"(z) : "memory");
            t->gsindex = 0;
            t->gs_base = addr;
            arch::wrmsr(arch::MSR_KERNEL_GS_BASE, addr);
            arch::irq_restore(irq);
            return 0;
        }
        case 0x1003: {  // ARCH_GET_FS
            u64 v = t->fsindex ? 0 : arch::rdmsr(arch::MSR_FS_BASE);
            return copy_to_user(reinterpret_cast<void*>(addr), &v, 8) ? 0 : -EFAULT;
        }
        case 0x1004: {  // ARCH_GET_GS
            u64 v = t->gsindex ? 0 : arch::rdmsr(arch::MSR_KERNEL_GS_BASE);
            return copy_to_user(reinterpret_cast<void*>(addr), &v, 8) ? 0 : -EFAULT;
        }
        case 0x1011: return 1;  // ARCH_GET_CPUID: cpuid enabled
        case 0x1012: return addr ? 0 : -EINVAL;  // ARCH_SET_CPUID (disabling unsupported)
        case 0x3001:  // ARCH_CET_STATUS
            return -EINVAL;
    }
    return -EINVAL;
}

i64 sys_set_tid_address(u64 tidptr) {
    Thread* t = current_thread();
    t->clear_child_tid = tidptr;
    return t->tid;
}

i64 sys_set_robust_list(u64 head, usize len) {
    if (len != 24) return -EINVAL;
    Thread* t = current_thread();
    t->robust_list = head;
    t->robust_len = len;
    return 0;
}

i64 sys_get_robust_list(i32 pid, u64* uhead, usize* ulen) {
    Thread* t = current_thread();
    if (pid && pid != (i32)t->tid) return -EPERM;
    if (!put_user(uhead, t->robust_list) || !put_user(ulen, (usize)t->robust_len)) return -EFAULT;
    return 0;
}

// ---- scheduling --------------------------------------------------------------------------------
i64 sys_sched_yield() {
    sched::yield();
    return 0;
}

i64 sys_sched_getaffinity(i32 pid, usize len, u8* umask) {
    (void)pid;
    usize need = 8;
    if (len < need) return -EINVAL;
    u64 m = (g_cpu_count >= 64) ? ~0ull : ((1ull << g_cpu_count) - 1);
    m &= current_thread()->affinity;
    if (!copy_to_user(umask, &m, 8)) return -EFAULT;
    return (i64)need;
}

i64 sys_sched_setaffinity(i32 pid, usize len, const u8* umask) {
    u64 m = 0;
    usize k = len < 8 ? len : 8;
    if (!copy_from_user(&m, umask, k)) return -EFAULT;
    u64 online = (g_cpu_count >= 64) ? ~0ull : ((1ull << g_cpu_count) - 1);
    m &= online;
    if (!m) return -EINVAL;
    Thread* t = current_thread();
    if (pid && pid != (i32)t->tid && pid != t->process->pid) return 0;  // other threads: accepted, ignored
    t->affinity = m;
    if (!(m & (1ull << this_cpu()->id))) sched::yield();
    return 0;
}

i64 sys_sched_getparam(i32, int* up) {
    int v = 0;
    return copy_to_user(up, &v, 4) ? 0 : -EFAULT;
}
i64 sys_sched_setparam(i32, const int*) { return 0; }
i64 sys_sched_getscheduler(i32) { return 0; }  // SCHED_OTHER
i64 sys_sched_setscheduler(i32, int policy, const int*) {
    if (policy == 0 || policy == 3 || policy == 5) return 0;  // OTHER, BATCH, IDLE
    return is_root() ? 0 : -EPERM;
}
i64 sys_sched_get_priority_max(int policy) { return (policy == 1 || policy == 2) ? 99 : 0; }
i64 sys_sched_get_priority_min(int policy) { return (policy == 1 || policy == 2) ? 1 : 0; }
i64 sys_sched_rr_get_interval(i32, i64* uts) {
    i64 ts[2] = {0, 10000000};
    return copy_to_user(uts, ts, sizeof(ts)) ? 0 : -EFAULT;
}

i64 sys_getcpu(u32* ucpu, u32* unode, void*) {
    u32 c = this_cpu()->id, n = 0;
    if (ucpu && !put_user(ucpu, c)) return -EFAULT;
    if (unode && !put_user(unode, n)) return -EFAULT;
    return 0;
}

// ---- capabilities --------------------------------------------------------------------------------
i64 sys_capget(u32* uhdr, u32* udata) {
    u32 hdr[2];
    if (!copy_from_user(hdr, uhdr, 8)) return -EFAULT;
    if (hdr[0] != 0x20080522 && hdr[0] != 0x20071026 && hdr[0] != 0x19980330) {
        hdr[0] = 0x20080522;
        copy_to_user(uhdr, hdr, 4);
        return udata ? -EINVAL : 0;
    }
    if (!udata) return 0;
    bool root = is_root();
    u32 lo = root ? 0xffffffffu : 0, hi = root ? 0x1ffu : 0;
    u32 d[6] = {lo, lo, 0, hi, hi, 0};  // effective, permitted, inheritable (x2)
    usize n = hdr[0] == 0x19980330 ? 12 : 24;
    return copy_to_user(udata, d, n) ? 0 : -EFAULT;
}
i64 sys_capset(const u32*, const u32*) { return is_root() ? 0 : -EPERM; }

// ---- futex / random ------------------------------------------------------------------------------
struct KTimespec {
    i64 sec, nsec;
};

i64 sys_futex(u64 uaddr, int op, u32 val, u64 utimeout, u64 uaddr2, u32 val3) {
    bool priv = op & 128;
    bool realtime = op & 256;
    int cmd = op & 127;
    switch (cmd) {
        case 0:    // FUTEX_WAIT
        case 9: {  // FUTEX_WAIT_BITSET
            u64 deadline = 0;
            if (utimeout) {
                KTimespec ts;
                if (!copy_from_user(&ts, reinterpret_cast<void*>(utimeout), sizeof(ts))) return -EFAULT;
                if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000) return -EINVAL;
                u64 ns = (u64)ts.sec * 1000000000ull + (u64)ts.nsec;
                u64 now = time::monotonic_ns();
                if (cmd == 0) {
                    deadline = now + ns;
                } else if (realtime) {
                    u64 rt = time::realtime_ns();
                    deadline = ns > rt ? now + (ns - rt) : now;
                } else {
                    deadline = ns;
                }
                if (!deadline) deadline = 1;
            }
            return futex::wait(uaddr, val, deadline, cmd == 0 ? ~0u : val3, priv);
        }
        case 1:  // FUTEX_WAKE
            return futex::wake(uaddr, (i32)val, ~0u, priv);
        case 10:  // FUTEX_WAKE_BITSET
            return futex::wake(uaddr, (i32)val, val3, priv);
        case 3:  // FUTEX_REQUEUE
            return futex::requeue(uaddr, (i32)val, (i32)utimeout, uaddr2, false, 0, priv);
        case 4:  // FUTEX_CMP_REQUEUE
            return futex::requeue(uaddr, (i32)val, (i32)utimeout, uaddr2, true, val3, priv);
        case 5:  // FUTEX_WAKE_OP
            return futex::wake_op(uaddr, (i32)val, (i32)utimeout, uaddr2, val3, priv);
    }
    return -ENOSYS;
}

i64 sys_getrandom(void* ubuf, usize len, u32 flags) {
    if (flags & ~7u) return -EINVAL;
    if (len > 33554431) len = 33554431;
    u8 tmp[256];
    usize done = 0;
    while (done < len) {
        usize k = len - done < sizeof(tmp) ? len - done : sizeof(tmp);
        random_fill(tmp, k);
        if (!copy_to_user(static_cast<u8*>(ubuf) + done, tmp, k)) return done ? (i64)done : -EFAULT;
        done += k;
        if (done < len && current_signal_pending()) return (i64)done;
    }
    return (i64)len;
}

}  // namespace

void register_proc() {
    strlcpy(g_uts.sysname, "Nordlys", sizeof(g_uts.sysname));
    strlcpy(g_uts.nodename, "nordlys", sizeof(g_uts.nodename));
    strlcpy(g_uts.release, NORDLYS_VERSION, sizeof(g_uts.release));
    strlcpy(g_uts.version, "#1 SMP " NORDLYS_BUILD_ID, sizeof(g_uts.version));
    strlcpy(g_uts.machine, "x86_64", sizeof(g_uts.machine));
    strlcpy(g_uts.domainname, "(none)", sizeof(g_uts.domainname));

    set(24, &Wrap<sys_sched_yield>::call);
    set(39, &Wrap<sys_getpid>::call);
    set(56, &Wrap<sys_clone>::call);
    set(57, &Wrap<sys_fork>::call);
    set(58, &Wrap<sys_vfork>::call);
    set(59, &Wrap<sys_execve>::call);
    set(60, &Wrap<sys_exit>::call);
    set(61, &Wrap<sys_wait4>::call);
    set(63, &Wrap<sys_uname>::call);
    set(97, &Wrap<sys_getrlimit>::call);
    set(98, &Wrap<sys_getrusage>::call);
    set(99, &Wrap<sys_sysinfo>::call);
    set(100, &Wrap<sys_times>::call);
    set(102, &Wrap<sys_getuid>::call);
    set(104, &Wrap<sys_getgid>::call);
    set(105, &Wrap<sys_setuid>::call);
    set(106, &Wrap<sys_setgid>::call);
    set(107, &Wrap<sys_geteuid>::call);
    set(108, &Wrap<sys_getegid>::call);
    set(109, &Wrap<sys_setpgid>::call);
    set(110, &Wrap<sys_getppid>::call);
    set(111, &Wrap<sys_getpgrp>::call);
    set(112, &Wrap<sys_setsid>::call);
    set(113, &Wrap<sys_setreuid>::call);
    set(114, &Wrap<sys_setregid>::call);
    set(115, &Wrap<sys_getgroups>::call);
    set(116, &Wrap<sys_setgroups>::call);
    set(117, &Wrap<sys_setresuid>::call);
    set(118, &Wrap<sys_getresuid>::call);
    set(119, &Wrap<sys_setresgid>::call);
    set(120, &Wrap<sys_getresgid>::call);
    set(121, &Wrap<sys_getpgid>::call);
    set(122, &Wrap<sys_setfsuid>::call);
    set(123, &Wrap<sys_setfsgid>::call);
    set(124, &Wrap<sys_getsid>::call);
    set(125, &Wrap<sys_capget>::call);
    set(126, &Wrap<sys_capset>::call);
    set(135, &Wrap<sys_personality>::call);
    set(140, &Wrap<sys_getpriority>::call);
    set(141, &Wrap<sys_setpriority>::call);
    set(142, &Wrap<sys_sched_setparam>::call);
    set(143, &Wrap<sys_sched_getparam>::call);
    set(144, &Wrap<sys_sched_setscheduler>::call);
    set(145, &Wrap<sys_sched_getscheduler>::call);
    set(146, &Wrap<sys_sched_get_priority_max>::call);
    set(147, &Wrap<sys_sched_get_priority_min>::call);
    set(148, &Wrap<sys_sched_rr_get_interval>::call);
    set(157, &Wrap<sys_prctl>::call);
    set(158, &Wrap<sys_arch_prctl>::call);
    set(160, &Wrap<sys_setrlimit>::call);
    set(170, &Wrap<sys_sethostname>::call);
    set(171, &Wrap<sys_setdomainname>::call);
    set(186, &Wrap<sys_gettid>::call);
    set(202, &Wrap<sys_futex>::call);
    set(203, &Wrap<sys_sched_setaffinity>::call);
    set(204, &Wrap<sys_sched_getaffinity>::call);
    set(218, &Wrap<sys_set_tid_address>::call);
    set(231, &Wrap<sys_exit_group>::call);
    set(247, &Wrap<sys_waitid>::call);
    set(273, &Wrap<sys_set_robust_list>::call);
    set(274, &Wrap<sys_get_robust_list>::call);
    set(302, &Wrap<sys_prlimit64>::call);
    set(309, &Wrap<sys_getcpu>::call);
    set(318, &Wrap<sys_getrandom>::call);
    set(322, &Wrap<sys_execveat>::call);
    set(435, &Wrap<sys_clone3>::call);
}

}  // namespace sys
