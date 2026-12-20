// Second boot stage: runs once the scheduler exists.
#include <kernel/arch.h>
#include <kernel/apic.h>
#include <kernel/cpu.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/sched.h>
#include <kernel/smp.h>
#include <kernel/input.h>
#include <kernel/syscall.h>
#include <kernel/time.h>
#include <kernel/tty.h>
#include <kernel/vfs.h>

extern "C" void syscall_init_cpu();
void selftest_run_early();
void devices_init();

namespace {

i64 kinit_main(void*) {
    smp::start_aps();
    pmm::reclaim_bootloader_memory();
    sched::start_reaper();
    LOGI("boot", "free memory: %llu MiB of %llu MiB", pmm::free_page_count() * 4 / 1024,
         pmm::total_pages() * 4 / 1024);
    devices_init();
    tty::init();
    input::init();
    ps2::init();
    sys::init_tables();
    vfs::init();
    if (cmdline_has("selftest")) selftest_run_early();
    kprintf("NORDLYS-BOOT-OK\n");
    if (cmdline_has("noinit")) return 0;
    static char init_path[256];
    bool have = cmdline_get("init", init_path, sizeof(init_path)) && init_path[0];
    proc::start_init(have ? init_path : nullptr);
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
