// Kernel entry point and boot sequence.
#include <kernel/acpi.h>
#include <kernel/apic.h>
#include <kernel/arch.h>
#include <kernel/boot.h>
#include <kernel/cpu.h>
#include <kernel/drivers/serial.h>
#include <kernel/fbcon.h>
#include <kernel/gdt.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/time.h>
#include <kernel/version.h>

void boot_parse_limine();
[[noreturn]] void kernel_main_thread_start();

extern "C" void (*__init_array_start[])();
extern "C" void (*__init_array_end[])();

static void run_constructors() {
    for (auto* f = __init_array_start; f != __init_array_end; f++) (*f)();
}

extern "C" [[noreturn]] void kernel_entry() {
    arch::cli();
    boot_parse_limine();
    serial::init();
    percpu_init_bsp();
    cpu_detect_features();
    cpu_enable_features();
    kprintf("\n" NORDLYS_BANNER "\n");
    kprintf("Nordlys %s (%s) booting via %s, base revision %llu, %s firmware\n", NORDLYS_VERSION, NORDLYS_BUILD_ID,
            g_boot.bootloader, g_boot.loaded_base_revision, g_boot.uefi ? "UEFI" : "BIOS");
    kprintf("cmdline: %s\n", g_boot.cmdline);
    if (cmdline_has("debug")) g_log_level = LOG_DEBUG;

    pmm::init();
    paging::init();
    run_constructors();
    gdt::init_cpu(this_cpu());
    irq::init_idt();
    irq::load_idt();

    if (!cmdline_has("nofbcon")) {
        fbcon::init();
        if (fbcon::active()) {
            log_enable_fbcon(true);
            kprintf(NORDLYS_BANNER "\n");
        }
    }
    LOGI("cpu", "%s (%s) family %u model %u; xsave area %u bytes; %zu CPU(s) reported", g_cpu_features.brand,
         g_cpu_features.vendor, g_cpu_features.family, g_cpu_features.model, g_cpu_features.xsave_size,
         g_boot.cpu_count);
    if (g_boot.has_fb)
        LOGI("fb", "framebuffer %ux%u %ubpp pitch %u at phys %llx", g_boot.fb.width, g_boot.fb.height, g_boot.fb.bpp,
             g_boot.fb.pitch, g_boot.fb.phys);

    acpi::init();
    apic::init_bsp();
    ioapic::init();
    time::init_early();
    apic::calibrate_timer();

    kernel_main_thread_start();
}
