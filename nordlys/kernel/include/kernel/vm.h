#pragma once
#include <kernel/sched.h>
#include <kernel/vfs.h>
#include <nstd/containers.h>
#include <nstd/types.h>

struct TrapFrame;

// Protection / mapping flags (Linux-compatible values).
constexpr u32 PROT_NONE = 0, PROT_READ = 1, PROT_WRITE = 2, PROT_EXEC = 4;
constexpr u32 MAP_SHARED = 0x01, MAP_PRIVATE = 0x02, MAP_FIXED = 0x10, MAP_ANONYMOUS = 0x20, MAP_32BIT = 0x40;
constexpr u32 MAP_GROWSDOWN = 0x100, MAP_DENYWRITE = 0x800, MAP_EXECUTABLE = 0x1000, MAP_NORESERVE = 0x4000;
constexpr u32 MAP_POPULATE = 0x8000, MAP_STACK = 0x20000, MAP_FIXED_NOREPLACE = 0x100000;
// Lowest address a user mapping may use (vm.mmap_min_addr). Only a.out images,
// whose text starts at 0 or 0x1000, are placed below it (by the kernel).
constexpr u64 MMAP_MIN_ADDR = 0x10000;

enum VmaFlags : u32 {
    VMA_READ = 1,
    VMA_WRITE = 2,
    VMA_EXEC = 4,
    VMA_SHARED = 8,
    VMA_GROWSDOWN = 16,
    VMA_ANON = 32,
};

enum class VmaKind : u8 { Normal, Heap, Stack, Vdso, Image };

struct Vma {
    u64 start = 0, end = 0;
    u32 flags = 0;
    VmaKind kind = VmaKind::Normal;
    nstd::RefPtr<File> file;  // null for anonymous memory
    u64 offset = 0;           // file offset of `start`
};

class AddressSpace : public nstd::RefCounted {
public:
    static nstd::RefPtr<AddressSpace> create();
    ~AddressSpace() override;

    // Duplicates for fork() with copy-on-write sharing of private pages.
    nstd::RefPtr<AddressSpace> fork();
    // Returns the mapped address or a negative errno.
    i64 map(u64 addr, u64 len, u32 prot, u32 flags, File* file, u64 offset, VmaKind kind = VmaKind::Normal);
    i64 unmap(u64 addr, u64 len);
    i64 protect(u64 addr, u64 len, u32 prot);
    i64 remap(u64 old_addr, u64 old_len, u64 new_len, u32 flags, u64 new_addr);
    i64 set_brk(u64 nb);
    i64 advise_dontneed(u64 addr, u64 len);
    // Resolves a page fault. Returns 0 on success, else the signal number
    // (SIGSEGV / SIGBUS) that should be raised; *code receives si_code.
    int handle_fault(u64 addr, bool write, bool exec, int* code);
    // Faults in pages so kernel code can access [addr, addr+len).
    bool populate(u64 addr, u64 len, bool write);
    void activate();
    u64 find_free(u64 len, u64 hint, bool topdown, u64 limit);
    Vma* find_vma(u64 addr);
    void clear_all();  // unmap everything (exec)
    u64 resident_pages() const { return rss_pages; }
    u64 virtual_size() const;

    u64 pml4 = 0;
    Mutex lock;
    nstd::Vector<Vma> vmas;  // sorted by start, non-overlapping
    u64 brk_start = 0, brk_end = 0;
    u64 mmap_top = 0x00007f0000000000ull;
    u64 user_limit = 0x00007ffffffff000ull;  // 4 GiB for 32-bit processes
    volatile u64 cpu_mask = 0;
    u64 rss_pages = 0;
    u64 stack_top = 0;
    u64 arg_start = 0, arg_end = 0, env_start = 0, env_end = 0;

private:
    AddressSpace() = default;
    i64 unmap_locked(u64 addr, u64 len);
    void unmap_pages(u64 start, u64 end);
    void split_at(u64 addr);
    int fault_locked(Vma* v, u64 addr, bool write, int* code);
};

// TLB shootdown across CPUs that have `mm` active (nullptr = all CPUs, kernel range).
void tlb_shootdown(AddressSpace* mm, u64 start, u64 end);
void tlb_handle_ipi();

// Kernel access to user memory. Return false / -EFAULT on bad addresses.
bool copy_from_user(void* dst, const void* usrc, usize n);
bool copy_to_user(void* udst, const void* src, usize n);
bool clear_user(void* udst, usize n);
// Copies a NUL-terminated string (max `cap` bytes incl. NUL); returns length or -EFAULT/-ENAMETOOLONG.
i64 strncpy_from_user(char* dst, const char* usrc, usize cap);
bool user_range_ok(u64 addr, u64 len);
template <class T> bool get_user(T& out, const T* uptr) { return copy_from_user(&out, uptr, sizeof(T)); }
template <class T> bool put_user(T* uptr, const T& v) { return copy_to_user(uptr, &v, sizeof(T)); }
