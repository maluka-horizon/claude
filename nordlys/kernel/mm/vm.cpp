// User address spaces: VMAs, demand paging, copy-on-write, page fault
// handling, TLB shootdown and user memory access.
#include <kernel/apic.h>
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/smp.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>

extern "C" u64 __copy_user(void* dst, const void* src, u64 n);
extern "C" u64 __clear_user(void* dst, u64 n);
extern "C" i64 __strncpy_user(char* dst, const char* src, u64 cap);
extern "C" void* memcpy(void*, const void*, size_t);
extern "C" void* memset(void*, int, size_t);

File* shmem_file_create(u64 size);  // tmpfs.cpp

using namespace paging;

namespace {

constexpr u64 PTE_NOREF = PTE_SOFT1;     // device page: no struct Page refcount
constexpr u64 PTE_PROTNONE = PTE_SOFT2;  // page kept but made inaccessible (PROT_NONE)
constexpr u64 PTE_CACHE_BITS = PTE_PWT | PTE_PCD | PTE_PAT4K;
constexpr u64 STACK_GUARD_GAP = 256 * PAGE_SIZE;

inline u64* table(u64 phys) { return phys_to_virt<u64>(phys); }
inline bool pte_has_page(u64 e) { return (e & PTE_P) || (e & PTE_PROTNONE); }

u64 prot_to_vflags(u32 prot) {
    u32 f = 0;
    if (prot & PROT_READ) f |= VMA_READ;
    if (prot & PROT_WRITE) f |= VMA_WRITE;
    if (prot & PROT_EXEC) f |= VMA_EXEC | VMA_READ;
    return f;
}

u64 pte_perm(u32 vflags, bool writable) {
    u64 f = PTE_P | PTE_U;
    if (writable) f |= PTE_W;
    if (!(vflags & VMA_EXEC)) f |= PTE_NX;
    return f;
}

// Calls fn(va, pte*) for every non-zero PTE in [start, end), skipping
// missing page tables.
template <class F> void walk_range(u64 pml4, u64 start, u64 end, F fn) {
    u64* t4 = table(pml4);
    u64 va = start;
    while (va < end) {
        u64 e4 = t4[(va >> 39) & 511];
        if (!(e4 & PTE_P)) {
            va = (va & ~((1ull << 39) - 1)) + (1ull << 39);
            continue;
        }
        u64 e3 = table(e4 & PTE_ADDR)[(va >> 30) & 511];
        if (!(e3 & PTE_P)) {
            va = (va & ~((1ull << 30) - 1)) + (1ull << 30);
            continue;
        }
        u64 e2 = table(e3 & PTE_ADDR)[(va >> 21) & 511];
        u64 next2m = (va & ~((1ull << 21) - 1)) + (1ull << 21);
        if (!(e2 & PTE_P)) {
            va = next2m;
            continue;
        }
        u64* t1 = table(e2 & PTE_ADDR);
        u64 lim = next2m < end ? next2m : end;
        for (; va < lim; va += PAGE_SIZE) {
            u64* pte = &t1[(va >> 12) & 511];
            if (*pte) fn(va, pte);
        }
    }
}

// ---- TLB shootdown ---------------------------------------------------------------

struct TlbRequest {
    u64 start, end;
    volatile u32 pending;
};
TlbRequest g_tlb_req;
Spinlock g_tlb_lock("tlb");

void flush_local(u64 start, u64 end) {
    if (end - start > 32 * PAGE_SIZE) {
        if (start >= USER_TOP) {
            u64 cr4 = arch::read_cr4();
            arch::write_cr4(cr4 & ~(1ull << 7));  // toggling PGE flushes global entries too
            arch::write_cr4(cr4);
        } else {
            arch::write_cr3(arch::read_cr3());
        }
        return;
    }
    for (u64 va = start; va < end; va += PAGE_SIZE) arch::invlpg(va);
}

void tlb_ipi(TrapFrame*, void*) { tlb_handle_ipi(); }

struct ExEntry {
    u64 insn, fixup;
};

}  // namespace

extern "C" ExEntry __ex_table_start[], __ex_table_end[];

void tlb_handle_ipi() {
    flush_local(g_tlb_req.start, g_tlb_req.end);
    __atomic_sub_fetch(&g_tlb_req.pending, 1, __ATOMIC_RELEASE);
}

void tlb_shootdown(AddressSpace* mm, u64 start, u64 end) {
    static bool handler_installed = false;
    if (!handler_installed) {
        irq::set_handler(VEC_TLB, tlb_ipi);
        handler_installed = true;
    }
    Cpu* self = this_cpu();
    if (!mm || self->active_mm == mm) flush_local(start, end);
    if (g_cpu_count <= 1) return;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    u64 mask;
    if (mm) mask = __atomic_load_n(&mm->cpu_mask, __ATOMIC_SEQ_CST);
    else {
        mask = 0;
        for (u32 i = 0; i < g_cpu_count; i++)
            if (g_cpus[i].online) mask |= 1ull << i;
    }
    mask &= ~(1ull << self->id);
    if (!mask) return;
    // Spin with interrupts enabled so that we keep answering other CPUs'
    // shootdown requests while waiting for the lock.
    bool irq_on = arch::irqs_enabled();
    if (!irq_on) {
        // Cannot wait for other CPUs with interrupts off (deadlock risk):
        // only reachable from early or buggy paths.
        panic("tlb_shootdown with interrupts disabled");
    }
    while (!g_tlb_lock.try_lock_raw()) arch::pause();
    g_tlb_req.start = start;
    g_tlb_req.end = end;
    __atomic_store_n(&g_tlb_req.pending, (u32)__builtin_popcountll(mask), __ATOMIC_RELEASE);
    for (u32 i = 0; i < g_cpu_count; i++)
        if (mask & (1ull << i)) apic::send_ipi(g_cpus[i].lapic_id, VEC_TLB);
    while (__atomic_load_n(&g_tlb_req.pending, __ATOMIC_ACQUIRE)) arch::pause();
    g_tlb_lock.raw_unlock();
}

// ---- AddressSpace ----------------------------------------------------------------

nstd::RefPtr<AddressSpace> AddressSpace::create() {
    auto* as = new AddressSpace();
    if (!as) return nullptr;
    as->pml4 = paging::create_address_space();
    if (!as->pml4) {
        delete as;
        return nullptr;
    }
    return nstd::RefPtr<AddressSpace>::adopt(as);
}

AddressSpace::~AddressSpace() {
    // A sibling thread that has already left exit_thread() (or was reaped by
    // execve's de_thread) may still be switching away on another CPU with this
    // address space loaded; it clears its bit in switch_to() without needing
    // any lock held here. Wait for that before tearing the page tables down.
    KASSERT(!(__atomic_load_n(&cpu_mask, __ATOMIC_ACQUIRE) & (1ull << this_cpu()->id)));
    for (u64 spins = 0; __atomic_load_n(&cpu_mask, __ATOMIC_ACQUIRE); spins++) {
        if (spins == (1ull << 31)) panic("address space %p still active on CPUs %llx", this, (unsigned long long)cpu_mask);
        arch::pause();
    }
    clear_all();
    if (pml4) paging::destroy_address_space(pml4);
}

Vma* AddressSpace::find_vma(u64 addr) {
    usize lo = 0, hi = vmas.size();
    while (lo < hi) {
        usize mid = (lo + hi) / 2;
        if (vmas[mid].end <= addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < vmas.size() && vmas[lo].start <= addr) return &vmas[lo];
    return nullptr;
}

namespace {
usize first_ending_after(nstd::Vector<Vma>& v, u64 addr) {
    usize lo = 0, hi = v.size();
    while (lo < hi) {
        usize mid = (lo + hi) / 2;
        if (v[mid].end <= addr) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

bool range_free(nstd::Vector<Vma>& v, u64 start, u64 end) {
    usize i = first_ending_after(v, start);
    return i >= v.size() || v[i].start >= end;
}

bool can_merge(const Vma& a, const Vma& b) {
    return a.end == b.start && !a.file && !b.file && a.flags == b.flags && a.kind == b.kind &&
           a.kind != VmaKind::Stack;
}
}  // namespace

void AddressSpace::split_at(u64 addr) {
    usize i = first_ending_after(vmas, addr);
    if (i >= vmas.size()) return;
    Vma& v = vmas[i];
    if (v.start >= addr || v.end <= addr) return;
    Vma tail = v;
    tail.start = addr;
    if (tail.file) tail.offset = v.offset + (addr - v.start);
    v.end = addr;
    vmas.insert(i + 1, nstd::move(tail));
}

u64 AddressSpace::virtual_size() const {
    u64 s = 0;
    for (usize i = 0; i < vmas.size(); i++) s += vmas[i].end - vmas[i].start;
    return s;
}

u64 AddressSpace::find_free(u64 len, u64, bool topdown, u64 limit) {
    u64 top = limit < mmap_top ? limit : mmap_top;
    if (top > user_limit) top = user_limit;
    u64 bottom = MMAP_MIN_ADDR;
    if (topdown) {
        u64 hi = top;
        for (isize i = (isize)vmas.size() - 1; i >= 0; i--) {
            const Vma& v = vmas[i];
            if (v.start >= hi) continue;
            if (v.end <= hi && hi - v.end >= len && hi - len >= bottom) return hi - len;
            hi = v.start;
        }
        if (hi >= bottom + len) return hi - len;
        return 0;
    }
    u64 lo = 0x40000000;  // bottom-up allocations start at 1 GiB
    for (usize i = 0; i < vmas.size(); i++) {
        const Vma& v = vmas[i];
        if (v.end <= lo) continue;
        if (v.start >= lo + len && lo + len <= top) return lo;
        lo = v.end;
    }
    return lo + len <= top ? lo : 0;
}

// Clears PTEs in [start, end) and releases the pages after the TLB flush.
void AddressSpace::unmap_pages(u64 start, u64 end) {
    constexpr usize BATCH = 256;
    u64 pages[BATCH];
    usize n = 0;
    u64 batch_start = start;
    auto flush = [&](u64 upto) {
        if (cpu_mask) tlb_shootdown(this, batch_start, upto);
        for (usize i = 0; i < n; i++) pmm::put(pages[i]);
        n = 0;
        batch_start = upto;
    };
    walk_range(pml4, start, end, [&](u64 va, u64* pte) {
        u64 e = *pte;
        *pte = 0;
        if (!pte_has_page(e)) return;
        if (rss_pages) rss_pages--;
        if (e & PTE_NOREF) return;
        pages[n++] = e & PTE_ADDR;
        if (n == BATCH) flush(va + PAGE_SIZE);
    });
    flush(end);
}

i64 AddressSpace::unmap_locked(u64 addr, u64 len) {
    if (addr & (PAGE_SIZE - 1)) return -err::EINVAL;
    len = nstd::align_up(len, PAGE_SIZE);
    u64 end = addr + len;
    if (!len || end < addr || end > USER_TOP) return -err::EINVAL;
    split_at(addr);
    split_at(end);
    usize i = first_ending_after(vmas, addr);
    usize j = i;
    while (j < vmas.size() && vmas[j].start < end) j++;
    if (j > i) {
        unmap_pages(vmas[i].start, vmas[j - 1].end);
        for (usize k = j; k > i; k--) vmas.erase(k - 1);
    }
    return 0;
}

i64 AddressSpace::unmap(u64 addr, u64 len) {
    MutexGuard g(lock);
    return unmap_locked(addr, len);
}

i64 AddressSpace::map(u64 addr, u64 len, u32 prot, u32 flags, File* file, u64 offset, VmaKind kind) {
    if (!len) return -err::EINVAL;
    u64 alen = nstd::align_up(len, PAGE_SIZE);
    if (alen < len || alen > user_limit) return -err::ENOMEM;
    if (offset & (PAGE_SIZE - 1)) return -err::EINVAL;
    bool shared = (flags & 0x3) == MAP_SHARED || (flags & 0x3) == 0x3;  // MAP_SHARED_VALIDATE = 3
    nstd::RefPtr<File> backing(file);
    if (!file && shared) {
        // Shared anonymous memory is backed by an unlinked tmpfs file.
        File* f = shmem_file_create(alen);
        if (!f) return -err::ENOMEM;
        backing = nstd::RefPtr<File>::adopt(f);
        offset = 0;
    }
    MutexGuard g(lock);
    if (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) {
        if (addr & (PAGE_SIZE - 1)) return -err::EINVAL;
        if (addr + alen > user_limit || addr + alen < addr) return -err::ENOMEM;
        // Program images placed by the kernel's loaders may start low (a.out
        // text lives at 0 or 0x1000); user mappings may not.
        if (addr < MMAP_MIN_ADDR && kind != VmaKind::Image) return -err::EPERM;
        if (flags & MAP_FIXED_NOREPLACE) {
            if (!range_free(vmas, addr, addr + alen)) return -err::EEXIST;
        } else {
            unmap_locked(addr, alen);
        }
    } else {
        u64 hint = nstd::align_down(addr, PAGE_SIZE);
        if (hint >= MMAP_MIN_ADDR && hint + alen <= user_limit && hint + alen > hint &&
            range_free(vmas, hint, hint + alen) && !(flags & MAP_32BIT)) {
            addr = hint;
        } else {
            u64 limit = (flags & MAP_32BIT) ? 0x80000000ull : user_limit;
            addr = find_free(alen, 0, true, limit);
            if (!addr) return -err::ENOMEM;
        }
    }
    Vma v;
    v.start = addr;
    v.end = addr + alen;
    v.flags = (u32)prot_to_vflags(prot);
    if (shared) v.flags |= VMA_SHARED;
    if (!backing) v.flags |= VMA_ANON;
    if (flags & MAP_GROWSDOWN) v.flags |= VMA_GROWSDOWN;
    v.kind = kind;
    v.file = backing;
    v.offset = offset;
    usize i = first_ending_after(vmas, addr);
    // Merge with an adjacent compatible anonymous mapping.
    if (i > 0 && can_merge(vmas[i - 1], v)) {
        vmas[i - 1].end = v.end;
        if (i < vmas.size() && can_merge(vmas[i - 1], vmas[i])) {
            vmas[i - 1].end = vmas[i].end;
            vmas.erase(i);
        }
    } else if (i < vmas.size() && can_merge(v, vmas[i])) {
        vmas[i].start = v.start;
    } else {
        vmas.insert(i, nstd::move(v));
    }
    if (flags & MAP_POPULATE) {
        for (u64 va = addr; va < addr + alen; va += PAGE_SIZE) {
            Vma* pv = find_vma(va);
            int code;
            if (pv) fault_locked(pv, va, (prot & PROT_WRITE) != 0, &code);
        }
    }
    return (i64)addr;
}

i64 AddressSpace::protect(u64 addr, u64 len, u32 prot) {
    if (addr & (PAGE_SIZE - 1)) return -err::EINVAL;
    len = nstd::align_up(len, PAGE_SIZE);
    u64 end = addr + len;
    if (end < addr || end > USER_TOP) return -err::ENOMEM;
    if (!len) return 0;
    MutexGuard g(lock);
    // The whole range must be mapped.
    u64 cur = addr;
    for (usize i = first_ending_after(vmas, addr); i < vmas.size() && vmas[i].start < end; i++) {
        if (vmas[i].start > cur) return -err::ENOMEM;
        if ((vmas[i].flags & VMA_SHARED) && (prot & PROT_WRITE) && vmas[i].file && !vmas[i].file->writable())
            return -err::EACCES;
        cur = vmas[i].end;
    }
    if (cur < end) return -err::ENOMEM;
    split_at(addr);
    split_at(end);
    u32 nf = (u32)prot_to_vflags(prot);
    for (usize i = first_ending_after(vmas, addr); i < vmas.size() && vmas[i].start < end; i++) {
        Vma& v = vmas[i];
        v.flags = (v.flags & ~(VMA_READ | VMA_WRITE | VMA_EXEC)) | nf;
        bool shared = v.flags & VMA_SHARED;
        walk_range(pml4, v.start, v.end, [&](u64, u64* pte) {
            u64 e = *pte;
            if (!pte_has_page(e)) return;
            u64 keep = e & (PTE_ADDR | PTE_NOREF | PTE_CACHE_BITS | PTE_A | PTE_D);
            if (!(nf & (VMA_READ | VMA_WRITE | VMA_EXEC))) {
                *pte = keep | PTE_PROTNONE;
                return;
            }
            bool w = false;
            if (nf & VMA_WRITE) {
                if (shared) w = true;
                else if (!(e & PTE_NOREF)) {
                    u64 p = e & PTE_ADDR;
                    Page* pg = pmm::page_of(p);
                    w = pg && !(pg->flags & PG_CACHE) && pmm::refcount(p) == 1;
                }
            }
            *pte = keep | pte_perm(v.flags, w);
        });
    }
    // Merge neighbours that became identical.
    for (usize i = first_ending_after(vmas, addr ? addr - 1 : 0); i + 1 < vmas.size() && vmas[i].start <= end;) {
        if (can_merge(vmas[i], vmas[i + 1])) {
            vmas[i].end = vmas[i + 1].end;
            vmas.erase(i + 1);
        } else {
            i++;
        }
    }
    if (cpu_mask) tlb_shootdown(this, addr, end);
    return 0;
}

i64 AddressSpace::remap(u64 old_addr, u64 old_len, u64 new_len, u32 flags, u64 new_addr) {
    constexpr u32 MREMAP_MAYMOVE = 1, MREMAP_FIXED = 2;
    if (old_addr & (PAGE_SIZE - 1)) return -err::EINVAL;
    old_len = nstd::align_up(old_len, PAGE_SIZE);
    new_len = nstd::align_up(new_len, PAGE_SIZE);
    if (!new_len) return -err::EINVAL;
    if ((flags & MREMAP_FIXED) && !(flags & MREMAP_MAYMOVE)) return -err::EINVAL;
    MutexGuard g(lock);
    Vma* v = find_vma(old_addr);
    if (!v || old_addr + old_len > v->end) return -err::EFAULT;
    if (!(flags & MREMAP_FIXED)) {
        if (new_len <= old_len) {
            if (new_len < old_len) unmap_locked(old_addr + new_len, old_len - new_len);
            return (i64)old_addr;
        }
        // Grow in place if the following range is free.
        if (old_addr + old_len == v->end && old_addr + new_len <= user_limit &&
            range_free(vmas, v->end, old_addr + new_len)) {
            v->end = old_addr + new_len;
            return (i64)old_addr;
        }
        if (!(flags & MREMAP_MAYMOVE)) return -err::ENOMEM;
        new_addr = find_free(new_len, 0, true, user_limit);
        if (!new_addr) return -err::ENOMEM;
    } else {
        if (new_addr & (PAGE_SIZE - 1)) return -err::EINVAL;
        if (new_addr + new_len > user_limit) return -err::EINVAL;
        if (new_addr < old_addr + old_len && old_addr < new_addr + new_len) return -err::EINVAL;
        unmap_locked(new_addr, new_len);
        v = find_vma(old_addr);
        if (!v) return -err::EFAULT;
    }
    // Move: carve out [old_addr, old_addr+old_len) as its own VMA.
    split_at(old_addr);
    split_at(old_addr + old_len);
    v = find_vma(old_addr);
    Vma moved = *v;
    u64 move_len = old_len < new_len ? old_len : new_len;
    // Move the page table entries.
    walk_range(pml4, old_addr, old_addr + move_len, [&](u64 va, u64* pte) {
        u64 e = *pte;
        *pte = 0;
        u64* np = walk(pml4, new_addr + (va - old_addr), true, true);
        if (np) *np = e;
        else if (pte_has_page(e) && !(e & PTE_NOREF)) pmm::put(e & PTE_ADDR);
    });
    if (cpu_mask) tlb_shootdown(this, old_addr, old_addr + move_len);
    // Drop the remainder of the old range (if shrinking while moving).
    usize idx = first_ending_after(vmas, old_addr);
    if (old_len > move_len) unmap_pages(old_addr + move_len, old_addr + old_len);
    vmas.erase(idx);
    moved.start = new_addr;
    moved.end = new_addr + new_len;
    usize i = first_ending_after(vmas, new_addr);
    vmas.insert(i, nstd::move(moved));
    return (i64)new_addr;
}

i64 AddressSpace::set_brk(u64 nb) {
    MutexGuard g(lock);
    if (nb < brk_start) return (i64)brk_end;
    u64 old_top = nstd::align_up(brk_end, PAGE_SIZE);
    u64 new_top = nstd::align_up(nb, PAGE_SIZE);
    if (new_top > old_top) {
        if (new_top > user_limit || !range_free(vmas, old_top, new_top + STACK_GUARD_GAP / 16))
            return (i64)brk_end;
        Vma v;
        v.start = old_top;
        v.end = new_top;
        v.flags = VMA_READ | VMA_WRITE | VMA_ANON;
        v.kind = VmaKind::Heap;
        usize i = first_ending_after(vmas, old_top);
        if (i > 0 && can_merge(vmas[i - 1], v)) vmas[i - 1].end = new_top;
        else vmas.insert(i, nstd::move(v));
    } else if (new_top < old_top) {
        unmap_locked(new_top, old_top - new_top);
    }
    brk_end = nb;
    return (i64)brk_end;
}

i64 AddressSpace::advise_dontneed(u64 addr, u64 len) {
    if (addr & (PAGE_SIZE - 1)) return -err::EINVAL;
    len = nstd::align_up(len, PAGE_SIZE);
    MutexGuard g(lock);
    for (usize i = first_ending_after(vmas, addr); i < vmas.size() && vmas[i].start < addr + len; i++) {
        Vma& v = vmas[i];
        if (v.flags & VMA_SHARED) continue;
        u64 s = v.start > addr ? v.start : addr;
        u64 e = v.end < addr + len ? v.end : addr + len;
        unmap_pages(s, e);
    }
    return 0;
}

int AddressSpace::fault_locked(Vma* v, u64 addr, bool write, int* code) {
    u64 page = nstd::align_down(addr, PAGE_SIZE);
    u32 f = v->flags;
    if ((write && !(f & VMA_WRITE)) || !(f & (VMA_READ | VMA_WRITE | VMA_EXEC))) {
        *code = sig::SEGV_ACCERR;
        return sig::SIGSEGV;
    }
    u64* pte = walk(pml4, page, true, true);
    if (!pte) return sig::SIGKILL;
    u64 e = *pte;
    if (e & PTE_PROTNONE) {  // permissions were restored without touching this PTE
        e = (e & ~PTE_PROTNONE) | PTE_P | PTE_U;
        *pte = e;
    }
    if (!(e & PTE_P)) {
        if (!v->file) {
            u64 p = pmm::alloc_page(true);
            if (!p) return sig::SIGKILL;
            pmm::page_of(p)->flags |= PG_USER;
            *pte = p | pte_perm(f, (f & VMA_WRITE) != 0);
            rss_pages++;
            return 0;
        }
        u64 index = (page - v->start + v->offset) / PAGE_SIZE;
        PageRef ref;
        i64 r = v->file->fault_page(index, &ref);
        if (r < 0) {
            if (r == -err::ENOMEM) return sig::SIGKILL;
            *code = sig::BUS_ADRERR;
            return sig::SIGBUS;
        }
        if (f & VMA_SHARED) {
            *pte = ref.phys | ref.pte_flags | pte_perm(f, (f & VMA_WRITE) != 0) | (ref.noref ? PTE_NOREF : 0);
        } else if (write) {
            u64 np = pmm::alloc_page(false);
            if (!np) {
                if (!ref.noref) pmm::put(ref.phys);
                return sig::SIGKILL;
            }
            memcpy(phys_to_virt(np), phys_to_virt(ref.phys), PAGE_SIZE);
            if (!ref.noref) pmm::put(ref.phys);
            pmm::page_of(np)->flags |= PG_USER;
            *pte = np | pte_perm(f, true);
        } else {
            *pte = ref.phys | ref.pte_flags | pte_perm(f, false) | (ref.noref ? PTE_NOREF : 0);
        }
        rss_pages++;
        return 0;
    }
    if (write && !(e & PTE_W)) {
        if (f & VMA_SHARED) {
            *pte = e | PTE_W;
            arch::invlpg(page);
            return 0;
        }
        u64 p = e & PTE_ADDR;
        Page* pg = (e & PTE_NOREF) ? nullptr : pmm::page_of(p);
        if (pg && !(pg->flags & PG_CACHE) && pmm::refcount(p) == 1) {
            *pte = e | PTE_W;
            arch::invlpg(page);
            return 0;
        }
        u64 np = pmm::alloc_page(false);
        if (!np) return sig::SIGKILL;
        memcpy(phys_to_virt(np), phys_to_virt(p), PAGE_SIZE);
        pmm::page_of(np)->flags |= PG_USER;
        *pte = np | pte_perm(f, true);
        if (cpu_mask) tlb_shootdown(this, page, page + PAGE_SIZE);
        if (!(e & PTE_NOREF)) pmm::put(p);
        return 0;
    }
    // Spurious fault (stale TLB entry or a racing thread fixed it already).
    if ((f & VMA_EXEC) && (e & PTE_NX)) *pte = e & ~PTE_NX;
    arch::invlpg(page);
    return 0;
}

int AddressSpace::handle_fault(u64 addr, bool write, bool exec, int* code) {
    MutexGuard g(lock);
    u64 page = nstd::align_down(addr, PAGE_SIZE);
    Vma* v = find_vma(addr);
    if (!v) {
        // Grow a stack VMA downwards.
        usize i = first_ending_after(vmas, addr);
        if (i < vmas.size() && (vmas[i].flags & VMA_GROWSDOWN) && vmas[i].start - page <= (64ull << 20) &&
            (i == 0 || vmas[i - 1].end + STACK_GUARD_GAP <= page)) {
            vmas[i].start = page;
            v = &vmas[i];
        } else {
            *code = sig::SEGV_MAPERR;
            return sig::SIGSEGV;
        }
    }
    if (exec && !(v->flags & VMA_EXEC)) {
        *code = sig::SEGV_ACCERR;
        return sig::SIGSEGV;
    }
    return fault_locked(v, addr, write, code);
}

bool AddressSpace::populate(u64 addr, u64 len, bool write) {
    MutexGuard g(lock);
    for (u64 va = nstd::align_down(addr, PAGE_SIZE); va < addr + len; va += PAGE_SIZE) {
        Vma* v = find_vma(va);
        if (!v) return false;
        u64* pte = walk(pml4, va, false, true);
        if (pte && (*pte & PTE_P) && (!write || (*pte & PTE_W))) continue;
        int code;
        if (fault_locked(v, va, write, &code)) return false;
    }
    return true;
}

nstd::RefPtr<AddressSpace> AddressSpace::fork() {
    auto child = create();
    if (!child) return nullptr;
    MutexGuard g(lock);
    child->brk_start = brk_start;
    child->brk_end = brk_end;
    child->mmap_top = mmap_top;
    child->user_limit = user_limit;
    child->stack_top = stack_top;
    child->arg_start = arg_start;
    child->arg_end = arg_end;
    child->env_start = env_start;
    child->env_end = env_end;
    bool ok = true;
    for (usize i = 0; i < vmas.size(); i++) {
        const Vma& v = vmas[i];
        child->vmas.push_back(v);
        bool cow = !(v.flags & VMA_SHARED);
        walk_range(pml4, v.start, v.end, [&](u64 va, u64* pte) {
            u64 e = *pte;
            if (!pte_has_page(e) || !ok) return;
            if (cow && (e & PTE_W)) {
                e &= ~PTE_W;
                *pte = e;
            }
            u64* cpte = walk(child->pml4, va, true, true);
            if (!cpte) {
                ok = false;
                return;
            }
            *cpte = e;
            if (!(e & PTE_NOREF)) pmm::get(e & PTE_ADDR);
            child->rss_pages++;
        });
    }
    if (cpu_mask) tlb_shootdown(this, 0, USER_TOP);
    if (!ok) return nullptr;
    return child;
}

void AddressSpace::activate() {
    bool irq = arch::irq_save();
    Cpu* c = this_cpu();
    auto* old = static_cast<AddressSpace*>(c->active_mm);
    if (old != this) {
        if (old) __atomic_and_fetch(&old->cpu_mask, ~(1ull << c->id), __ATOMIC_SEQ_CST);
        __atomic_or_fetch(&cpu_mask, 1ull << c->id, __ATOMIC_SEQ_CST);
        c->active_mm = this;
        arch::write_cr3(pml4);
    }
    arch::irq_restore(irq);
}

void vm_switch_to_kernel() {
    bool irq = arch::irq_save();
    Cpu* c = this_cpu();
    auto* old = static_cast<AddressSpace*>(c->active_mm);
    if (old) {
        arch::write_cr3(paging::kernel_pml4());
        __atomic_and_fetch(&old->cpu_mask, ~(1ull << c->id), __ATOMIC_SEQ_CST);
        c->active_mm = nullptr;
    }
    arch::irq_restore(irq);
}

void AddressSpace::clear_all() {
    for (usize i = 0; i < vmas.size(); i++) {
        walk_range(pml4, vmas[i].start, vmas[i].end, [&](u64, u64* pte) {
            u64 e = *pte;
            *pte = 0;
            if (pte_has_page(e) && !(e & PTE_NOREF)) pmm::put(e & PTE_ADDR);
        });
    }
    vmas.clear();
    rss_pages = 0;
}

// ---- page faults -----------------------------------------------------------------

static bool fixup_exception(TrapFrame* f) {
    for (ExEntry* e = __ex_table_start; e < __ex_table_end; e++) {
        if (e->insn == f->rip) {
            f->rip = e->fixup;
            return true;
        }
    }
    return false;
}

bool handle_page_fault(TrapFrame* f, u64 addr) {
    bool user = f->from_user();
    bool write = f->error & 2;
    bool exec = f->error & 16;
    if (f->error & 8) return false;  // reserved bit set: page table corruption
    Thread* t = g_percpu_ready ? current_thread() : nullptr;
    if (addr < USER_TOP && t && !t->kernel_thread && t->process && t->process->mm) {
        if (!user && exec) return false;  // SMEP violation: kernel bug
        if (!user && !arch::irqs_enabled()) return fixup_exception(f);
        int code = 0;
        int s = t->process->mm->handle_fault(addr, write, exec, &code);
        if (s == 0) {
            t->process->minflt++;
            return true;
        }
        if (!user) return fixup_exception(f);
        sig::force_fault(s, code, addr);
        return true;
    }
    if (!user) return fixup_exception(f);
    sig::force_fault(sig::SIGSEGV, sig::SEGV_MAPERR, addr);
    return true;
}

// ---- user memory access ----------------------------------------------------------

bool user_range_ok(u64 addr, u64 len) {
    if (addr + len < addr) return false;
    if (addr + len <= USER_TOP) return true;
    // The i386 compat layer may hand a kernel bounce buffer to an x86-64 handler.
    Thread* t = g_percpu_ready ? current_thread() : nullptr;
    return t && t->kwin_hi && addr >= t->kwin_lo && addr + len <= t->kwin_hi;
}

bool copy_from_user(void* dst, const void* usrc, usize n) {
    if (!n) return true;
    if (!user_range_ok(reinterpret_cast<u64>(usrc), n)) return false;
    return __copy_user(dst, usrc, n) == 0;
}

bool copy_to_user(void* udst, const void* src, usize n) {
    if (!n) return true;
    if (!user_range_ok(reinterpret_cast<u64>(udst), n)) return false;
    return __copy_user(udst, src, n) == 0;
}

bool clear_user(void* udst, usize n) {
    if (!n) return true;
    if (!user_range_ok(reinterpret_cast<u64>(udst), n)) return false;
    return __clear_user(udst, n) == 0;
}

i64 strncpy_from_user(char* dst, const char* usrc, usize cap) {
    u64 a = reinterpret_cast<u64>(usrc);
    if (a >= USER_TOP) return -err::EFAULT;
    if (!cap) return -err::ENAMETOOLONG;
    u64 lim = USER_TOP - a;
    u64 c = cap < lim ? cap : lim;
    i64 r = __strncpy_user(dst, usrc, c);
    if (r < 0) return -err::EFAULT;
    if ((u64)r == c) {
        if (c < cap) return -err::EFAULT;  // ran into the end of user space
        dst[cap - 1] = 0;
        return -err::ENAMETOOLONG;
    }
    return r;
}

// UBuf helpers
bool UBuf::write(usize off, const void* src, usize n) const {
    if (user) return copy_to_user(p + off, src, n);
    memcpy(p + off, src, n);
    return true;
}

bool UBuf::read(usize off, void* dst, usize n) const {
    if (user) return copy_from_user(dst, p + off, n);
    memcpy(dst, p + off, n);
    return true;
}

bool UBuf::zero(usize off, usize n) const {
    if (user) return clear_user(p + off, n);
    memset(p + off, 0, n);
    return true;
}
