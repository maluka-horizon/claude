// Memory management system calls.
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/syscall.h>

using namespace err;
using nstd::RefPtr;

namespace sys {
void set(u32 nr, Fn f);

namespace {

i64 sys_mmap(u64 addr, u64 len, u32 prot, u32 flags, int fd, u64 off) {
    if (!len) return -EINVAL;
    if (off & 4095) return -EINVAL;
    if (len > (1ull << 46)) return -ENOMEM;
    u32 type = flags & 0x0f;
    if (type != MAP_SHARED && type != MAP_PRIVATE && type != 0x03 /* MAP_SHARED_VALIDATE */) return -EINVAL;
    if (type == 0x03) flags = (flags & ~0x0fu) | MAP_SHARED;
    if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC | 0x01000000 /*GROWSDOWN*/)) return -EINVAL;
    prot &= PROT_READ | PROT_WRITE | PROT_EXEC;
    AddressSpace* mm = current_process()->mm.get();
    if (flags & MAP_ANONYMOUS) return mm->map(addr, len, prot, flags, nullptr, 0);
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!f->can_mmap()) return -ENODEV;
    if (!f->readable()) return -EACCES;
    if ((flags & MAP_SHARED) && (prot & PROT_WRITE) && !f->writable()) return -EACCES;
    if (off + len < off) return -EOVERFLOW;
    return mm->map(addr, len, prot, flags, f.get(), off);
}

i64 sys_munmap(u64 addr, u64 len) {
    if ((addr & 4095) || !len) return -EINVAL;
    return current_process()->mm->unmap(addr, len);
}

i64 sys_mprotect(u64 addr, u64 len, u32 prot) {
    if (addr & 4095) return -EINVAL;
    if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC | 0x01000000 | 0x02000000)) return -EINVAL;
    if (!len) return 0;
    return current_process()->mm->protect(addr, len, prot & (PROT_READ | PROT_WRITE | PROT_EXEC));
}

i64 sys_brk(u64 addr) {
    AddressSpace* mm = current_process()->mm.get();
    if (!addr) return (i64)mm->brk_end;
    return mm->set_brk(addr);
}

i64 sys_mremap(u64 old_addr, u64 old_len, u64 new_len, u32 flags, u64 new_addr) {
    if (old_addr & 4095) return -EINVAL;
    if (flags & ~7u) return -EINVAL;
    return current_process()->mm->remap(old_addr, old_len, new_len, flags, new_addr);
}

i64 sys_madvise(u64 addr, u64 len, int advice) {
    if (addr & 4095) return -EINVAL;
    switch (advice) {
        case 4:  // MADV_DONTNEED
        case 8:  // MADV_FREE
            return current_process()->mm->advise_dontneed(addr, len);
        default: return 0;  // hints
    }
}

i64 sys_msync(u64 addr, u64, int flags) {
    if (addr & 4095) return -EINVAL;
    if ((flags & 1) && (flags & 4)) return -EINVAL;  // MS_ASYNC | MS_SYNC
    return 0;  // memory-backed file systems: nothing to write back
}

i64 sys_mincore(u64 addr, u64 len, u8* uvec) {
    if (addr & 4095) return -EINVAL;
    AddressSpace* mm = current_process()->mm.get();
    u64 pages = (len + 4095) / 4096;
    u8 buf[256];
    for (u64 done = 0; done < pages;) {
        u64 k = pages - done < sizeof(buf) ? pages - done : sizeof(buf);
        {
            MutexGuard g(mm->lock);
            for (u64 i = 0; i < k; i++) {
                u64 va = addr + (done + i) * 4096;
                Vma* v = mm->find_vma(va);
                if (!v || va < v->start) return -ENOMEM;
                buf[i] = paging::translate(mm->pml4, va) ? 1 : 0;
            }
        }
        if (!copy_to_user(uvec + done, buf, k)) return -EFAULT;
        done += k;
    }
    return 0;
}

i64 sys_mlock(u64, u64) { return 0; }
i64 sys_munlock(u64, u64) { return 0; }
i64 sys_mlockall(int) { return 0; }
i64 sys_munlockall() { return 0; }
i64 sys_membarrier(int cmd, u32, int) {
    if (cmd == 0) return 1 | 8 | 16;  // QUERY: GLOBAL, PRIVATE_EXPEDITED, REGISTER_PRIVATE_EXPEDITED
    // Every CPU passes through a full barrier on the next interrupt or
    // context switch; for the expedited commands do it now locally.
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 0;
}

}  // namespace

void register_mm() {
    set(9, &Wrap<sys_mmap>::call);
    set(10, &Wrap<sys_mprotect>::call);
    set(11, &Wrap<sys_munmap>::call);
    set(12, &Wrap<sys_brk>::call);
    set(25, &Wrap<sys_mremap>::call);
    set(26, &Wrap<sys_msync>::call);
    set(27, &Wrap<sys_mincore>::call);
    set(28, &Wrap<sys_madvise>::call);
    set(149, &Wrap<sys_mlock>::call);
    set(150, &Wrap<sys_munlock>::call);
    set(151, &Wrap<sys_mlockall>::call);
    set(152, &Wrap<sys_munlockall>::call);
    set(324, &Wrap<sys_membarrier>::call);
}

}  // namespace sys
