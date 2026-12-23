// POSIX/Linux signals.
#pragma once
#include <kernel/sched.h>
#include <nstd/types.h>

struct Process;
struct TrapFrame;

namespace sig {

constexpr int SIGHUP = 1, SIGINT = 2, SIGQUIT = 3, SIGILL = 4, SIGTRAP = 5, SIGABRT = 6, SIGBUS = 7, SIGFPE = 8,
              SIGKILL = 9, SIGUSR1 = 10, SIGSEGV = 11, SIGUSR2 = 12, SIGPIPE = 13, SIGALRM = 14, SIGTERM = 15,
              SIGSTKFLT = 16, SIGCHLD = 17, SIGCONT = 18, SIGSTOP = 19, SIGTSTP = 20, SIGTTIN = 21, SIGTTOU = 22,
              SIGURG = 23, SIGXCPU = 24, SIGXFSZ = 25, SIGVTALRM = 26, SIGPROF = 27, SIGWINCH = 28, SIGIO = 29,
              SIGPWR = 30, SIGSYS = 31, SIGRTMIN = 32, NSIG = 64;

// si_code values
constexpr int SI_USER = 0, SI_KERNEL = 0x80, SI_QUEUE = -1, SI_TIMER = -2, SI_TKILL = -6;
constexpr int SEGV_MAPERR = 1, SEGV_ACCERR = 2;
constexpr int BUS_ADRALN = 1, BUS_ADRERR = 2;
constexpr int ILL_ILLOPC = 1, ILL_PRVOPC = 5;
constexpr int FPE_INTDIV = 1, FPE_FLTDIV = 3, FPE_FLTINV = 7;
constexpr int TRAP_BRKPT = 1, TRAP_TRACE = 2;
constexpr int CLD_EXITED = 1, CLD_KILLED = 2, CLD_DUMPED = 3, CLD_TRAPPED = 4, CLD_STOPPED = 5, CLD_CONTINUED = 6;

// sa_flags
constexpr u64 SA_NOCLDSTOP = 1, SA_NOCLDWAIT = 2, SA_SIGINFO = 4, SA_ONSTACK = 0x08000000,
              SA_RESTART = 0x10000000, SA_NODEFER = 0x40000000, SA_RESETHAND = 0x80000000,
              SA_RESTORER = 0x04000000;
constexpr u64 SIG_DFL = 0, SIG_IGN = 1;
constexpr int SS_ONSTACK = 1, SS_DISABLE = 2;

inline u64 bit(int s) { return 1ull << (s - 1); }
constexpr u64 UNBLOCKABLE = (1ull << (SIGKILL - 1)) | (1ull << (SIGSTOP - 1));

// Kernel-side siginfo (converted to the ABI layout at delivery).
struct SigInfo {
    int signo = 0;
    int code = 0;
    int errno_ = 0;
    i32 pid = 0;    // sender / child pid
    u32 uid = 0;
    i32 status = 0; // SIGCHLD exit status
    u64 addr = 0;   // fault address
    u64 value = 0;  // sigqueue value / timer
    i64 utime = 0, stime = 0;
    int timerid = 0, overrun = 0;
    int fd = 0;
    i64 band = 0;
    u16 addr_lsb = 0;
};

struct KSigAction {
    u64 handler = SIG_DFL;
    u64 flags = 0;
    u64 restorer = 0;
    u64 mask = 0;
};

struct SignalHandlers {
    KSigAction action[NSIG];
    Spinlock lock{"sighand"};
    u32 refs = 1;
};

SignalHandlers* handlers_alloc();
SignalHandlers* handlers_clone(SignalHandlers* h);
void handlers_put(SignalHandlers* h);
// exec(): handlers reset to SIG_DFL (ignored stay ignored).
void handlers_reset_on_exec(SignalHandlers* h);

// Sends a signal to a process (any thread that does not block it).
int send_process(Process* p, int signo, const SigInfo* info);
// Sends a signal to a specific thread.
int send_thread(Thread* t, int signo, const SigInfo* info);
// Sends to every process in a process group. Returns 0 or -ESRCH.
int send_group(i32 pgid, int signo, const SigInfo* info);
// Synchronous fault signal for the current thread (cannot be blocked or ignored).
void force_fault(int signo, int code, u64 addr);
// Delivers pending signals before returning to user mode (called with IRQs
// disabled; may enable them). `f` is the user TrapFrame.
void deliver_pending(TrapFrame* f);
// System call restart bookkeeping: called after a syscall returned `ret`.
bool pending_for_current();
// Dequeue for sigtimedwait: returns signo or 0.
int dequeue_from(u64 set, SigInfo* out);
// Linux rt_sigreturn: restores the frame; returns the value for rax.
i64 rt_sigreturn(TrapFrame* f);
i64 sigreturn32(TrapFrame* f, bool rt);
// Wakes the thread if it is in an interruptible wait.
void signal_wake(Thread* t);
// Default action helpers
bool default_ignored(int s);
bool is_stop_signal(int s);
// Stops / continues all threads of the current process (job control).
void do_group_stop(int signo);
// Loads the initial FPU/SSE state into the registers (execve).
void fpu_reset_current();
// Converts to the user siginfo_t layout (128 bytes).
void siginfo_to_user64(const SigInfo& si, u8* out);
void siginfo_to_user32(const SigInfo& si, u8* out);
// Sends to thread `tid` of process `p` (tgkill). Returns 0, -ESRCH or -EINVAL.
int send_tid(Process* p, u32 tid, int signo, const SigInfo* info);
// Drops pending instances of `s` (handler set to ignore).
void discard_pending(Process* p, int s);
// Builds an i386 signal frame (sigframe or rt_sigframe).
bool setup_frame32(TrapFrame* f, int signo, const SigInfo* info, const KSigAction* ka, u64 oldmask);

}  // namespace sig
