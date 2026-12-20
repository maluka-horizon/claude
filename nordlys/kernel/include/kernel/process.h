#pragma once
#include <kernel/sched.h>
#include <kernel/vm.h>
#include <nstd/containers.h>
#include <nstd/types.h>

class File;
struct Dentry;
struct Tty;
struct FdTable;
struct FsContext;
namespace sig {
struct SignalHandlers;
}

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
    nstd::IntrusiveList<Thread, &Thread::proc_node> threads;  // protected by `lock`
    u32 thread_count = 0;
    // Protects the thread list and all signal state (pending sets, masks,
    // stop/exit flags) of the process and its threads.
    Spinlock lock{"proc"};
    WaitQueue stop_wq;  // threads parked by a group stop

    nstd::RefPtr<AddressSpace> mm;
    FdTable* files = nullptr;        // refcounted (shared with CLONE_FILES)
    FsContext* fs = nullptr;         // refcounted (shared with CLONE_FS)
    sig::SignalHandlers* sighand = nullptr;  // refcounted (shared with CLONE_SIGHAND)
    Credentials cred;
    Personality personality = Personality::Native;
    u64 shared_sigpending = 0;
    void* shared_siginfo[64] = {};
    int exit_signal = 17;  // SIGCHLD
    i32 exit_status = 0;   // wait status encoding
    bool exiting = false;      // group exit in progress
    int group_exit_status = 0; // wait-status of the group exit
    bool zombie = false;
    bool reaped = false;
    bool stopped = false;
    bool continued_report = false;
    int stop_signal = 0;
    bool stop_report = false;
    bool did_exec = false;
    bool is_kernel = false;
    Thread* group_exit_by = nullptr;
    Thread* de_thread = nullptr;  // execve in progress: other threads exit
    u64 child_events = 0;         // bumped (under g_tree_lock) on child state changes
    nstd::Vector<u64> auxv;       // for /proc/<pid>/auxv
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
    u64 itimer_interval_ns = 0;     // read by the timer callback
    u64 itimer_interval_saved = 0;  // configured ITIMER_REAL interval (getitimer)
    WaitQueue child_wait;       // parent waits here for children state changes
    WaitQueue signalfd_wq;      // woken whenever a signal is queued (signalfd readers)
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
Process* create(Process* parent, i32 forced_pid = 0);
// Creates pid 1 and runs `path` in it.
void start_init(const char* path);
Process* init_process();
i32 alloc_pid();
void release_pid(i32 pid);
void reap(Process* p);         // detaches a zombie from its parent and drops the parent's reference
void get(Process* p);
void put(Process* p);          // frees the process when the last reference goes
extern Mutex g_tree_lock;      // protects parent/child links and the process list
extern nstd::IntrusiveList<Process, &Process::all_node> g_all;
u32 count();
// exit(2) for the current thread (the process exits with its last thread).
[[noreturn]] void exit_thread(int code);
// Terminates the whole thread group; `wait_status` is in wait(2) encoding.
[[noreturn]] void exit_group(int wait_status);
}  // namespace proc

// Switches the current CPU to the kernel page tables (before dropping an mm).
void vm_switch_to_kernel();

inline Process* current_process();
#include <kernel/cpu.h>
inline Process* current_process() { return current_thread()->process; }
