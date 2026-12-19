// Application processor start-up through the Limine MP protocol, and
// cross-CPU function calls.
#include <limine.h>

#include <kernel/apic.h>
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/gdt.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/sched.h>
#include <kernel/smp.h>
#include <kernel/time.h>

extern "C" void syscall_init_cpu();

namespace smp {

namespace {

volatile u32 g_started = 0;
Spinlock g_call_lock("smpcall");
void (*volatile g_call_fn)(void*) = nullptr;
void* volatile g_call_arg = nullptr;
volatile u32 g_call_pending = 0;

void call_ipi(TrapFrame*, void*) {
    auto fn = g_call_fn;
    void* arg = g_call_arg;
    fn(arg);
    __atomic_sub_fetch(&g_call_pending, 1, __ATOMIC_RELEASE);
}

extern "C" [[noreturn]] void ap_entry(limine_mp_info* info) {
    u32 idx = (u32)info->extra_argument;
    Cpu* c = &g_cpus[idx];
    arch::cli();
    paging::init_ap();
    arch::wrmsr(arch::MSR_GS_BASE, reinterpret_cast<u64>(c));
    arch::wrmsr(arch::MSR_KERNEL_GS_BASE, 0);
    cpu_enable_features();
    gdt::init_cpu(c);
    irq::load_idt();
    syscall_init_cpu();
    apic::init_ap();
    timers::init_cpu();
    __atomic_add_fetch(&g_started, 1, __ATOMIC_RELEASE);
    sched::enter_ap();
}

}  // namespace

u32 start_aps() {
    irq::set_handler(VEC_CALL, call_ipi);
    g_cpus[0].lapic_id = apic::id();
    u32 next = 1;
    for (usize i = 0; i < g_boot.cpu_count && next < MAX_CPUS; i++) {
        auto* info = static_cast<limine_mp_info*>(g_boot.cpus[i].limine_info);
        if (!info || info->lapic_id == g_boot.bsp_lapic_id) continue;
        Cpu* c = &g_cpus[next];
        c->self = c;
        c->id = next;
        c->lapic_id = info->lapic_id;
        info->extra_argument = next;
        __atomic_store_n(&info->goto_address, &ap_entry, __ATOMIC_RELEASE);
        next++;
    }
    u32 expected = next - 1;
    u64 deadline = time::monotonic_ns() + 3 * time::NS_PER_SEC;
    // Wait until every AP runs on its idle thread (off the bootloader stack).
    for (;;) {
        u32 online = 0;
        for (u32 i = 1; i < next; i++)
            if (__atomic_load_n(&g_cpus[i].online, __ATOMIC_ACQUIRE)) online++;
        if (online == expected) break;
        if (time::monotonic_ns() > deadline) {
            LOGW("smp", "only %u of %u application processors came online", online, expected);
            break;
        }
        sched::yield();
    }
    u32 n = 1;
    for (u32 i = 1; i < next; i++)
        if (g_cpus[i].online) n++;
    g_cpu_count = n;
    LOGI("smp", "%u CPU(s) online", n);
    return n;
}

u32 online_count() { return g_cpu_count; }

void call_on_others(void (*fn)(void*), void* arg) {
    if (g_cpu_count <= 1) return;
    bool irq = g_call_lock.lock();
    g_call_fn = fn;
    g_call_arg = arg;
    u32 others = 0;
    u32 self = this_cpu()->id;
    for (u32 i = 0; i < g_cpu_count; i++)
        if (i != self && g_cpus[i].online) others++;
    __atomic_store_n(&g_call_pending, others, __ATOMIC_RELEASE);
    for (u32 i = 0; i < g_cpu_count; i++)
        if (i != self && g_cpus[i].online) apic::send_ipi(g_cpus[i].lapic_id, VEC_CALL);
    // Interrupts stay enabled while waiting if they were enabled on entry, so a
    // concurrent caller blocked on g_call_lock cannot deadlock against us.
    while (__atomic_load_n(&g_call_pending, __ATOMIC_ACQUIRE)) arch::pause();
    g_call_lock.unlock(irq);
}

}  // namespace smp

void smp_panic_stop_others() {
    if (g_cpu_count > 1) apic::send_nmi_all_others();
}
