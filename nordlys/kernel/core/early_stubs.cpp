// TEMPORARY: placeholders until the memory-fault, signal and syscall layers exist.
#include <kernel/arch.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/sched.h>
bool handle_page_fault(TrapFrame*, u64) { return false; }
void handle_user_exception(TrapFrame* f) { panic("user exception %llu", f->vector); }
extern "C" void user_return_prepare(TrapFrame*) { sched::maybe_preempt(); }
extern "C" void syscall_dispatch(TrapFrame*) {}
