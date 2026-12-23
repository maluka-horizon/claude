// x86-64 4-level paging: kernel page tables, address space creation and
// low-level mapping primitives.
#include <kernel/arch.h>
#include <kernel/boot.h>
#include <kernel/cpu.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/spinlock.h>
#include <nstd/containers.h>

extern "C" char __text_start[], __text_end[], __rodata_start[], __rodata_end[], __data_start[], __kernel_end[];
extern "C" char __kernel_start[];

namespace paging {

namespace {

u64 g_kernel_pml4 = 0;
bool g_has_1g = false, g_has_pge = false, g_has_nx = true;
Spinlock g_kmap_lock("kmap");

inline u64* table(u64 phys) { return phys_to_virt<u64>(phys); }

u64 alloc_table() {
    u64 p = pmm::alloc_page(true);
    if (p) pmm::page_of(p)->flags |= PG_PT;
    return p;
}

u64 nx(u64 f) { return g_has_nx ? f : (f & ~PTE_NX); }

// Maps [virt, virt+len) -> [phys, ...) in the kernel tables using the largest
// page size that fits.
void map_kernel_range(u64 virt, u64 phys, u64 len, u64 flags, bool large_ok, bool wc) {
    u64 end = virt + len;
    while (virt < end) {
        u64 remain = end - virt;
        u64* pml4 = table(g_kernel_pml4);
        u64& e4 = pml4[(virt >> 39) & 511];
        if (!(e4 & PTE_P)) e4 = alloc_table() | PTE_P | PTE_W;
        u64* pdpt = table(e4 & PTE_ADDR);
        u64& e3 = pdpt[(virt >> 30) & 511];
        if (large_ok && g_has_1g && !(virt & ((1ull << 30) - 1)) && !(phys & ((1ull << 30) - 1)) && remain >= (1ull << 30) &&
            !(e3 & PTE_P)) {
            e3 = phys | flags | PTE_PS | (wc ? (PTE_PAT2M | PTE_PWT) : 0);
            virt += 1ull << 30;
            phys += 1ull << 30;
            continue;
        }
        if (e3 & PTE_PS) {  // already covered by a 1G page
            u64 skip = (1ull << 30) - (virt & ((1ull << 30) - 1));
            virt += skip;
            phys += skip;
            continue;
        }
        if (!(e3 & PTE_P)) e3 = alloc_table() | PTE_P | PTE_W;
        u64* pd = table(e3 & PTE_ADDR);
        u64& e2 = pd[(virt >> 21) & 511];
        if (large_ok && !(virt & ((1ull << 21) - 1)) && !(phys & ((1ull << 21) - 1)) && remain >= (1ull << 21) &&
            !(e2 & PTE_P)) {
            e2 = phys | flags | PTE_PS | (wc ? (PTE_PAT2M | PTE_PWT) : 0);
            virt += 1ull << 21;
            phys += 1ull << 21;
            continue;
        }
        if (e2 & PTE_PS) {
            u64 skip = (1ull << 21) - (virt & ((1ull << 21) - 1));
            virt += skip;
            phys += skip;
            continue;
        }
        if (!(e2 & PTE_P)) e2 = alloc_table() | PTE_P | PTE_W;
        u64* pt = table(e2 & PTE_ADDR);
        pt[(virt >> 12) & 511] = phys | flags | (wc ? (PTE_PAT4K | PTE_PWT) : 0);
        virt += PAGE_SIZE;
        phys += PAGE_SIZE;
    }
}

// vmalloc bookkeeping
struct VmArea {
    u64 base;   // first mapped page
    u64 pages;  // mapped pages (guard page lies below base)
    bool guard;
};
nstd::Vector<VmArea>* g_vm_free;  // cached, still-mapped areas available for reuse
nstd::HashMap<u64, VmArea>* g_vm_used;
u64 g_vm_next = KERNEL_VMALLOC_BASE;
Spinlock g_vm_lock("vmalloc");

}  // namespace

u64 kernel_pml4() { return g_kernel_pml4; }

void init() {
    u32 a, b, c, d;
    arch::cpuid(0x80000001, 0, a, b, c, d);
    g_has_1g = d & (1u << 26);
    g_has_nx = d & (1u << 20);
    arch::cpuid(1, 0, a, b, c, d);
    g_has_pge = d & (1u << 13);

    g_kernel_pml4 = alloc_table();
    if (!g_kernel_pml4) panic("paging: out of memory");
    u64* pml4 = table(g_kernel_pml4);
    // Pre-allocate all kernel-half PDPTs so every address space shares them.
    for (int i = 256; i < 512; i++) pml4[i] = alloc_table() | PTE_P | PTE_W;

    u64 g = g_has_pge ? PTE_G : 0;
    for (usize i = 0; i < g_boot.region_count; i++) {
        auto& r = g_boot.regions[i];
        bool wc = false;
        switch (r.type) {
            case MemType::Usable:
            case MemType::BootloaderReclaimable:
            case MemType::KernelAndModules:
            case MemType::AcpiReclaimable:
            case MemType::AcpiNvs:
            case MemType::ReservedMapped:
                break;
            case MemType::Framebuffer:
                wc = true;
                break;
            default:
                continue;
        }
        u64 base = nstd::align_down(r.base, PAGE_SIZE);
        u64 end = nstd::align_up(r.base + r.length, PAGE_SIZE);
        map_kernel_range(hhdm() + base, base, end - base, nx(PTE_P | PTE_W | PTE_NX | g), true, wc);
    }

    // Kernel image with section permissions.
    u64 vbase = g_boot.kernel_virt_base, pbase = g_boot.kernel_phys_base;
    auto map_sec = [&](char* s, char* e, u64 flags) {
        u64 vs = nstd::align_down(reinterpret_cast<u64>(s), PAGE_SIZE);
        u64 ve = nstd::align_up(reinterpret_cast<u64>(e), PAGE_SIZE);
        if (ve > vs) map_kernel_range(vs, vs - vbase + pbase, ve - vs, flags, false, false);
    };
    map_sec(__kernel_start, __text_start, nx(PTE_P | PTE_NX | g));  // limine requests
    map_sec(__text_start, __text_end, PTE_P | g);
    map_sec(__rodata_start, __rodata_end, nx(PTE_P | PTE_NX | g));
    map_sec(__data_start, __kernel_end, nx(PTE_P | PTE_W | PTE_NX | g));

    arch::write_cr3(g_kernel_pml4);
    if (g_has_pge) arch::write_cr4(arch::read_cr4() | (1u << 7));

    g_vm_free = new nstd::Vector<VmArea>();
    g_vm_used = new nstd::HashMap<u64, VmArea>();
    LOGI("paging", "kernel page tables active (1G pages: %s, NX: %s, PGE: %s)", g_has_1g ? "yes" : "no",
         g_has_nx ? "yes" : "no", g_has_pge ? "yes" : "no");
}

void init_ap() {
    arch::write_cr3(g_kernel_pml4);
    if (g_has_pge) arch::write_cr4(arch::read_cr4() | (1u << 7));
}

u64 create_address_space() {
    u64 p = alloc_table();
    if (!p) return 0;
    u64* n = table(p);
    u64* k = table(g_kernel_pml4);
    for (int i = 256; i < 512; i++) n[i] = k[i];
    return p;
}

void destroy_address_space(u64 pml4) {
    u64* t4 = table(pml4);
    for (int i = 0; i < 256; i++) {
        if (!(t4[i] & PTE_P)) continue;
        u64* t3 = table(t4[i] & PTE_ADDR);
        for (int j = 0; j < 512; j++) {
            if (!(t3[j] & PTE_P) || (t3[j] & PTE_PS)) continue;
            u64* t2 = table(t3[j] & PTE_ADDR);
            for (int k = 0; k < 512; k++) {
                if (!(t2[k] & PTE_P) || (t2[k] & PTE_PS)) continue;
                pmm::free_page(t2[k] & PTE_ADDR);
            }
            pmm::free_page(t3[j] & PTE_ADDR);
        }
        pmm::free_page(t4[i] & PTE_ADDR);
    }
    pmm::free_page(pml4);
}

u64* walk(u64 pml4, u64 virt, bool create, bool user) {
    u64* t = table(pml4);
    for (int level = 3; level > 0; level--) {
        u64& e = t[(virt >> (12 + 9 * level)) & 511];
        if (!(e & PTE_P)) {
            if (!create) return nullptr;
            u64 n = alloc_table();
            if (!n) return nullptr;
            e = n | PTE_P | PTE_W | (user ? PTE_U : 0);
        } else if (e & PTE_PS) {
            return nullptr;
        } else if (user && !(e & PTE_U)) {
            e |= PTE_U;
        }
        t = table(e & PTE_ADDR);
    }
    return &t[(virt >> 12) & 511];
}

bool map_page(u64 pml4, u64 virt, u64 phys, u64 flags) {
    u64* pte = walk(pml4, virt, true, flags & PTE_U);
    if (!pte) return false;
    *pte = phys | nx(flags) | PTE_P;
    return true;
}

u64 unmap_page(u64 pml4, u64 virt) {
    u64* pte = walk(pml4, virt, false);
    if (!pte) return 0;
    u64 old = *pte;
    *pte = 0;
    return old;
}

u64 translate(u64 pml4, u64 virt) {
    u64* t = table(pml4);
    for (int level = 3; level >= 0; level--) {
        u64 e = t[(virt >> (12 + 9 * level)) & 511];
        if (!(e & PTE_P)) return 0;
        if (level == 0) return (e & PTE_ADDR) | (virt & 0xFFF);
        if (e & PTE_PS) {
            u64 mask = (1ull << (12 + 9 * level)) - 1;
            return (e & PTE_ADDR & ~mask) | (virt & mask);
        }
        t = table(e & PTE_ADDR);
    }
    return 0;
}

void* map_mmio(u64 phys, u64 size, u64 cache) {
    u64 base = nstd::align_down(phys, PAGE_SIZE);
    u64 end = nstd::align_up(phys + size, PAGE_SIZE);
    bool irq = g_kmap_lock.lock();
    u64 g = g_has_pge ? PTE_G : 0;
    for (u64 p = base; p < end; p += PAGE_SIZE) {
        u64* pte = walk(g_kernel_pml4, hhdm() + p, true, false);
        if (!pte) continue;  // already covered by a large page
        *pte = p | nx(PTE_P | PTE_W | PTE_NX | g) | cache;
        arch::invlpg(hhdm() + p);
    }
    g_kmap_lock.unlock(irq);
    return phys_to_virt(phys);
}

void* vmalloc(usize size, bool guard) {
    u64 pages = nstd::align_up(size, PAGE_SIZE) / PAGE_SIZE;
    bool irq = g_vm_lock.lock();
    // Reuse a cached area of identical geometry (avoids TLB shootdowns).
    for (usize i = 0; i < g_vm_free->size(); i++) {
        VmArea a = (*g_vm_free)[i];
        if (a.pages == pages && a.guard == guard) {
            g_vm_free->erase(i);
            g_vm_used->insert(a.base, a);
            g_vm_lock.unlock(irq);
            return reinterpret_cast<void*>(a.base);
        }
    }
    u64 base = g_vm_next + (guard ? PAGE_SIZE : 0);
    g_vm_next = base + pages * PAGE_SIZE;
    g_vm_lock.unlock(irq);
    u64 g = g_has_pge ? PTE_G : 0;
    for (u64 i = 0; i < pages; i++) {
        u64 p = pmm::alloc_page(true);
        if (!p) return nullptr;  // leaks partial area; extremely unlikely
        bool irq2 = g_kmap_lock.lock();
        bool ok = map_page(g_kernel_pml4, base + i * PAGE_SIZE, p, PTE_W | PTE_NX | g);
        g_kmap_lock.unlock(irq2);
        if (!ok) return nullptr;
    }
    irq = g_vm_lock.lock();
    g_vm_used->insert(base, VmArea{base, pages, guard});
    g_vm_lock.unlock(irq);
    return reinterpret_cast<void*>(base);
}

void vfree(void* p) {
    if (!p) return;
    bool irq = g_vm_lock.lock();
    VmArea* a = g_vm_used->find(reinterpret_cast<u64>(p));
    if (a) {
        VmArea copy = *a;
        g_vm_used->remove(copy.base);
        g_vm_free->push_back(copy);
    }
    g_vm_lock.unlock(irq);
}

void flush_tlb_local() { arch::write_cr3(arch::read_cr3()); }

}  // namespace paging
