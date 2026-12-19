// Second boot stage: runs once the scheduler exists.
#include <kernel/arch.h>
#include <kernel/apic.h>
#include <kernel/cpu.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/sched.h>
#include <kernel/smp.h>
#include <kernel/time.h>

extern "C" void syscall_init_cpu();
void selftest_run_early();

namespace {

i64 kinit_main(void*) {
    smp::start_aps();
    pmm::reclaim_bootloader_memory();
    sched::start_reaper();
    LOGI("boot", "free memory: %llu MiB of %llu MiB", pmm::free_page_count() * 4 / 1024,
         pmm::total_pages() * 4 / 1024);
    if (cmdline_has("selftest")) selftest_run_early();
    kprintf("NORDLYS-BOOT-OK\n");
    return 0;
}

}  // namespace

[[noreturn]] void kernel_main_thread_start() {
    proc::init();
    sched::init();
    syscall_init_cpu();
    timers::init_cpu();
    if (!sched::create_kernel_thread("kinit", kinit_main, nullptr, 0)) panic("cannot create kinit thread");
    sched::enter_bsp();
}
