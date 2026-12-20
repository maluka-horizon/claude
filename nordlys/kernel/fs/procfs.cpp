// procfs: process and system information in the Linux /proc format.
#include <kernel/cpu.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/smp.h>
#include <kernel/sysrq.h>
#include <kernel/time.h>
#include <kernel/tty.h>
#include <kernel/uts.h>
#include <kernel/version.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <nstd/format.h>

extern "C" void* memcpy(void*, const void*, size_t);
extern "C" void* memset(void*, int, size_t);
extern "C" size_t strlen(const char*);

using namespace err;
using nstd::RefPtr;
using nstd::String;
using nstd::StringView;

u64 sched_loadavg_fixed(int which);  // sched.cpp (fixed point, 11 bits)
void random_fill(void* buf, usize n);       // devices.cpp

namespace {

void sappend(String& s, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void sappend(String& s, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = nstd::vsnformat(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((usize)n < sizeof(buf)) {
        s.append(StringView(buf, (usize)n));
        return;
    }
    // Long output: format into a heap buffer.
    char* big = static_cast<char*>(kmalloc((usize)n + 1));
    if (!big) return;
    va_start(ap, fmt);
    nstd::vsnformat(big, (usize)n + 1, fmt, ap);
    va_end(ap);
    s.append(StringView(big, (usize)n));
    kfree(big);
}

enum class K : u8 {
    Root, Self, ThreadSelf, File, Dir, Link,
    PidDir, TaskDir, TidDir, FdDir, FdLink, FdinfoDir, Fdinfo,
    PidFile, PidLink,
};

// Static file generators (root and /proc/sys).
enum class Gen : u8 {
    None, Meminfo, Cpuinfo, Uptime, Loadavg, Stat, Version, Filesystems, Cmdline, Devices, Swaps, Partitions,
    Interrupts, Hostname, Domainname, Ostype, Osrelease, KVersion, PidMax, BootId, Uuid, ThreadsMax, NgroupsMax,
    Overcommit, MaxMapCount, FileMax, NrOpen, PipeMaxSize, CapLastCap, Mmap_min_addr, Ptrace_scope, Somaxconn,
    Printk, Tainted, Entropy, Self_mounts, Sysrq
};

enum class PF : u8 {
    Stat, Status, Cmdline, Environ, Maps, Statm, Comm, Mounts, Mountinfo, Auxv, Limits, OomScoreAdj, OomScore,
    Cgroup, Io, Wchan, Exe, Cwd, Root, Schedstat, Sessionid, Loginuid
};

struct Entry {
    const char* name;
    K kind;
    u8 dtype;
    Gen gen;
    const Entry* children;  // for directories (terminated by name == nullptr)
    u32 mode;
};

const Entry kSysKernelRandom[] = {
    {"boot_id", K::File, DT_REG, Gen::BootId, nullptr, 0444},
    {"uuid", K::File, DT_REG, Gen::Uuid, nullptr, 0444},
    {"entropy_avail", K::File, DT_REG, Gen::Entropy, nullptr, 0444},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};
const Entry kSysKernel[] = {
    {"hostname", K::File, DT_REG, Gen::Hostname, nullptr, 0644},
    {"domainname", K::File, DT_REG, Gen::Domainname, nullptr, 0644},
    {"ostype", K::File, DT_REG, Gen::Ostype, nullptr, 0444},
    {"osrelease", K::File, DT_REG, Gen::Osrelease, nullptr, 0444},
    {"version", K::File, DT_REG, Gen::KVersion, nullptr, 0444},
    {"pid_max", K::File, DT_REG, Gen::PidMax, nullptr, 0644},
    {"threads-max", K::File, DT_REG, Gen::ThreadsMax, nullptr, 0644},
    {"ngroups_max", K::File, DT_REG, Gen::NgroupsMax, nullptr, 0444},
    {"cap_last_cap", K::File, DT_REG, Gen::CapLastCap, nullptr, 0444},
    {"printk", K::File, DT_REG, Gen::Printk, nullptr, 0644},
    {"tainted", K::File, DT_REG, Gen::Tainted, nullptr, 0444},
    {"random", K::Dir, DT_DIR, Gen::None, kSysKernelRandom, 0555},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};
const Entry kSysKernelYama[] = {
    {"ptrace_scope", K::File, DT_REG, Gen::Ptrace_scope, nullptr, 0644},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};
const Entry kSysVm[] = {
    {"overcommit_memory", K::File, DT_REG, Gen::Overcommit, nullptr, 0644},
    {"max_map_count", K::File, DT_REG, Gen::MaxMapCount, nullptr, 0644},
    {"mmap_min_addr", K::File, DT_REG, Gen::Mmap_min_addr, nullptr, 0644},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};
const Entry kSysFs[] = {
    {"file-max", K::File, DT_REG, Gen::FileMax, nullptr, 0644},
    {"nr_open", K::File, DT_REG, Gen::NrOpen, nullptr, 0644},
    {"pipe-max-size", K::File, DT_REG, Gen::PipeMaxSize, nullptr, 0644},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};
const Entry kSysNetCore[] = {
    {"somaxconn", K::File, DT_REG, Gen::Somaxconn, nullptr, 0644},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};
const Entry kSysNet[] = {
    {"core", K::Dir, DT_DIR, Gen::None, kSysNetCore, 0555},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};
const Entry kSys[] = {
    {"kernel", K::Dir, DT_DIR, Gen::None, kSysKernel, 0555},
    {"vm", K::Dir, DT_DIR, Gen::None, kSysVm, 0555},
    {"fs", K::Dir, DT_DIR, Gen::None, kSysFs, 0555},
    {"net", K::Dir, DT_DIR, Gen::None, kSysNet, 0555},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};
const Entry kRoot[] = {
    {"self", K::Self, DT_LNK, Gen::None, nullptr, 0777},
    {"thread-self", K::ThreadSelf, DT_LNK, Gen::None, nullptr, 0777},
    {"meminfo", K::File, DT_REG, Gen::Meminfo, nullptr, 0444},
    {"cpuinfo", K::File, DT_REG, Gen::Cpuinfo, nullptr, 0444},
    {"uptime", K::File, DT_REG, Gen::Uptime, nullptr, 0444},
    {"loadavg", K::File, DT_REG, Gen::Loadavg, nullptr, 0444},
    {"stat", K::File, DT_REG, Gen::Stat, nullptr, 0444},
    {"version", K::File, DT_REG, Gen::Version, nullptr, 0444},
    {"filesystems", K::File, DT_REG, Gen::Filesystems, nullptr, 0444},
    {"cmdline", K::File, DT_REG, Gen::Cmdline, nullptr, 0444},
    {"devices", K::File, DT_REG, Gen::Devices, nullptr, 0444},
    {"swaps", K::File, DT_REG, Gen::Swaps, nullptr, 0444},
    {"partitions", K::File, DT_REG, Gen::Partitions, nullptr, 0444},
    {"interrupts", K::File, DT_REG, Gen::Interrupts, nullptr, 0444},
    {"mounts", K::Link, DT_LNK, Gen::Self_mounts, nullptr, 0777},
    {"sysrq-trigger", K::File, DT_REG, Gen::Sysrq, nullptr, 0200},
    {"sys", K::Dir, DT_DIR, Gen::None, kSys, 0555},
    {nullptr, K::File, 0, Gen::None, nullptr, 0},
};

struct PidEntry {
    const char* name;
    PF pf;
    u8 dtype;
    bool link;
    bool task_too;  // also present in task/<tid>/
    u32 mode;
};
const PidEntry kPidFiles[] = {
    {"stat", PF::Stat, DT_REG, false, true, 0444},
    {"status", PF::Status, DT_REG, false, true, 0444},
    {"cmdline", PF::Cmdline, DT_REG, false, true, 0444},
    {"environ", PF::Environ, DT_REG, false, true, 0400},
    {"maps", PF::Maps, DT_REG, false, true, 0444},
    {"statm", PF::Statm, DT_REG, false, true, 0444},
    {"comm", PF::Comm, DT_REG, false, true, 0644},
    {"mounts", PF::Mounts, DT_REG, false, false, 0444},
    {"mountinfo", PF::Mountinfo, DT_REG, false, false, 0444},
    {"auxv", PF::Auxv, DT_REG, false, true, 0400},
    {"limits", PF::Limits, DT_REG, false, true, 0444},
    {"oom_score_adj", PF::OomScoreAdj, DT_REG, false, false, 0644},
    {"oom_score", PF::OomScore, DT_REG, false, false, 0444},
    {"cgroup", PF::Cgroup, DT_REG, false, false, 0444},
    {"io", PF::Io, DT_REG, false, true, 0400},
    {"wchan", PF::Wchan, DT_REG, false, true, 0444},
    {"schedstat", PF::Schedstat, DT_REG, false, true, 0444},
    {"sessionid", PF::Sessionid, DT_REG, false, false, 0444},
    {"loginuid", PF::Loginuid, DT_REG, false, false, 0644},
    {"exe", PF::Exe, DT_LNK, true, true, 0777},
    {"cwd", PF::Cwd, DT_LNK, true, true, 0777},
    {"root", PF::Root, DT_LNK, true, true, 0777},
};

SuperBlock* g_proc_sb = nullptr;
u8 g_boot_id[16];

// Looks up a live process and takes a reference.
Process* get_process(i32 pid) {
    MutexGuard g(proc::g_tree_lock);
    Process* p = proc::find(pid);
    if (!p || p->reaped || p->is_kernel) return nullptr;
    proc::get(p);
    return p;
}

Thread* find_thread_locked(Process* p, i32 tid) {
    for (Thread* t : p->threads)
        if ((i32)t->tid == tid) return t;
    return nullptr;
}

bool thread_exists(Process* p, i32 tid) {
    bool irq = p->lock.lock();
    bool ok = find_thread_locked(p, tid) != nullptr;
    p->lock.unlock(irq);
    return ok;
}

u64 make_ino(i32 pid, i32 tid, u32 sub, u32 fd) {
    return ((u64)(u32)pid << 32) ^ ((u64)(u32)tid << 20) ^ ((u64)sub << 12) ^ fd ^ 0x100000000000ull;
}

class ProcInode : public Inode {
public:
    ProcInode(SuperBlock* sb, u64 ino, u32 mode, K k) : Inode(sb, ino, mode), kind(k) {}
    K kind;
    const Entry* entry = nullptr;   // static file/dir
    const PidEntry* pentry = nullptr;
    i32 pid = 0, tid = 0;
    int fd = -1;

    i64 lookup(StringView name, Inode** out) override;
    i64 readdir(u64* pos, DirEmit emit, void* ctx) override;
    i64 readlink(char* buf, usize cap) override;
    i64 follow_link(Path* out) override;
    i64 open(u32 flags, File** out) override;
    void stat(KStat* st) override {
        Inode::stat(st);
        if (pid > 0) {
            Process* p = get_process(pid);
            if (p) {
                st->uid = p->cred.euid;
                st->gid = p->cred.egid;
                Timespec ts{(i64)(p->start_ns / 1000000000ull) + (i64)(time::realtime_ns() - time::monotonic_ns()) / 1000000000,
                            0};
                st->atime = st->mtime = st->ctime = ts;
                proc::put(p);
            }
        }
    }
};

ProcInode* make_inode(K k, u32 mode, u64 ino) { return new ProcInode(g_proc_sb, ino, mode, k); }

// ---- content generators ---------------------------------------------------------------
u64 jiffies(u64 ns) { return ns / 10000000ull; }  // USER_HZ = 100

char state_char(Process* p) {
    if (p->zombie) return 'Z';
    if (p->stopped) return 'T';
    char c = 'S';
    bool irq = p->lock.lock();
    for (Thread* t : p->threads) {
        if (t->state == ThreadState::Running || t->state == ThreadState::Runnable) {
            c = 'R';
            break;
        }
        if (t->state == ThreadState::Blocked && !t->interruptible) c = 'D';
    }
    p->lock.unlock(irq);
    return c;
}

u32 tty_nr(Process* p) {
    Tty* t = p->ctty;
    if (!t) return 0;
    if (t == tty::console()) return make_dev(4, 1);
    return make_dev(136, t->index);
}

void gen_pid_stat(String& s, Process* p, Thread* th) {
    u64 utime = p->utime_ns, stime = p->stime_ns;
    u32 nthreads;
    {
        bool irq = p->lock.lock();
        nthreads = p->thread_count;
        if (th) {
            utime = th->utime_ns;
            stime = th->stime_ns;
        } else {
            for (Thread* t : p->threads) {
                utime += t->utime_ns;
                stime += t->stime_ns;
            }
        }
        p->lock.unlock(irq);
    }
    u64 vsize = 0, rss = 0, start_code = 0, end_code = 0, start_stack = 0, brk_start = 0, arg_start = 0,
        arg_end = 0, env_start = 0, env_end = 0;
    if (p->mm) {
        vsize = p->mm->virtual_size();
        rss = p->mm->resident_pages();
        start_stack = p->mm->stack_top;
        brk_start = p->mm->brk_start;
        arg_start = p->mm->arg_start;
        arg_end = p->mm->arg_end;
        env_start = p->mm->env_start;
        env_end = p->mm->env_end;
    }
    i32 ppid = p->parent ? p->parent->pid : 0;
    Tty* t = p->ctty;
    i32 tpgid = t ? t->pgrp : -1;
    i32 id = th ? (i32)th->tid : p->pid;
    sappend(s,
            "%d (%s) %c %d %d %d %u %d %u %llu %llu %llu %llu %llu %llu %llu %llu %d %d %u 0 %llu %llu %llu "
            "%llu %llu %llu %llu %llu 0 0 0 0 0 0 0 0 %d %d 0 0 0 0 0 %llu %llu %llu %llu %llu %llu %llu %d\n",
            id, p->comm, state_char(p), ppid, p->pgid, p->sid, tty_nr(p), tpgid, 0x400000u,
            (unsigned long long)p->minflt, 0ull, (unsigned long long)p->majflt, 0ull, (unsigned long long)jiffies(utime),
            (unsigned long long)jiffies(stime), (unsigned long long)jiffies(p->cutime_ns),
            (unsigned long long)jiffies(p->cstime_ns), 20 + p->nice, p->nice, nthreads,
            (unsigned long long)jiffies(p->start_ns), (unsigned long long)vsize, (unsigned long long)rss,
            (unsigned long long)p->rlimits[5].cur, (unsigned long long)start_code, (unsigned long long)end_code,
            (unsigned long long)start_stack, 0ull, p->exit_signal, th ? th->cpu : 0,
            (unsigned long long)brk_start, (unsigned long long)brk_start, (unsigned long long)brk_start,
            (unsigned long long)arg_start, (unsigned long long)arg_end, (unsigned long long)env_start,
            (unsigned long long)env_end, p->zombie ? (p->exit_status & 0xffff) : 0);
}

const char* state_name(char c) {
    switch (c) {
        case 'R': return "R (running)";
        case 'S': return "S (sleeping)";
        case 'D': return "D (disk sleep)";
        case 'Z': return "Z (zombie)";
        case 'T': return "T (stopped)";
    }
    return "S (sleeping)";
}

void gen_pid_status(String& s, Process* p, Thread* th) {
    char st = state_char(p);
    u64 sigpnd = 0, sigblk = 0, sigign = 0, sigcgt = 0;
    u32 nthreads;
    {
        bool irq = p->lock.lock();
        nthreads = p->thread_count;
        Thread* t = th ? th : (p->threads.empty() ? nullptr : p->threads.front());
        if (t) {
            sigpnd = t->sigpending;
            sigblk = t->sigmask;
        }
        p->lock.unlock(irq);
    }
    if (p->sighand)
        for (int i = 0; i < sig::NSIG; i++) {
            u64 h = p->sighand->action[i].handler;
            if (h == sig::SIG_IGN) sigign |= 1ull << i;
            else if (h != sig::SIG_DFL) sigcgt |= 1ull << i;
        }
    u64 vm_kb = p->mm ? p->mm->virtual_size() / 1024 : 0;
    u64 rss_kb = p->mm ? p->mm->resident_pages() * 4 : 0;
    const Credentials& c = p->cred;
    sappend(s, "Name:\t%s\nUmask:\t%04o\nState:\t%s\nTgid:\t%d\nNgid:\t0\nPid:\t%d\nPPid:\t%d\nTracerPid:\t0\n", p->comm,
            p->umask_, state_name(st), p->pid, th ? (i32)th->tid : p->pid, p->parent ? p->parent->pid : 0);
    sappend(s, "Uid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\nFDSize:\t%u\nGroups:\t", c.uid, c.euid, c.suid, c.fsuid,
            c.gid, c.egid, c.sgid, c.fsgid, p->files ? (u32)p->files->fds.size() : 0);
    for (u32 i = 0; i < c.ngroups; i++) sappend(s, "%u ", c.groups[i]);
    sappend(s, "\nNStgid:\t%d\nNSpid:\t%d\nNSpgid:\t%d\nNSsid:\t%d\n", p->pid, th ? (i32)th->tid : p->pid, p->pgid,
            p->sid);
    sappend(s,
            "VmPeak:\t%8llu kB\nVmSize:\t%8llu kB\nVmLck:\t       0 kB\nVmPin:\t       0 kB\nVmHWM:\t%8llu kB\n"
            "VmRSS:\t%8llu kB\nVmData:\t%8llu kB\nVmStk:\t     132 kB\nVmExe:\t       0 kB\nVmLib:\t       0 kB\n"
            "VmSwap:\t       0 kB\n",
            (unsigned long long)vm_kb, (unsigned long long)vm_kb, (unsigned long long)rss_kb,
            (unsigned long long)rss_kb, (unsigned long long)vm_kb);
    sappend(s,
            "Threads:\t%u\nSigQ:\t0/%llu\nSigPnd:\t%016llx\nShdPnd:\t%016llx\nSigBlk:\t%016llx\nSigIgn:\t%016llx\n"
            "SigCgt:\t%016llx\nCapInh:\t0000000000000000\nCapPrm:\t%016llx\nCapEff:\t%016llx\n"
            "CapBnd:\t000001ffffffffff\nCapAmb:\t0000000000000000\nNoNewPrivs:\t0\nSeccomp:\t0\n"
            "Cpus_allowed:\t%x\nCpus_allowed_list:\t0-%u\nvoluntary_ctxt_switches:\t%llu\n"
            "nonvoluntary_ctxt_switches:\t%llu\n",
            nthreads, (unsigned long long)p->rlimits[11].cur, (unsigned long long)sigpnd,
            (unsigned long long)p->shared_sigpending, (unsigned long long)sigblk, (unsigned long long)sigign,
            (unsigned long long)sigcgt, c.euid == 0 ? 0x1ffffffffffull : 0ull, c.euid == 0 ? 0x1ffffffffffull : 0ull,
            (1u << g_cpu_count) - 1, g_cpu_count - 1, (unsigned long long)(th ? th->nvcsw : 0),
            (unsigned long long)(th ? th->nivcsw : 0));
}

void gen_maps(String& s, Process* p) {
    if (!p->mm) return;
    AddressSpace* mm = p->mm.get();
    MutexGuard g(mm->lock);
    for (const Vma& v : mm->vmas) {
        char perms[5] = {(v.flags & VMA_READ) ? 'r' : '-', (v.flags & VMA_WRITE) ? 'w' : '-',
                         (v.flags & VMA_EXEC) ? 'x' : '-', (v.flags & VMA_SHARED) ? 's' : 'p', 0};
        u64 dev = 0, ino = 0;
        String name;
        if (v.file) {
            if (v.file->inode) {
                dev = v.file->inode->sb ? v.file->inode->sb->dev : 0;
                ino = v.file->inode->ino;
            }
            if (v.file->path.valid()) {
                Path root = vfs::root_path();
                if (p->fs) root = p->fs->root;
                vfs::path_of(v.file->path, root, &name);
                if (v.file->path.dentry->deleted) name.append(" (deleted)");
            } else if (!v.file->anon_name.empty()) {
                name = v.file->anon_name;
            } else {
                name = "/dev/zero (deleted)";
            }
        } else if (v.kind == VmaKind::Heap) name = "[heap]";
        else if (v.kind == VmaKind::Stack) name = "[stack]";
        else if (v.kind == VmaKind::Vdso) name = "[vdso]";
        sappend(s, "%012llx-%012llx %s %08llx %02x:%02x %llu", (unsigned long long)v.start,
                (unsigned long long)v.end, perms, (unsigned long long)v.offset, (u32)dev_major((u32)dev),
                (u32)dev_minor((u32)dev), (unsigned long long)ino);
        if (!name.empty()) {
            usize len = s.size();
            (void)len;
            s.append("                          ");
            s.append(name.view());
        }
        s.append('\n');
    }
}

void gen_mounts(String& s, bool mountinfo) {
    MutexGuard g(vfs::g_mount_lock);
    Path root = vfs::root_path();
    u32 id = 20;
    for (Mount* m : vfs::g_mounts) {
        String where;
        if (!m->mountpoint) where = "/";
        else {
            Path mp{m->parent, m->mountpoint};
            vfs::path_of(mp, root, &where);
        }
        const char* type = m->sb ? m->sb->fstype : "none";
        const char* opts = (m->flags & 1) ? "ro" : "rw";
        if (mountinfo)
            sappend(s, "%u %u 0:%llu / %s %s,relatime - %s %s %s\n", id, m->parent ? 20u : 1u,
                    (unsigned long long)(m->sb ? m->sb->dev : 0), where.c_str(), opts, type, m->source.c_str(), opts);
        else
            sappend(s, "%s %s %s %s,relatime 0 0\n", m->source.empty() ? type : m->source.c_str(), where.c_str(),
                    type, opts);
        id++;
    }
}

void gen_static(String& s, Gen g) {
    switch (g) {
        case Gen::Meminfo: {
            u64 total = pmm::total_pages() * 4, free = pmm::free_page_count() * 4;
            u64 heap_kb = 0;
            sappend(s,
                    "MemTotal:       %8llu kB\nMemFree:        %8llu kB\nMemAvailable:   %8llu kB\n"
                    "Buffers:               0 kB\nCached:                0 kB\nSwapCached:            0 kB\n"
                    "Active:                0 kB\nInactive:              0 kB\nSwapTotal:             0 kB\n"
                    "SwapFree:              0 kB\nDirty:                 0 kB\nShmem:                 0 kB\n"
                    "Slab:           %8llu kB\nCommitLimit:    %8llu kB\nCommitted_AS:          0 kB\n"
                    "VmallocTotal:   34359738367 kB\nHugePages_Total:       0\nHugePages_Free:        0\n"
                    "Hugepagesize:       2048 kB\n",
                    (unsigned long long)total, (unsigned long long)free, (unsigned long long)free,
                    (unsigned long long)heap_kb, (unsigned long long)total);
            break;
        }
        case Gen::Cpuinfo: {
            const CpuFeatures& f = g_cpu_features;
            for (u32 i = 0; i < g_cpu_count; i++) {
                sappend(s,
                        "processor\t: %u\nvendor_id\t: %s\ncpu family\t: %u\nmodel\t\t: %u\nmodel name\t: %s\n"
                        "stepping\t: %u\ncpu MHz\t\t: %llu.000\ncache size\t: 512 KB\nphysical id\t: 0\n"
                        "siblings\t: %u\ncore id\t\t: %u\ncpu cores\t: %u\napicid\t\t: %u\nfpu\t\t: yes\n"
                        "fpu_exception\t: yes\ncpuid level\t: 13\nwp\t\t: yes\nflags\t\t: fpu vme de pse tsc msr pae "
                        "mce cx8 apic sep mtrr pge mca cmov pat pse36 clflush mmx fxsr sse sse2 syscall nx lm "
                        "pni ssse3 cx16 sse4_1 sse4_2 popcnt%s%s%s%s%s\nbogomips\t: %llu.00\n"
                        "clflush size\t: 64\ncache_alignment\t: 64\naddress sizes\t: 40 bits physical, 48 bits "
                        "virtual\npower management:\n\n",
                        i, f.vendor, f.family, f.model, f.brand, f.stepping, (unsigned long long)(time::tsc_hz() / 1000000),
                        g_cpu_count, i, g_cpu_count, g_cpus[i].lapic_id, f.xsave ? " xsave" : "",
                        f.avx ? " avx" : "", f.fsgsbase ? " fsgsbase" : "", f.rdrand ? " rdrand" : "",
                        f.avx512 ? " avx512f" : "", (unsigned long long)(time::tsc_hz() / 500000));
            }
            break;
        }
        case Gen::Uptime: {
            u64 up = time::monotonic_ns();
            u64 idle = 0;
            for (u32 i = 0; i < g_cpu_count; i++) idle += g_cpus[i].idle_ns;
            sappend(s, "%llu.%02llu %llu.%02llu\n", (unsigned long long)(up / 1000000000ull),
                    (unsigned long long)(up / 10000000ull % 100), (unsigned long long)(idle / 1000000000ull),
                    (unsigned long long)(idle / 10000000ull % 100));
            break;
        }
        case Gen::Loadavg: {
            u64 a = sched_loadavg_fixed(0), b = sched_loadavg_fixed(1), c = sched_loadavg_fixed(2);
            auto ip = [](u64 v) { return (unsigned long long)(v >> 11); };
            auto fp = [](u64 v) { return (unsigned long long)(((v & 2047) * 100) >> 11); };
            sappend(s, "%llu.%02llu %llu.%02llu %llu.%02llu %u/%u %d\n", ip(a), fp(a), ip(b), fp(b), ip(c), fp(c),
                    sched::runnable_count(), proc::count(), 0);
            break;
        }
        case Gen::Stat: {
            u64 tb = 0, ti = 0;
            for (u32 i = 0; i < g_cpu_count; i++) {
                tb += g_cpus[i].busy_ns;
                ti += g_cpus[i].idle_ns;
            }
            sappend(s, "cpu  %llu 0 0 %llu 0 0 0 0 0 0\n", (unsigned long long)jiffies(tb),
                    (unsigned long long)jiffies(ti));
            for (u32 i = 0; i < g_cpu_count; i++)
                sappend(s, "cpu%u %llu 0 0 %llu 0 0 0 0 0 0\n", i, (unsigned long long)jiffies(g_cpus[i].busy_ns),
                        (unsigned long long)jiffies(g_cpus[i].idle_ns));
            u64 boot = (time::realtime_ns() - time::monotonic_ns()) / 1000000000ull;
            sappend(s, "intr 0\nctxt %llu\nbtime %llu\nprocesses %u\nprocs_running %u\nprocs_blocked 0\n",
                    (unsigned long long)sched::context_switches(), (unsigned long long)boot, proc::count(),
                    sched::runnable_count());
            break;
        }
        case Gen::Version:
            sappend(s, "%s version %s (nordlys@build) (clang) %s\n", g_uts.sysname, g_uts.release, g_uts.version);
            break;
        case Gen::Filesystems:
            s.append("nodev\ttmpfs\nnodev\tramfs\nnodev\tproc\nnodev\tsysfs\nnodev\tdevpts\nnodev\tdevtmpfs\n");
            break;
        case Gen::Cmdline: sappend(s, "%s\n", g_boot.cmdline); break;
        case Gen::Devices:
            s.append("Character devices:\n  1 mem\n  4 tty\n  4 ttyS\n  5 /dev/tty\n  5 /dev/console\n  5 /dev/ptmx\n"
                     " 13 input\n 29 fb\n136 pts\n\nBlock devices:\n");
            break;
        case Gen::Swaps: s.append("Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n"); break;
        case Gen::Partitions: s.append("major minor  #blocks  name\n\n"); break;
        case Gen::Interrupts: {
            s.append("     ");
            for (u32 i = 0; i < g_cpu_count; i++) sappend(s, "      CPU%u", i);
            s.append("\nLOC: ");
            for (u32 i = 0; i < g_cpu_count; i++) sappend(s, " %9llu", (unsigned long long)g_cpus[i].irq_count);
            s.append("  Local interrupts\n");
            break;
        }
        case Gen::Hostname: sappend(s, "%s\n", g_uts.nodename); break;
        case Gen::Domainname: sappend(s, "%s\n", g_uts.domainname); break;
        case Gen::Ostype: sappend(s, "%s\n", g_uts.sysname); break;
        case Gen::Osrelease: sappend(s, "%s\n", g_uts.release); break;
        case Gen::KVersion: sappend(s, "%s\n", g_uts.version); break;
        case Gen::PidMax: s.append("131072\n"); break;
        case Gen::ThreadsMax: s.append("65536\n"); break;
        case Gen::NgroupsMax: s.append("16\n"); break;
        case Gen::CapLastCap: s.append("40\n"); break;
        case Gen::Printk: s.append("4\t4\t1\t7\n"); break;
        case Gen::Tainted: s.append("0\n"); break;
        case Gen::Entropy: s.append("256\n"); break;
        case Gen::BootId:
        case Gen::Uuid: {
            u8 b[16];
            if (g == Gen::BootId) memcpy(b, g_boot_id, 16);
            else {
                random_fill(b, 16);
                b[6] = (b[6] & 0x0f) | 0x40;
                b[8] = (b[8] & 0x3f) | 0x80;
            }
            sappend(s, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x\n", b[0], b[1], b[2], b[3],
                    b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
            break;
        }
        case Gen::Overcommit: s.append("0\n"); break;
        case Gen::MaxMapCount: s.append("65530\n"); break;
        case Gen::Mmap_min_addr: s.append("65536\n"); break;
        case Gen::Ptrace_scope: s.append("1\n"); break;
        case Gen::FileMax: s.append("1048576\n"); break;
        case Gen::NrOpen: s.append("1048576\n"); break;
        case Gen::PipeMaxSize: s.append("1048576\n"); break;
        case Gen::Somaxconn: s.append("4096\n"); break;
        case Gen::None:
        case Gen::Sysrq:
        case Gen::Self_mounts: break;
    }
}

void gen_limits(String& s, Process* p) {
    static const char* const names[16] = {"Max cpu time", "Max file size", "Max data size", "Max stack size",
                                          "Max core file size", "Max resident set", "Max processes",
                                          "Max open files", "Max locked memory", "Max address space",
                                          "Max file locks", "Max pending signals", "Max msgqueue size",
                                          "Max nice priority", "Max realtime priority", "Max realtime timeout"};
    static const char* const units[16] = {"seconds", "bytes", "bytes", "bytes", "bytes", "bytes", "processes",
                                          "files",   "bytes", "bytes", "locks", "signals", "bytes", "",
                                          "",        "us"};
    sappend(s, "%-25s %-20s %-20s %-10s\n", "Limit", "Soft Limit", "Hard Limit", "Units");
    for (int i = 0; i < 16; i++) {
        char a[24], b[24];
        if (p->rlimits[i].cur == ~0ull) nstd::snformat(a, sizeof(a), "unlimited");
        else nstd::snformat(a, sizeof(a), "%llu", (unsigned long long)p->rlimits[i].cur);
        if (p->rlimits[i].max == ~0ull) nstd::snformat(b, sizeof(b), "unlimited");
        else nstd::snformat(b, sizeof(b), "%llu", (unsigned long long)p->rlimits[i].max);
        sappend(s, "%-25s %-20s %-20s %-10s\n", names[i], a, b, units[i]);
    }
}

bool may_inspect(Process* p) {
    Thread* t = current_thread();
    if (t->kernel_thread) return true;
    const Credentials& c = t->process->cred;
    return c.euid == 0 || c.euid == p->cred.uid;
}

i64 gen_pid_file(String& s, Process* p, Thread* th, PF pf) {
    switch (pf) {
        case PF::Stat: gen_pid_stat(s, p, th); break;
        case PF::Status: gen_pid_status(s, p, th); break;
        case PF::Cmdline: s.append(p->cmdline.view()); break;
        case PF::Environ:
            if (!may_inspect(p)) return -EACCES;
            s.append(p->environ.view());
            break;
        case PF::Maps: gen_maps(s, p); break;
        case PF::Statm: {
            u64 vm = p->mm ? p->mm->virtual_size() / 4096 : 0, rss = p->mm ? p->mm->resident_pages() : 0;
            sappend(s, "%llu %llu 0 0 0 %llu 0\n", (unsigned long long)vm, (unsigned long long)rss,
                    (unsigned long long)vm);
            break;
        }
        case PF::Comm:
            if (th) sappend(s, "%s\n", th->name[0] ? th->name : p->comm);
            else sappend(s, "%s\n", p->comm);
            break;
        case PF::Mounts: gen_mounts(s, false); break;
        case PF::Mountinfo: gen_mounts(s, true); break;
        case PF::Auxv: break;  // filled by exec (not retained yet)
        case PF::Limits: gen_limits(s, p); break;
        case PF::OomScoreAdj: s.append("0\n"); break;
        case PF::OomScore: s.append("0\n"); break;
        case PF::Cgroup: s.append("0::/\n"); break;
        case PF::Io:
            s.append("rchar: 0\nwchar: 0\nsyscr: 0\nsyscw: 0\nread_bytes: 0\nwrite_bytes: 0\ncancelled_write_bytes: 0\n");
            break;
        case PF::Wchan: s.append("0"); break;
        case PF::Schedstat: {
            u64 run = th ? th->utime_ns + th->stime_ns : p->utime_ns + p->stime_ns;
            sappend(s, "%llu 0 %llu\n", (unsigned long long)run, (unsigned long long)(th ? th->nvcsw + th->nivcsw : 0));
            break;
        }
        case PF::Sessionid: s.append("4294967295"); break;
        case PF::Loginuid: s.append("4294967295"); break;
        default: return -EINVAL;
    }
    return 0;
}

// ---- open file -------------------------------------------------------------------------
class ProcFile : public File {
public:
    String content;
    ProcInode* pino = nullptr;
    bool writable_kind = false;

    i64 read(UBuf buf, usize n, u64* pos) override {
        if (*pos >= content.size()) return 0;
        usize k = content.size() - *pos;
        if (k > n) k = n;
        if (!buf.write(0, content.c_str() + *pos, k)) return -EFAULT;
        *pos += k;
        return (i64)k;
    }
    i64 write(UBuf buf, usize n, u64*) override;
    u32 poll(PollTable*) override { return POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM; }
    bool can_mmap() const override { return false; }
};

i64 ProcFile::write(UBuf buf, usize n, u64*) {
    if (!pino) return -EINVAL;
    char tmp[256];
    usize k = n < sizeof(tmp) - 1 ? n : sizeof(tmp) - 1;
    if (!buf.read(0, tmp, k)) return -EFAULT;
    tmp[k] = 0;
    while (k && (tmp[k - 1] == '\n' || tmp[k - 1] == '\0')) tmp[--k] = 0;
    Thread* cur = current_thread();
    bool root = cur->kernel_thread || cur->process->cred.euid == 0;
    if (pino->kind == K::File && pino->entry) {
        Gen g = pino->entry->gen;
        if (g == Gen::Hostname || g == Gen::Domainname) {
            if (!root) return -EPERM;
            char* dst = g == Gen::Hostname ? g_uts.nodename : g_uts.domainname;
            usize m = k < 64 ? k : 64;
            memcpy(dst, tmp, m);
            dst[m] = 0;
            return (i64)n;
        }
        if (!root) return -EPERM;
        if (g == Gen::Sysrq) {
            for (usize i = 0; i < k; i++) sysrq::handle(tmp[i]);
            return (i64)n;
        }
        return (i64)n;  // accepted, ignored (tunables without effect)
    }
    if (pino->kind == K::PidFile && pino->pentry) {
        PF pf = pino->pentry->pf;
        Process* p = get_process(pino->pid);
        if (!p) return -ESRCH;
        i64 r = (i64)n;
        if (pf == PF::Comm) {
            if (p != cur->process && !root) r = -EACCES;
            else {
                usize m = k < 15 ? k : 15;
                if (pino->tid && pino->tid != p->pid) {
                    bool irq = p->lock.lock();
                    Thread* t = find_thread_locked(p, pino->tid);
                    if (t) {
                        memcpy(t->name, tmp, m);
                        t->name[m] = 0;
                    }
                    p->lock.unlock(irq);
                } else {
                    memcpy(p->comm, tmp, m);
                    p->comm[m] = 0;
                }
            }
        }
        proc::put(p);
        return r;
    }
    return -EINVAL;
}

// ---- inode operations ---------------------------------------------------------------------
const Entry* find_entry(const Entry* list, StringView name) {
    for (const Entry* e = list; e && e->name; e++)
        if (name == StringView(e->name)) return e;
    return nullptr;
}

bool parse_int(StringView s, i32* out) {
    if (s.empty() || s.size() > 10) return false;
    u64 v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (u64)(c - '0');
    }
    if (v > 0x7fffffff || (s.size() > 1 && s[0] == '0')) return false;
    *out = (i32)v;
    return true;
}

ProcInode* static_inode(const Entry* e, u64 ino) {
    u32 mode = (e->kind == K::Dir ? S_IFDIR : e->kind == K::File ? S_IFREG : S_IFLNK) | e->mode;
    ProcInode* n = make_inode(e->kind, mode, ino);
    n->entry = e;
    if (e->kind == K::Dir) n->nlink = 2;
    return n;
}

ProcInode* pid_dir_inode(i32 pid, i32 tid, K kind) {
    ProcInode* n = make_inode(kind, S_IFDIR | 0555, make_ino(pid, tid, (u32)kind, 0));
    n->pid = pid;
    n->tid = tid;
    n->nlink = 2;
    return n;
}

i64 ProcInode::lookup(StringView name, Inode** out) {
    switch (kind) {
        case K::Root: {
            const Entry* e = find_entry(kRoot, name);
            if (e) {
                *out = static_inode(e, 0x1000 + (u64)(e - kRoot));
                return 0;
            }
            i32 pid;
            if (!parse_int(name, &pid)) return -ENOENT;
            Process* p = get_process(pid);
            if (!p) return -ENOENT;
            proc::put(p);
            *out = pid_dir_inode(pid, 0, K::PidDir);
            return 0;
        }
        case K::Dir: {
            const Entry* e = find_entry(entry->children, name);
            if (!e) return -ENOENT;
            *out = static_inode(e, (u64)(usize)e);
            return 0;
        }
        case K::PidDir:
        case K::TidDir: {
            Process* p = get_process(pid);
            if (!p) return -ENOENT;
            proc::put(p);
            if (kind == K::TidDir && !thread_exists(p, tid)) return -ENOENT;
            if (name == StringView("fd") || name == StringView("fdinfo")) {
                K k = name == StringView("fd") ? K::FdDir : K::FdinfoDir;
                ProcInode* n = pid_dir_inode(pid, tid, k);
                n->mode = S_IFDIR | 0500;
                *out = n;
                return 0;
            }
            if (kind == K::PidDir && name == StringView("task")) {
                *out = pid_dir_inode(pid, 0, K::TaskDir);
                return 0;
            }
            for (const PidEntry& e : kPidFiles) {
                if (name != StringView(e.name)) continue;
                if (kind == K::TidDir && !e.task_too) return -ENOENT;
                ProcInode* n = make_inode(e.link ? K::PidLink : K::PidFile, (e.link ? S_IFLNK : S_IFREG) | e.mode,
                                          make_ino(pid, tid, 0x40 + (u32)e.pf, 0));
                n->pid = pid;
                n->tid = tid;
                n->pentry = &e;
                *out = n;
                return 0;
            }
            return -ENOENT;
        }
        case K::TaskDir: {
            i32 tid;
            if (!parse_int(name, &tid)) return -ENOENT;
            Process* p = get_process(pid);
            if (!p) return -ENOENT;
            bool ok = thread_exists(p, tid);
            proc::put(p);
            if (!ok) return -ENOENT;
            *out = pid_dir_inode(pid, tid, K::TidDir);
            return 0;
        }
        case K::FdDir:
        case K::FdinfoDir: {
            i32 fd;
            if (!parse_int(name, &fd)) return -ENOENT;
            Process* p = get_process(pid);
            if (!p) return -ENOENT;
            bool ok = false;
            if (p->files) ok = (bool)p->files->get(fd);
            proc::put(p);
            if (!ok) return -ENOENT;
            bool link = kind == K::FdDir;
            ProcInode* n = make_inode(link ? K::FdLink : K::Fdinfo, link ? (S_IFLNK | 0700) : (S_IFREG | 0400),
                                      make_ino(pid, tid, link ? 0x30 : 0x31, (u32)fd));
            n->pid = pid;
            n->tid = tid;
            n->fd = fd;
            *out = n;
            return 0;
        }
        default: return -ENOTDIR;
    }
}

struct DirCursor {
    u64* pos;
    DirEmit emit;
    void* ctx;
    i64 count = 0;
    u64 index = 0;
    // Emits entry number `index` if not yet consumed. Returns false to stop.
    bool add(StringView name, u64 ino, u8 type) {
        u64 i = index++;
        if (i < *pos) return true;
        if (!emit(ctx, name, ino, type)) return false;
        *pos = i + 1;
        count++;
        return true;
    }
};

i64 ProcInode::readdir(u64* pos, DirEmit emit, void* ctx) {
    DirCursor c{pos, emit, ctx};
    if (!c.add(".", ino, DT_DIR) || !c.add("..", ino, DT_DIR)) return c.count;
    switch (kind) {
        case K::Root: {
            for (const Entry* e = kRoot; e->name; e++)
                if (!c.add(e->name, 0x1000 + (u64)(e - kRoot), e->dtype)) return c.count;
            // Process directories, cookie = 1000 + pid keeps positions stable.
            u64 base = 1000;
            if (c.index < base) c.index = base;
            nstd::Vector<i32> pids;
            {
                MutexGuard g(proc::g_tree_lock);
                for (Process* p : proc::g_all)
                    if (!p->is_kernel && !p->reaped && (u64)p->pid + base >= *pos) pids.push_back(p->pid);
            }
            // g_all is in creation order; sort by pid for stable cookies.
            for (usize i = 1; i < pids.size(); i++)
                for (usize j = i; j > 0 && pids[j - 1] > pids[j]; j--) {
                    i32 t = pids[j];
                    pids[j] = pids[j - 1];
                    pids[j - 1] = t;
                }
            for (i32 pid : pids) {
                u64 cookie = base + (u64)pid;
                if (cookie < *pos) continue;
                char nb[12];
                usize n = (usize)nstd::snformat(nb, sizeof(nb), "%d", pid);
                if (!emit(ctx, StringView(nb, n), make_ino(pid, 0, (u32)K::PidDir, 0), DT_DIR)) return c.count;
                *pos = cookie + 1;
                c.count++;
            }
            return c.count;
        }
        case K::Dir:
            for (const Entry* e = entry->children; e->name; e++)
                if (!c.add(e->name, (u64)(usize)e, e->dtype)) return c.count;
            return c.count;
        case K::PidDir:
        case K::TidDir:
            if (!c.add("fd", make_ino(pid, tid, (u32)K::FdDir, 0), DT_DIR)) return c.count;
            if (!c.add("fdinfo", make_ino(pid, tid, (u32)K::FdinfoDir, 0), DT_DIR)) return c.count;
            if (kind == K::PidDir && !c.add("task", make_ino(pid, 0, (u32)K::TaskDir, 0), DT_DIR)) return c.count;
            for (const PidEntry& e : kPidFiles) {
                if (kind == K::TidDir && !e.task_too) continue;
                if (!c.add(e.name, make_ino(pid, tid, 0x40 + (u32)e.pf, 0), e.dtype)) return c.count;
            }
            return c.count;
        case K::TaskDir: {
            Process* p = get_process(pid);
            if (!p) return c.count;
            nstd::Vector<i32> tids;
            {
                bool irq = p->lock.lock();
                for (Thread* t : p->threads) tids.push_back((i32)t->tid);
                p->lock.unlock(irq);
            }
            proc::put(p);
            for (i32 tid : tids) {
                char nb[12];
                usize n = (usize)nstd::snformat(nb, sizeof(nb), "%d", tid);
                if (!c.add(StringView(nb, n), make_ino(pid, tid, (u32)K::TidDir, 0), DT_DIR)) return c.count;
            }
            return c.count;
        }
        case K::FdDir:
        case K::FdinfoDir: {
            Process* p = get_process(pid);
            if (!p) return c.count;
            nstd::Vector<i32> fds;
            if (p->files) {
                MutexGuard g(p->files->lock);
                for (usize i = 0; i < p->files->fds.size(); i++)
                    if (p->files->fds[i].file) fds.push_back((i32)i);
            }
            proc::put(p);
            bool link = kind == K::FdDir;
            for (i32 fd : fds) {
                char nb[12];
                usize n = (usize)nstd::snformat(nb, sizeof(nb), "%d", fd);
                if (!c.add(StringView(nb, n), make_ino(pid, tid, link ? 0x30 : 0x31, (u32)fd), link ? DT_LNK : DT_REG))
                    return c.count;
            }
            return c.count;
        }
        default: return -ENOTDIR;
    }
}

// Describes an open file like Linux does for /proc/<pid>/fd/<n>.
void describe_file(File* f, Process* p, String* out) {
    if (f->path.valid()) {
        Path root = p->fs ? p->fs->root : vfs::root_path();
        vfs::path_of(f->path, root, out);
        if (f->path.dentry->deleted) out->append(" (deleted)");
    } else if (!f->anon_name.empty()) {
        *out = f->anon_name;
    } else {
        *out = "anon_inode:[unknown]";
    }
}

i64 ProcInode::readlink(char* buf, usize cap) {
    String target;
    Thread* cur = current_thread();
    switch (kind) {
        case K::Self: {
            if (cur->kernel_thread) return -ENOENT;
            sappend(target, "%d", cur->process->pid);
            break;
        }
        case K::ThreadSelf: {
            if (cur->kernel_thread) return -ENOENT;
            sappend(target, "%d/task/%u", cur->process->pid, cur->tid);
            break;
        }
        case K::Link:
            if (entry && entry->gen == Gen::Self_mounts) target = "self/mounts";
            break;
        case K::FdLink:
        case K::PidLink: {
            Process* p = get_process(pid);
            if (!p) return -ENOENT;
            if (!may_inspect(p)) {
                proc::put(p);
                return -EACCES;
            }
            if (kind == K::FdLink) {
                RefPtr<File> f = p->files ? p->files->get(fd) : RefPtr<File>();
                if (!f) {
                    proc::put(p);
                    return -ENOENT;
                }
                describe_file(f.get(), p, &target);
            } else if (pentry->pf == PF::Exe) {
                target = p->exe_path;
            } else if (p->fs) {
                Path root, cwd;
                {
                    bool irq = p->fs->lock.lock();
                    root = p->fs->root;
                    cwd = p->fs->cwd;
                    p->fs->lock.unlock(irq);
                }
                Path myroot = vfs::root_path();
                if (pentry->pf == PF::Cwd) vfs::path_of(cwd, myroot, &target);
                else vfs::path_of(root, myroot, &target);
            }
            proc::put(p);
            if (target.empty()) return -ENOENT;
            break;
        }
        default: return -EINVAL;
    }
    usize n = target.size() < cap ? target.size() : cap;
    memcpy(buf, target.c_str(), n);
    return (i64)n;
}

i64 ProcInode::follow_link(Path* out) {
    if (kind != K::FdLink && kind != K::PidLink) return -EINVAL;
    if (kind == K::PidLink && pentry->pf == PF::Exe) return -EINVAL;  // resolved by name
    Process* p = get_process(pid);
    if (!p) return -ENOENT;
    i64 r = 0;
    if (!may_inspect(p)) r = -EACCES;
    else if (kind == K::FdLink) {
        RefPtr<File> f = p->files ? p->files->get(fd) : RefPtr<File>();
        if (!f) r = -ENOENT;
        else if (f->path.valid()) *out = f->path;
        else r = -ENXIO;  // anonymous files (pipes, sockets): not reopenable yet
    } else if (p->fs) {
        bool irq = p->fs->lock.lock();
        *out = pentry->pf == PF::Cwd ? p->fs->cwd : p->fs->root;
        p->fs->lock.unlock(irq);
    } else {
        r = -ENOENT;
    }
    proc::put(p);
    return r;
}

i64 ProcInode::open(u32 flags, File** out) {
    if (S_ISDIR(mode)) {
        auto* f = new InodeFile();
        *out = f;
        return 0;
    }
    auto* f = new ProcFile();
    f->pino = this;
    i64 r = 0;
    if (kind == K::File) {
        gen_static(f->content, entry->gen);
    } else if (kind == K::PidFile || kind == K::Fdinfo) {
        Process* p = get_process(pid);
        if (!p) r = -ESRCH;
        else {
            if (kind == K::Fdinfo) {
                RefPtr<File> fl = p->files ? p->files->get(fd) : RefPtr<File>();
                if (!fl) r = -ENOENT;
                else
                    sappend(f->content, "pos:\t%llu\nflags:\t0%o\nmnt_id:\t20\nino:\t%llu\n",
                            (unsigned long long)fl->pos, fl->flags, (unsigned long long)(fl->inode ? fl->inode->ino : 0));
            } else {
                Thread* th = nullptr;
                bool need_thread = tid && tid != p->pid;
                if (need_thread) {
                    // Thread-level files read thread fields under the process lock.
                    bool irq = p->lock.lock();
                    th = find_thread_locked(p, tid);
                    p->lock.unlock(irq);
                    if (!th) r = -ESRCH;
                }
                if (!r) r = gen_pid_file(f->content, p, th, pentry->pf);
            }
            proc::put(p);
        }
    } else {
        r = -EINVAL;
    }
    if (r < 0) {
        delete f;
        return r;
    }
    *out = f;
    return 0;
}

struct ProcSuper : SuperBlock {
    ProcSuper() {
        fstype = "proc";
        dev = 0x3000;
    }
    i64 statfs(void* out) override {
        SuperBlock::statfs(out);
        static_cast<u64*>(out)[0] = 0x9fa0;  // PROC_SUPER_MAGIC
        return 0;
    }
};

i64 proc_mount(const char*, u32, const char*, SuperBlock** out) {
    if (!g_proc_sb) {
        g_proc_sb = new ProcSuper();
        auto* root = new ProcInode(g_proc_sb, 1, S_IFDIR | 0555, K::Root);
        root->nlink = 2;
        g_proc_sb->root = root;
        random_fill(g_boot_id, 16);
        g_boot_id[6] = (g_boot_id[6] & 0x0f) | 0x40;
        g_boot_id[8] = (g_boot_id[8] & 0x3f) | 0x80;
    }
    *out = g_proc_sb;
    return 0;
}

const FileSystemType g_proc_type = {"proc", proc_mount, true};

}  // namespace

void procfs_register() { register_filesystem(&g_proc_type); }
