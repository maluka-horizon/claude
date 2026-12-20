#pragma once
#include <kernel/spinlock.h>
#include <nstd/containers.h>
#include <nstd/types.h>

struct Process;
struct TrapFrame;
struct Thread;

enum class ThreadState : u8 { Runnable, Running, Blocked, Stopped, Dead };

// ABI personality of a thread (selected at exec from the binary format).
enum class Personality : u8 {
    Native = 0,   // Nordlys native ELF64
    Linux64 = 1,  // Linux x86-64 ELF
    Linux32 = 2,  // Linux i386 ELF32 / a.out (int 0x80)
    Win64 = 3,    // PE32+ via the Win32 subsystem (native syscalls underneath)
    Win32 = 4,    // PE32 via the 32-bit Win32 subsystem
};
const char* personality_name(Personality p);

// One-shot timer driven by the per-CPU LAPIC timer.
struct Timer {
    u64 deadline = 0;
    void (*fn)(Timer*) = nullptr;
    void* ctx = nullptr;
    nstd::ListNode node;
    int cpu = -1;
    bool armed = false;
    volatile bool running = false;  // callback executing
};

namespace timers {
void init_cpu();
void arm(Timer* t, u64 deadline_ns);  // arms on the current CPU
bool cancel(Timer* t);
// Programs the local APIC timer for the earliest of the next timer deadline
// and the end of the running thread's time slice. Interrupts must be off.
void reprogram();
}  // namespace timers

struct Waiter {
    Thread* thread;
    nstd::ListNode node;
    bool woken = false;
};

class WaitQueue {
public:
    void add(Waiter* w);
    void remove(Waiter* w);
    void wake_one();
    void wake_all();
    usize count();
    Spinlock lock{"waitq"};
    u64 gen = 0;  // bumped by every wake call (edge detection for epoll)
    nstd::IntrusiveList<Waiter, &Waiter::node> waiters;
};

constexpr int WAIT_OK = 0;
constexpr int WAIT_INTR = -4;       // -EINTR
constexpr int WAIT_TIMEOUT = -110;  // -ETIMEDOUT

// Sleeping mutex.
class Mutex {
public:
    void lock();
    bool try_lock();
    void unlock();
    bool held_by_current() const;

private:
    Spinlock sl_{"mutex"};
    Thread* owner_ = nullptr;
    nstd::IntrusiveList<Waiter, &Waiter::node> waiters_;
};

class MutexGuard {
public:
    explicit MutexGuard(Mutex& m) : m_(m) { m_.lock(); }
    ~MutexGuard() { m_.unlock(); }

private:
    Mutex& m_;
};

struct Thread {
    u32 tid = 0;
    Process* process = nullptr;
    volatile ThreadState state = ThreadState::Runnable;
    u64 saved_rsp = 0;
    u8* kstack = nullptr;
    u64 kstack_top = 0;
    u8* fpu = nullptr;  // XSAVE area (64-byte aligned)
    u8* fpu_alloc = nullptr;
    u64 fs_base = 0, gs_base = 0;
    u64 tls_desc[3] = {0, 0, 0};
    Personality personality = Personality::Native;
    bool kernel_thread = false;
    bool is_idle = false;
    int priority = 1;  // 0 = interactive, 1 = normal, 2 = background
    int cpu = -1;
    u64 affinity = ~0ull;

    nstd::ListNode run_node;
    nstd::ListNode proc_node;
    nstd::ListNode all_node;
    Timer sleep_timer;
    volatile bool interruptible = false;  // current wait may be broken by signals
    volatile bool on_cpu = false;         // executing (or switching out) on some CPU
    u16 fsindex = 0, gsindex = 0;         // saved user segment selectors

    // Signals
    u64 sigmask = 0;
    u64 sigpending = 0;  // thread-directed
    u64 saved_sigmask = 0;
    u64 real_blocked = 0;  // mask before rt_sigtimedwait unblocked the awaited set
    bool restore_sigmask = false;
    u64 altstack_sp = 0, altstack_size = 0;
    u32 altstack_flags = 2;  // SS_DISABLE
    void* siginfo_pending[64] = {};

    // Linux thread bookkeeping
    u64 set_child_tid = 0;  // written once when the thread first runs
    u64 clear_child_tid = 0;
    u64 robust_list = 0;
    u64 robust_len = 0;  // 24: x86-64 robust_list_head, 12: i386 layout

    // Kernel buffer [kwin_lo, kwin_hi) that the i386 compat layer passes to
    // x86-64 handlers as if it were user memory (see abi/linux/sys32.cpp).
    u64 kwin_lo = 0, kwin_hi = 0;

    // Accounting
    u64 utime_ns = 0, stime_ns = 0;
    u64 start_ns = 0;
    u64 last_switch_in = 0;
    u64 slice_end = 0;
    u64 vruntime = 0;
    u64 nvcsw = 0, nivcsw = 0;
    char name[32] = {};
    i64 exit_value = 0;
    TrapFrame* user_frame = nullptr;  // TrapFrame at top of kernel stack
    // restart_syscall(2) continuation set by a call that returned -ERESTART_RESTARTBLOCK.
    i64 (*restart_fn)(Thread*) = nullptr;
    u64 restart_data[4] = {};
    void* wait_obj = nullptr;
};

namespace sched {
void init();                       // global scheduler state (BSP, before threads exist)
[[noreturn]] void enter_bsp();     // BSP: switch from the boot stack into the idle thread
[[noreturn]] void enter_ap();      // AP: same, for an application processor
void start_reaper();
[[noreturn]] void idle_loop();
u64 current_slice_end();           // 0 if the idle thread is running
void schedule();
void yield();
void maybe_preempt();         // called on return to user if need_resched
void wake(Thread* t);         // Blocked -> Runnable
void wake_interruptible(Thread* t);  // wakes only if blocked in an interruptible wait
void block_current();         // marks current Blocked (caller must call schedule())
void make_runnable(Thread* t);
Thread* create_kernel_thread(const char* name, i64 (*fn)(void*), void* arg, int priority = 1);
// Allocates a thread (kernel stack, tid) in Blocked state; tid 0 = allocate.
Thread* alloc_thread(Process* p, i32 tid = 0);
// Frees a thread that never ran or has died (drops its process reference).
void free_thread(Thread* t);
[[noreturn]] void exit_current_kernel_thread(i64 code);
// Sleeps for at least `ns` nanoseconds. Returns WAIT_INTR if interrupted.
int sleep_ns(u64 ns, bool interruptible = true);
int sleep_until(u64 deadline_ns, bool interruptible = true);
void tick();                  // timeslice accounting from the timer interrupt
u32 runnable_count();
u64 context_switches();
void prepare_thread_fpu(Thread* t);
// Saves the current thread's live FPU state into dst (fork/clone).
void copy_current_fpu(Thread* dst);
// New user thread whose TrapFrame (at the kernel stack top) is filled in:
// it starts by returning to user mode.
void setup_user_thread(Thread* t);
// Thread of a user process that first runs `fn` in kernel mode (init).
void setup_process_kernel_entry(Thread* t, i64 (*fn)(void*), void* arg);
void set_current_name(const char* n);
// Iterate all threads (for /proc). Callback runs with the thread list locked.
void for_each_thread(void (*fn)(Thread*, void*), void* ctx);
void dump_threads(bool blocked_only);
extern Spinlock g_rq_lock;
extern Spinlock g_threads_lock;
}  // namespace sched

// Wait-queue protocol (see wait_event below):
//   prepare_to_wait() enqueues the waiter and marks the thread Blocked;
//   the caller re-checks its condition and calls schedule_until();
//   finish_wait() dequeues and marks the thread Running again.
void prepare_to_wait(WaitQueue& wq, Waiter& w, bool interruptible);
void finish_wait(WaitQueue& wq, Waiter& w);
void schedule_until(u64 deadline_ns);  // 0 = no deadline
bool current_signal_pending();
u64 now_ns();

// Blocks until cond() is true. Returns WAIT_OK, WAIT_INTR (signal) or
// WAIT_TIMEOUT. deadline_ns is absolute monotonic time (0 = forever).
template <class Cond> int wait_event(WaitQueue& wq, Cond cond, bool interruptible = true, u64 deadline_ns = 0) {
    if (cond()) return WAIT_OK;
    Waiter w;
    int r = WAIT_OK;
    for (;;) {
        prepare_to_wait(wq, w, interruptible);
        if (cond()) break;
        if (interruptible && current_signal_pending()) {
            r = WAIT_INTR;
            break;
        }
        if (deadline_ns && now_ns() >= deadline_ns) {
            r = WAIT_TIMEOUT;
            break;
        }
        schedule_until(deadline_ns);
    }
    finish_wait(wq, w);
    return r;
}
