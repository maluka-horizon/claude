#pragma once
#include <kernel/sched.h>
#include <kernel/vm.h>
#include <nstd/containers.h>
#include <nstd/types.h>

struct File;
struct Dentry;
struct Tty;
struct FdTable;
struct FsContext;
struct SignalHandlers;

struct Credentials {
    u32 uid = 0, euid = 0, suid = 0, fsuid = 0;
    u32 gid = 0, egid = 0, sgid = 0, fsgid = 0;
    u32 groups[16] = {};
    u32 ngroups = 0;
};

struct RLimit {
    u64 cur, max;
};
constexpr int RLIMIT_COUNT = 16;

struct Process {
    i32 pid = 0;
    i32 pgid = 0;
    i32 sid = 0;
    Process* parent = nullptr;
    nstd::ListNode sibling_node;
    nstd::ListNode all_node;
    nstd::IntrusiveList<Thread, &Thread::proc_node> threads;
    u32 thread_count = 0;

    nstd::RefPtr<AddressSpace> mm;
    FdTable* files = nullptr;        // refcounted (shared with CLONE_FILES)
    FsContext* fs = nullptr;         // refcounted (shared with CLONE_FS)
    SignalHandlers* sighand = nullptr;  // refcounted (shared with CLONE_SIGHAND)
    Credentials cred;
    Personality personality = Personality::Native;
    u64 shared_sigpending = 0;
    void* shared_siginfo[64] = {};
    int exit_signal = 17;  // SIGCHLD
    i32 exit_status = 0;   // wait status encoding
    bool exiting = false;
    bool zombie = false;
    bool reaped = false;
    bool stopped = false;
    bool continued_report = false;
    int stop_signal = 0;
    bool stop_report = false;
    bool did_exec = false;
    bool is_kernel = false;
    Thread* group_exit_by = nullptr;
    Tty* ctty = nullptr;
    char comm[16] = {};
    nstd::String exe_path;
    nstd::String cmdline;  // NUL-separated argv
    nstd::String environ;  // NUL-separated envp (snapshot for /proc)
    u64 start_ns = 0;
    u64 utime_ns = 0, stime_ns = 0;      // accumulated from exited threads
    u64 cutime_ns = 0, cstime_ns = 0;    // reaped children
    u64 minflt = 0, majflt = 0;
    RLimit rlimits[RLIMIT_COUNT];
    u64 alarm_deadline = 0;
    Timer alarm_timer;
    u64 itimer_interval_ns = 0;
    WaitQueue child_wait;       // parent waits here for children state changes
    WaitQueue vfork_wait;
    bool vfork_done = true;
    Process* vfork_parent = nullptr;
    u32 umask_ = 022;
    i32 nice = 0;
    u64 personality_flags = 0;  // Linux personality(2) value
    void* win32 = nullptr;      // subsystem-private data (unused by kernel)
    nstd::IntrusiveList<Process, &Process::sibling_node> children;
    u32 refs = 1;  // parent/creator reference + one per thread + temporary lookups
};

namespace proc {
void init();
Process* kernel_process();
Process* find(i32 pid);         // returns with no extra reference; caller must hold g_proc_lock or accept races
Process* create(Process* parent);
i32 alloc_pid();
void release_pid(i32 pid);
void reap(Process* p);         // detaches a zombie from its parent and drops the parent's reference
void get(Process* p);
void put(Process* p);          // frees the process when the last reference goes
extern Mutex g_tree_lock;      // protects parent/child links and the process list
extern nstd::IntrusiveList<Process, &Process::all_node> g_all;
u32 count();
}  // namespace proc

inline Process* current_process();
#include <kernel/cpu.h>
inline Process* current_process() { return current_thread()->process; }
