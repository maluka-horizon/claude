// clone/wait/exec interfaces shared by the system call layer.
#pragma once
#include <nstd/containers.h>
#include <nstd/types.h>

struct TrapFrame;
struct Thread;
struct Process;

constexpr u64 CLONE_VM = 0x100, CLONE_FS = 0x200, CLONE_FILES = 0x400, CLONE_SIGHAND = 0x800, CLONE_PIDFD = 0x1000,
              CLONE_PTRACE = 0x2000, CLONE_VFORK = 0x4000, CLONE_PARENT = 0x8000, CLONE_THREAD = 0x10000,
              CLONE_NEWNS = 0x20000, CLONE_SYSVSEM = 0x40000, CLONE_SETTLS = 0x80000, CLONE_PARENT_SETTID = 0x100000,
              CLONE_CHILD_CLEARTID = 0x200000, CLONE_DETACHED = 0x400000, CLONE_UNTRACED = 0x800000,
              CLONE_CHILD_SETTID = 0x1000000, CLONE_IO = 0x80000000ull;

constexpr u32 WNOHANG = 1, WUNTRACED = 2, WEXITED = 4, WCONTINUED = 8, WNOWAIT = 0x01000000, WNOTHREAD = 0x20000000,
              WALL = 0x40000000, WCLONE = 0x80000000u;

struct CloneArgs {
    u64 flags = 0;
    u64 stack = 0;
    u64 parent_tid = 0;
    u64 child_tid = 0;
    u64 tls = 0;
    u64 exit_signal = 0;
};

struct WaitResult {
    i32 pid = 0;
    u32 uid = 0;
    int status = 0;     // wait(2) status word
    int code = 0;       // CLD_* for waitid
    int si_status = 0;
    u64 utime_ns = 0, stime_ns = 0;
};

namespace proc {
// Returns the new thread/process id (in the parent) or -errno.
i64 do_clone(TrapFrame* f, const CloneArgs& a);
// Returns the pid of the reported child, 0 (WNOHANG, nothing ready) or -errno.
i64 do_wait(i64 pid, u32 options, WaitResult* res);
void process_release_unstarted(Process* p);
void report_job_change(Process* p);
}  // namespace proc

// i386 TLS descriptors (set_thread_area); `udesc` is a user pointer to
// struct user_desc. Applies to thread `t` (current or not yet started).
i64 set_thread_area_for(Thread* t, u64 udesc);

namespace exec {
// execve() from a system call: on success the frame is rewritten for the
// new program and 0 is returned (the caller must not touch f->rax).
i64 execve(TrapFrame* f, const char* upath, u64 uargv, u64 uenvp, bool compat_ptrs);
// Same with a kernel path (execveat).
i64 execve_path(TrapFrame* f, nstd::String path, u64 uargv, u64 uenvp, bool compat_ptrs);
// execve() with kernel strings (used to start init).
i64 execve_kernel(TrapFrame* f, const char* path, const char* const* argv, const char* const* envp);
}  // namespace exec
