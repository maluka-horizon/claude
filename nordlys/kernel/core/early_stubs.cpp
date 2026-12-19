// TEMPORARY: placeholders until the scheduler/process subsystems exist.
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/arch.h>
bool handle_page_fault(TrapFrame*, u64) { return false; }
void handle_user_exception(TrapFrame* f) { panic("user exception %llu", f->vector); }
extern "C" void user_return_prepare(TrapFrame*) {}
void smp_panic_stop_others() {}
extern "C" void sched_finish_switch_new() {}
extern "C" void kthread_exit_trampoline(u64) { arch::halt_forever(); }
extern "C" void syscall_dispatch(TrapFrame*) {}
[[noreturn]] void kernel_main_thread_start() {
    LOGI("boot", "free memory: %llu MiB of %llu MiB", pmm::free_page_count() * 4 / 1024, pmm::total_pages() * 4 / 1024);
    void* a = kmalloc(100); void* b = kmalloc(5000); void* c = kmalloc(16);
    LOGI("boot", "heap test: %p %p %p", a, b, c);
    kfree(a); kfree(b); kfree(c);
    kprintf("NORDLYS-BOOT-OK\n");
    arch::halt_forever();
}
