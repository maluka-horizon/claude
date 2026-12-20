#pragma once
#include <kernel/boot.h>
#include <nstd/types.h>
#include <nstd/utility.h>

constexpr u64 PAGE_SIZE = 4096;
constexpr u64 PAGE_SHIFT = 12;
constexpr u32 PMM_MAX_ORDER = 10;  // largest block: 4 MiB

enum PageFlags : u16 {
    PG_FREE = 1 << 0,      // head of a free buddy block
    PG_RESERVED = 1 << 1,  // never allocatable
    PG_SLAB = 1 << 2,      // kernel heap slab page
    PG_LARGE = 1 << 3,     // head of a multi-page kmalloc block
    PG_USER = 1 << 4,      // user memory (anonymous or file)
    PG_CACHE = 1 << 5,     // page cache page owned by an inode
    PG_PT = 1 << 6,        // page table page
    PG_ZERO = 1 << 7,      // known to be zero-filled
};

struct Page {
    u32 refcount;
    u16 flags;
    u8 order;
    u8 slab_class;
    u32 slab_inuse;
    u32 reserved;
    void* freelist;
    u64 priv;
};
static_assert(sizeof(Page) == 32);

namespace pmm {
void init();
// Returns the physical address of a 2^order page block, or 0. refcount = 1.
u64 alloc_pages(u32 order, bool zero = false);
void free_pages(u64 phys, u32 order);
inline u64 alloc_page(bool zero = true) { return alloc_pages(0, zero); }
inline void free_page(u64 phys) { free_pages(phys, 0); }
Page* page_of(u64 phys);
// Reference counting for shared (COW, page cache) pages; frees at zero.
void get(u64 phys);
void put(u64 phys);
u32 refcount(u64 phys);
u64 total_pages();
u64 free_page_count();
u64 reserved_page_count();
// Gives bootloader-reclaimable memory back to the allocator.
void reclaim_bootloader_memory();
// Adds an arbitrary physical range (e.g. freed boot module) to the allocator.
void release_range(u64 base, u64 len);
// Turns a reserved page (boot module data) into an ordinary page with
// refcount 1, so that it is freed normally once its last user drops it.
bool adopt_reserved_page(u64 phys);
}  // namespace pmm

// Kernel heap.
void* kmalloc(usize size);
void* kzalloc(usize size);
void kfree(void* p);
void* krealloc(void* p, usize size);
usize kmalloc_usable_size(void* p);
struct HeapStats {
    u64 slab_bytes, large_bytes, allocs, frees;
};
HeapStats heap_stats();

namespace paging {
constexpr u64 PTE_P = 1ull << 0;
constexpr u64 PTE_W = 1ull << 1;
constexpr u64 PTE_U = 1ull << 2;
constexpr u64 PTE_PWT = 1ull << 3;
constexpr u64 PTE_PCD = 1ull << 4;
constexpr u64 PTE_A = 1ull << 5;
constexpr u64 PTE_D = 1ull << 6;
constexpr u64 PTE_PS = 1ull << 7;   // huge page (PD/PDPT level)
constexpr u64 PTE_PAT4K = 1ull << 7;
constexpr u64 PTE_G = 1ull << 8;
constexpr u64 PTE_COW = 1ull << 9;   // software: copy-on-write
constexpr u64 PTE_SOFT1 = 1ull << 10;
constexpr u64 PTE_SOFT2 = 1ull << 11;
constexpr u64 PTE_PAT2M = 1ull << 12;
constexpr u64 PTE_NX = 1ull << 63;
constexpr u64 PTE_ADDR = 0x000ffffffffff000ull;
// Cache attribute selectors (Limine PAT layout: 0=WB 1=WT 2=UC- 3=UC 4=WP 5=WC)
constexpr u64 CACHE_WB = 0;
constexpr u64 CACHE_UC = PTE_PCD | PTE_PWT;
constexpr u64 CACHE_WC_4K = PTE_PAT4K | PTE_PWT;

constexpr u64 USER_TOP = 0x0000800000000000ull;
constexpr u64 KERNEL_VMALLOC_BASE = 0xffffc00000000000ull;
constexpr u64 KERNEL_VMALLOC_SIZE = 0x0000010000000000ull;  // 1 TiB

void init();
void init_ap();  // load kernel CR3 on an AP
u64 kernel_pml4();
// Creates a PML4 sharing the kernel half; returns physical address.
u64 create_address_space();
// Frees user-half page-table pages (not mapped frames).
void destroy_address_space(u64 pml4);
// Walks to the 4K PTE for `virt`; allocates intermediate tables if `create`.
u64* walk(u64 pml4, u64 virt, bool create, bool user = true);
bool map_page(u64 pml4, u64 virt, u64 phys, u64 flags);
// Clears the PTE; returns old PTE value (0 if none).
u64 unmap_page(u64 pml4, u64 virt);
u64 translate(u64 pml4, u64 virt);  // physical address or 0
// Maps MMIO at hhdm+phys with uncached attributes; returns virtual address.
void* map_mmio(u64 phys, u64 size, u64 cache = CACHE_UC);
// Kernel virtual memory with guard pages (kernel stacks, large buffers).
void* vmalloc(usize size, bool guard = true);
void vfree(void* p);
void flush_tlb_local();
}  // namespace paging
