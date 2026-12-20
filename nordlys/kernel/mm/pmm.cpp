// Physical memory manager: buddy allocator over the boot memory map.
// Page descriptors are kept in per-section (128 MiB) arrays allocated at boot.
#include <kernel/boot.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/spinlock.h>

extern "C" void* memset(void*, int, size_t);

namespace pmm {

namespace {

constexpr u64 SECTION_SHIFT = 27;  // 128 MiB
constexpr u64 PAGES_PER_SECTION = 1ull << (SECTION_SHIFT - PAGE_SHIFT);
constexpr u64 MAX_PHYS_BITS = 40;  // 1 TiB supported
constexpr u64 NUM_SECTIONS = 1ull << (MAX_PHYS_BITS - SECTION_SHIFT);

Page* g_sections[NUM_SECTIONS];

struct FreeBlock {
    FreeBlock* next;
    FreeBlock* prev;
};
FreeBlock g_free_heads[PMM_MAX_ORDER + 1];
u64 g_free_count[PMM_MAX_ORDER + 1];
Spinlock g_lock("pmm");
u64 g_total = 0, g_free = 0, g_reserved = 0;

inline FreeBlock* block_of(u64 phys) { return phys_to_virt<FreeBlock>(phys); }
inline u64 phys_of(FreeBlock* b) { return virt_to_phys_hhdm(b); }

void list_init() {
    for (u32 o = 0; o <= PMM_MAX_ORDER; o++) g_free_heads[o].next = g_free_heads[o].prev = &g_free_heads[o];
}
void list_push(u32 order, u64 phys) {
    FreeBlock* b = block_of(phys);
    FreeBlock* h = &g_free_heads[order];
    b->next = h->next;
    b->prev = h;
    h->next->prev = b;
    h->next = b;
    g_free_count[order]++;
}
void list_remove(u32 order, u64 phys) {
    FreeBlock* b = block_of(phys);
    b->prev->next = b->next;
    b->next->prev = b->prev;
    g_free_count[order]--;
}
u64 list_pop(u32 order) {
    FreeBlock* h = &g_free_heads[order];
    if (h->next == h) return 0;
    u64 p = phys_of(h->next);
    list_remove(order, p);
    return p;
}

// Inserts a free block, merging with buddies.
void free_block_locked(u64 phys, u32 order) {
    while (order < PMM_MAX_ORDER) {
        u64 buddy = phys ^ (1ull << (order + PAGE_SHIFT));
        Page* bp = page_of(buddy);
        if (!bp || !(bp->flags & PG_FREE) || bp->order != order) break;
        list_remove(order, buddy);
        bp->flags &= (u16)~PG_FREE;
        phys = phys < buddy ? phys : buddy;
        order++;
    }
    Page* p = page_of(phys);
    p->flags = PG_FREE;
    p->order = (u8)order;
    p->refcount = 0;
    list_push(order, phys);
}

// Early bump allocator used only to allocate the section arrays.
u64 g_bump_base = 0, g_bump_end = 0;
u64 early_alloc(u64 size) {
    size = nstd::align_up(size, PAGE_SIZE);
    if (g_bump_base + size > g_bump_end) panic("pmm: early allocation of %llu bytes failed", size);
    u64 p = g_bump_base;
    g_bump_base += size;
    return p;
}

void ensure_sections(u64 base, u64 end) {
    for (u64 s = base >> SECTION_SHIFT; s <= ((end - 1) >> SECTION_SHIFT) && s < NUM_SECTIONS; s++) {
        if (g_sections[s]) continue;
        u64 bytes = PAGES_PER_SECTION * sizeof(Page);
        u64 p = early_alloc(bytes);
        Page* arr = phys_to_virt<Page>(p);
        memset(arr, 0, bytes);
        for (u64 i = 0; i < PAGES_PER_SECTION; i++) arr[i].flags = PG_RESERVED;
        g_sections[s] = arr;
    }
}

void add_free_range(u64 base, u64 end) {
    base = nstd::align_up(base, PAGE_SIZE);
    end = nstd::align_down(end, PAGE_SIZE);
    while (base < end) {
        u32 order = PMM_MAX_ORDER;
        while (order > 0 && ((base & ((1ull << (order + PAGE_SHIFT)) - 1)) || base + (1ull << (order + PAGE_SHIFT)) > end))
            order--;
        u64 n = 1ull << order;
        for (u64 i = 0; i < n; i++) {
            Page* p = page_of(base + i * PAGE_SIZE);
            p->flags = 0;
            p->refcount = 0;
        }
        free_block_locked(base, order);
        g_free += n;
        base += n * PAGE_SIZE;
    }
}

}  // namespace

Page* page_of(u64 phys) {
    u64 s = phys >> SECTION_SHIFT;
    if (s >= NUM_SECTIONS || !g_sections[s]) return nullptr;
    return &g_sections[s][(phys >> PAGE_SHIFT) & (PAGES_PER_SECTION - 1)];
}

void init() {
    list_init();
    // Pick the largest usable region for the early bump allocator.
    u64 best = 0, best_len = 0;
    u64 max_addr = 0;
    for (usize i = 0; i < g_boot.region_count; i++) {
        auto& r = g_boot.regions[i];
        if (r.type == MemType::Usable && r.length > best_len) {
            best = r.base;
            best_len = r.length;
        }
        if (r.type == MemType::Usable || r.type == MemType::BootloaderReclaimable ||
            r.type == MemType::KernelAndModules)
            max_addr = nstd::max(max_addr, r.base + r.length);
    }
    if (!best_len) panic("pmm: no usable memory");
    if (max_addr > (1ull << MAX_PHYS_BITS)) max_addr = 1ull << MAX_PHYS_BITS;
    g_bump_base = nstd::align_up(best, PAGE_SIZE);
    g_bump_end = best + best_len;

    for (usize i = 0; i < g_boot.region_count; i++) {
        auto& r = g_boot.regions[i];
        if (r.type == MemType::Usable || r.type == MemType::BootloaderReclaimable ||
            r.type == MemType::KernelAndModules) {
            if (r.base >= max_addr) continue;
            ensure_sections(r.base, nstd::min(r.base + r.length, max_addr));
            g_total += r.length / PAGE_SIZE;
        }
    }
    u64 bump_start = nstd::align_up(best, PAGE_SIZE);
    bool irq = g_lock.lock();
    for (usize i = 0; i < g_boot.region_count; i++) {
        auto& r = g_boot.regions[i];
        if (r.type != MemType::Usable) continue;
        u64 b = r.base, e = nstd::min(r.base + r.length, max_addr);
        if (b < 0x100000) b = 0x100000;  // keep low memory reserved
        if (b >= e) continue;
        // Exclude the range consumed by the early bump allocator.
        if (b < bump_start) add_free_range(b, nstd::min(e, bump_start));
        if (e > g_bump_base) add_free_range(nstd::max(b, g_bump_base), e);
    }
    g_lock.unlock(irq);
    g_reserved = g_total - g_free;
    LOGI("pmm", "%llu MiB managed, %llu MiB free", g_total * PAGE_SIZE >> 20, g_free * PAGE_SIZE >> 20);
}

void reclaim_bootloader_memory() {
    bool irq = g_lock.lock();
    u64 before = g_free;
    for (usize i = 0; i < g_boot.region_count; i++) {
        auto& r = g_boot.regions[i];
        if (r.type != MemType::BootloaderReclaimable) continue;
        u64 b = r.base < 0x100000 ? 0x100000 : r.base;
        if (b < r.base + r.length) add_free_range(b, r.base + r.length);
        r.type = MemType::Usable;
    }
    g_reserved -= (g_free - before);
    g_lock.unlock(irq);
    LOGI("pmm", "reclaimed %llu KiB of bootloader memory", (g_free - before) * 4);
}

void release_range(u64 base, u64 len) {
    bool irq = g_lock.lock();
    u64 before = g_free;
    add_free_range(base, base + len);
    g_reserved -= (g_free - before);
    g_lock.unlock(irq);
}

bool adopt_reserved_page(u64 phys) {
    Page* p = page_of(phys);
    if (!p || !(p->flags & PG_RESERVED)) return false;
    bool irq = g_lock.lock();
    p->flags = 0;
    p->refcount = 1;
    p->order = 0;
    g_reserved--;
    g_lock.unlock(irq);
    return true;
}

u64 alloc_pages(u32 order, bool zero) {
    if (order > PMM_MAX_ORDER) return 0;
    bool irq = g_lock.lock();
    u32 o = order;
    u64 phys = 0;
    for (; o <= PMM_MAX_ORDER; o++) {
        phys = list_pop(o);
        if (phys) break;
    }
    if (!phys) {
        g_lock.unlock(irq);
        return 0;
    }
    page_of(phys)->flags &= (u16)~PG_FREE;
    while (o > order) {
        o--;
        u64 buddy = phys + (1ull << (o + PAGE_SHIFT));
        Page* bp = page_of(buddy);
        bp->flags = PG_FREE;
        bp->order = (u8)o;
        bp->refcount = 0;
        list_push(o, buddy);
    }
    Page* p = page_of(phys);
    p->flags = 0;
    p->order = (u8)order;
    p->refcount = 1;
    p->slab_class = 0;
    p->slab_inuse = 0;
    p->freelist = nullptr;
    p->priv = 0;
    g_free -= 1ull << order;
    g_lock.unlock(irq);
    if (zero) memset(phys_to_virt(phys), 0, PAGE_SIZE << order);
    return phys;
}

void free_pages(u64 phys, u32 order) {
    if (!phys) return;
    Page* p = page_of(phys);
    if (!p || (p->flags & (PG_FREE | PG_RESERVED))) panic("pmm: bad free of %llx (flags %x)", phys, p ? p->flags : 0);
    bool irq = g_lock.lock();
    g_free += 1ull << order;
    free_block_locked(phys, order);
    g_lock.unlock(irq);
}

void get(u64 phys) {
    Page* p = page_of(phys);
    if (p) __atomic_add_fetch(&p->refcount, 1, __ATOMIC_RELAXED);
}

void put(u64 phys) {
    Page* p = page_of(phys);
    if (!p || (p->flags & PG_RESERVED)) return;
    u32 r = __atomic_sub_fetch(&p->refcount, 1, __ATOMIC_ACQ_REL);
    if (r == 0) {
        p->flags &= (u16)~(PG_USER | PG_CACHE | PG_ZERO);
        free_pages(phys, 0);
    } else if (r == 0xFFFFFFFFu) {
        panic("pmm: refcount underflow on %llx", phys);
    }
}

u32 refcount(u64 phys) {
    Page* p = page_of(phys);
    return p ? __atomic_load_n(&p->refcount, __ATOMIC_RELAXED) : 0;
}

u64 total_pages() { return g_total; }
u64 free_page_count() { return g_free; }
u64 reserved_page_count() { return g_reserved; }

}  // namespace pmm
