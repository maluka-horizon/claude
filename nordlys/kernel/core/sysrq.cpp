// Magic SysRq: debugging commands reachable from /proc/sysrq-trigger and the
// keyboard (Alt+SysRq+key), modelled on Linux.
#include <kernel/acpi.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/sched.h>
#include <kernel/sysrq.h>

namespace sysrq {

void handle(char c) {
    switch (c) {
        case 't': sched::dump_threads(false); break;
        case 'w': sched::dump_threads(true); break;
        case 'm': {
            HeapStats h = heap_stats();
            kprintf("sysrq: memory: %llu of %llu pages free; heap slab %llu B, large %llu B, %llu allocs, %llu frees\n",
                    (unsigned long long)pmm::free_page_count(), (unsigned long long)pmm::total_pages(),
                    (unsigned long long)h.slab_bytes, (unsigned long long)h.large_bytes,
                    (unsigned long long)h.allocs, (unsigned long long)h.frees);
            break;
        }
        case 'b': acpi::reboot();
        case 'o': acpi::shutdown();
        case 'c': panic("sysrq: crash requested");
        case '\n':
        case ' ': break;
        default:
            kprintf("sysrq: HELP: t=dump threads w=blocked threads m=memory b=reboot o=power off c=crash\n");
            break;
    }
}

}  // namespace sysrq
