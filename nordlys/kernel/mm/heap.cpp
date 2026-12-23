// Kernel heap: slab caches for small objects (16..2048 bytes, one page per
// slab, descriptor stored in the Page struct) and buddy blocks for larger ones.
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/spinlock.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);

namespace {

constexpr u32 NUM_CLASSES = 8;  // 16 << class
struct SlabClass {
    u32 partial_head;  // pfn of first slab with free objects (0 = none)
    u32 empty_slabs;
    Spinlock lock{"slab"};
};
SlabClass g_classes[NUM_CLASSES];
HeapStats g_stats;

inline u64 pfn_phys(u32 pfn) { return (u64)pfn << PAGE_SHIFT; }
inline Page* pfn_page(u32 pfn) { return pmm::page_of(pfn_phys(pfn)); }
// Page links for slab lists: reserved = prev pfn, priv = next pfn.
void list_add(SlabClass& c, u32 pfn) {
    Page* p = pfn_page(pfn);
    p->reserved = 0;
    p->priv = c.partial_head;
    if (c.partial_head) pfn_page(c.partial_head)->reserved = pfn;
    c.partial_head = pfn;
}
void list_del(SlabClass& c, u32 pfn) {
    Page* p = pfn_page(pfn);
    u32 prev = p->reserved, next = (u32)p->priv;
    if (prev) pfn_page(prev)->priv = next;
    else c.partial_head = next;
    if (next) pfn_page(next)->reserved = prev;
    p->reserved = 0;
    p->priv = 0;
}

void* slab_alloc(u32 cls) {
    SlabClass& c = g_classes[cls];
    u32 osize = 16u << cls;
    bool irq = c.lock.lock();
    if (!c.partial_head) {
        c.lock.unlock(irq);
        u64 phys = pmm::alloc_page(false);
        if (!phys) return nullptr;
        Page* pg = pmm::page_of(phys);
        pg->flags = PG_SLAB;
        pg->slab_class = (u8)cls;
        pg->slab_inuse = 0;
        u8* base = phys_to_virt<u8>(phys);
        u32 n = PAGE_SIZE / osize;
        for (u32 i = 0; i < n; i++) *reinterpret_cast<void**>(base + i * osize) = i + 1 < n ? base + (i + 1) * osize : nullptr;
        pg->freelist = base;
        irq = c.lock.lock();
        list_add(c, (u32)(phys >> PAGE_SHIFT));
        c.empty_slabs++;
        g_stats.slab_bytes += PAGE_SIZE;
    }
    u32 pfn = c.partial_head;
    Page* pg = pfn_page(pfn);
    void* obj = pg->freelist;
    pg->freelist = *reinterpret_cast<void**>(obj);
    if (pg->slab_inuse++ == 0) c.empty_slabs--;
    if (!pg->freelist) list_del(c, pfn);
    g_stats.allocs++;
    c.lock.unlock(irq);
    return obj;
}

void slab_free(Page* pg, void* obj, u64 phys) {
    u32 cls = pg->slab_class;
    SlabClass& c = g_classes[cls];
    u32 osize = 16u << cls;
    u32 capacity = PAGE_SIZE / osize;
    u32 pfn = (u32)(phys >> PAGE_SHIFT);
    bool irq = c.lock.lock();
    if (pg->slab_inuse == 0) panic("kfree: double free of %p", obj);
    bool was_full = pg->slab_inuse == capacity;
    *reinterpret_cast<void**>(obj) = pg->freelist;
    pg->freelist = obj;
    pg->slab_inuse--;
    g_stats.frees++;
    if (was_full) list_add(c, pfn);
    bool release = false;
    if (pg->slab_inuse == 0) {
        c.empty_slabs++;
        if (c.empty_slabs > 2) {
            list_del(c, pfn);
            c.empty_slabs--;
            release = true;
            g_stats.slab_bytes -= PAGE_SIZE;
        }
    }
    c.lock.unlock(irq);
    if (release) {
        pg->flags = 0;
        pmm::free_page(phys);
    }
}

}  // namespace

void* kmalloc(usize size) {
    if (size <= 2048) {
        u32 cls = size <= 16 ? 0 : nstd::log2_ceil(size) - 4;
        return slab_alloc(cls);
    }
    u64 pages = nstd::align_up(size, PAGE_SIZE) / PAGE_SIZE;
    u32 order = nstd::log2_ceil(pages);
    u64 phys = pmm::alloc_pages(order, false);
    if (!phys) return nullptr;
    Page* pg = pmm::page_of(phys);
    pg->flags = PG_LARGE;
    pg->order = (u8)order;
    __atomic_add_fetch(&g_stats.large_bytes, PAGE_SIZE << order, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_stats.allocs, 1, __ATOMIC_RELAXED);
    return phys_to_virt(phys);
}

void* kzalloc(usize size) {
    void* p = kmalloc(size);
    if (p) memset(p, 0, size);
    return p;
}

usize kmalloc_usable_size(void* p) {
    if (!p) return 0;
    u64 phys = virt_to_phys_hhdm(p);
    Page* pg = pmm::page_of(phys & ~(PAGE_SIZE - 1));
    if (!pg) return 0;
    if (pg->flags & PG_SLAB) return 16u << pg->slab_class;
    if (pg->flags & PG_LARGE) return PAGE_SIZE << pg->order;
    return 0;
}

void kfree(void* p) {
    if (!p) return;
    u64 v = reinterpret_cast<u64>(p);
    if (v < hhdm() || v >= paging::KERNEL_VMALLOC_BASE) panic("kfree: pointer %p not from kmalloc", p);
    u64 phys = virt_to_phys_hhdm(p);
    u64 pphys = phys & ~(PAGE_SIZE - 1);
    Page* pg = pmm::page_of(pphys);
    if (!pg) panic("kfree: no page for %p", p);
    if (pg->flags & PG_SLAB) {
        slab_free(pg, p, pphys);
    } else if (pg->flags & PG_LARGE) {
        if (pphys != phys) panic("kfree: misaligned large free %p", p);
        u32 order = pg->order;
        pg->flags = 0;
        __atomic_sub_fetch(&g_stats.large_bytes, PAGE_SIZE << order, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_stats.frees, 1, __ATOMIC_RELAXED);
        pmm::free_pages(phys, order);
    } else {
        panic("kfree: %p is not a heap pointer (flags %x)", p, pg->flags);
    }
}

void* krealloc(void* p, usize size) {
    if (!p) return kmalloc(size);
    usize old = kmalloc_usable_size(p);
    if (size <= old) return p;
    void* n = kmalloc(size);
    if (!n) return nullptr;
    memcpy(n, p, old);
    kfree(p);
    return n;
}

HeapStats heap_stats() { return g_stats; }

void* operator new(size_t n) { return kmalloc(n); }
void* operator new[](size_t n) { return kmalloc(n); }
void operator delete(void* p) noexcept { kfree(p); }
void operator delete[](void* p) noexcept { kfree(p); }
void operator delete(void* p, size_t) noexcept { kfree(p); }
void operator delete[](void* p, size_t) noexcept { kfree(p); }

extern "C" void __cxa_pure_virtual() { panic("pure virtual call"); }
extern "C" int __cxa_atexit(void (*)(void*), void*, void*) { return 0; }
void* __dso_handle = nullptr;
