// i386 Linux ABI: int 0x80 system call entry and TLS descriptors
// (set_thread_area). The 32-bit system call table is filled in by
// register_compat32() and register_sys32() (sys32.cpp); calls without an
// entry return -ENOSYS and are logged once.
#include <kernel/arch.h>
#include <kernel/gdt.h>
#include <kernel/lifecycle.h>
#include <kernel/log.h>
#include <kernel/signal.h>
#include <kernel/syscall.h>

using namespace err;

namespace {

constexpr u32 NSYSCALLS32 = 460;
sys::Fn g_table32[NSYSCALLS32];
u64 g_reported32[(NSYSCALLS32 + 63) / 64];

struct UserDesc {
    u32 entry_number;
    u32 base_addr;
    u32 limit;
    u32 flags;  // seg_32bit:1 contents:2 read_exec_only:1 limit_in_pages:1 seg_not_present:1 useable:1 lm:1
};

constexpr u64 DESC_PRESENT = 1ull << 47;

// Linux fill_ldt(): builds the descriptor exactly like the i386 kernel.
u64 build_descriptor(const UserDesc& d) {
    u64 seg_32bit = d.flags & 1;
    u64 contents = (d.flags >> 1) & 3;
    u64 read_exec_only = (d.flags >> 3) & 1;
    u64 limit_in_pages = (d.flags >> 4) & 1;
    u64 not_present = (d.flags >> 5) & 1;
    u64 useable = (d.flags >> 6) & 1;
    u64 base = d.base_addr, limit = d.limit;
    u64 type = ((read_exec_only ^ 1) << 1) | (contents << 2) | 1;
    u64 v = 0;
    v |= limit & 0xffff;
    v |= (base & 0xffffff) << 16;
    v |= type << 40;
    v |= 1ull << 44;  // S: code/data
    v |= 3ull << 45;  // DPL 3
    v |= (not_present ^ 1) << 47;
    v |= ((limit >> 16) & 0xf) << 48;
    v |= useable << 52;
    v |= seg_32bit << 54;
    v |= limit_in_pages << 55;
    v |= ((base >> 24) & 0xff) << 56;
    return v;
}

bool desc_is_empty(const UserDesc& d) {
    // LDT_empty() / LDT_zero() of Linux.
    if (d.base_addr == 0 && d.limit == 0 && d.flags == 0) return true;
    u32 contents = (d.flags >> 1) & 3;
    return d.base_addr == 0 && d.limit == 0 && contents == 0 && ((d.flags >> 3) & 1) && !(d.flags & 1) &&
           !((d.flags >> 4) & 1) && ((d.flags >> 5) & 1) && !((d.flags >> 6) & 1);
}

void decode_descriptor(u64 v, UserDesc* d) {
    d->base_addr = (u32)(((v >> 16) & 0xffffff) | (((v >> 56) & 0xff) << 24));
    d->limit = (u32)((v & 0xffff) | (((v >> 48) & 0xf) << 16));
    u32 type = (u32)((v >> 40) & 0xf);
    u32 flags = 0;
    flags |= (u32)((v >> 54) & 1);                   // seg_32bit
    flags |= ((type >> 2) & 3) << 1;                 // contents
    flags |= (((type >> 1) & 1) ^ 1) << 3;           // read_exec_only
    flags |= (u32)((v >> 55) & 1) << 4;              // limit_in_pages
    flags |= (u32)(((v >> 47) & 1) ^ 1) << 5;        // seg_not_present
    flags |= (u32)((v >> 52) & 1) << 6;              // useable
    d->flags = v ? flags : 0x28;                     // empty: read_exec_only | seg_not_present
}

i64 sys_get_thread_area(u64 udesc) {
    UserDesc d;
    if (!copy_from_user(&d, reinterpret_cast<void*>(udesc), 4)) return -EFAULT;
    int idx = (int)d.entry_number;
    if (idx < arch::GDT_TLS_FIRST || idx >= arch::GDT_TLS_FIRST + arch::GDT_TLS_COUNT) return -EINVAL;
    Thread* t = current_thread();
    decode_descriptor(t->tls_desc[idx - arch::GDT_TLS_FIRST], &d);
    return copy_to_user(reinterpret_cast<void*>(udesc), &d, sizeof(d)) ? 0 : -EFAULT;
}

i64 sys_set_thread_area(u64 udesc) { return set_thread_area_for(current_thread(), udesc); }

// Handlers whose arguments and results have the same layout in both ABIs.
i64 c_exit(int code) { proc::exit_thread(code); }
i64 c_exit_group(int code) { proc::exit_group((code & 0xff) << 8); }
i64 c_sigreturn() { return sig::sigreturn32(sys::frame(), false); }
i64 c_rt_sigreturn() { return sig::sigreturn32(sys::frame(), true); }

}  // namespace

i64 set_thread_area_for(Thread* t, u64 udesc) {
    UserDesc d;
    if (!copy_from_user(&d, reinterpret_cast<void*>(udesc), sizeof(d))) return -EFAULT;
    int idx = (int)d.entry_number;
    if (idx == -1) {
        for (int i = 0; i < arch::GDT_TLS_COUNT; i++)
            if (!(t->tls_desc[i] & DESC_PRESENT) && !t->tls_desc[i]) {
                idx = arch::GDT_TLS_FIRST + i;
                break;
            }
        if (idx == -1) return -ESRCH;
        d.entry_number = (u32)idx;
        if (!copy_to_user(reinterpret_cast<void*>(udesc), &d.entry_number, 4)) return -EFAULT;
    }
    if (idx < arch::GDT_TLS_FIRST || idx >= arch::GDT_TLS_FIRST + arch::GDT_TLS_COUNT) return -EINVAL;
    u64 v = 0;
    if (!desc_is_empty(d)) {
        u32 contents = (d.flags >> 1) & 3;
        if (contents == 3 && !((d.flags >> 5) & 1)) return -EINVAL;  // conforming code segment
        v = build_descriptor(d);
    }
    t->tls_desc[idx - arch::GDT_TLS_FIRST] = v;
    if (t == current_thread()) {
        bool irq = arch::irq_save();
        gdt::load_tls_descriptors(t->tls_desc);
        arch::irq_restore(irq);
    }
    return 0;
}

namespace sys {
void set(u32 nr, Fn f);
void register_sys32();

void set32(u32 nr, Fn f) {
    if (nr < NSYSCALLS32) g_table32[nr] = f;
}

// Fills the i386 table: entry, exit and TLS calls here, the rest in sys32.cpp.
void register_compat32() {
    register_sys32();
    set32(1, &Wrap<c_exit>::call);
    set32(119, &Wrap<c_sigreturn>::call);
    set32(173, &Wrap<c_rt_sigreturn>::call);
    set32(243, &Wrap<sys_set_thread_area>::call);
    set32(244, &Wrap<sys_get_thread_area>::call);
    set32(252, &Wrap<c_exit_group>::call);
}

// x86-64 also has set_thread_area/get_thread_area (205/211) with 32-bit semantics.
void register_tls64() {
    set(205, &Wrap<sys_set_thread_area>::call);
    set(211, &Wrap<sys_get_thread_area>::call);
}

}  // namespace sys

extern "C" void syscall_dispatch_int80(TrapFrame* f) {
    Thread* t = current_thread();
    t->user_frame = f;
    this_cpu()->syscall_count++;
    u32 nr = (u32)f->rax;
    f->error = nr;
    sys::Args a{{(u32)f->rbx, (u32)f->rcx, (u32)f->rdx, (u32)f->rsi, (u32)f->rdi, (u32)f->rbp}};
    i64 r;
    if (nr < NSYSCALLS32 && g_table32[nr]) {
        r = g_table32[nr](a);
    } else {
        r = -ENOSYS;
        if (nr < NSYSCALLS32) {
            u64 bit = 1ull << (nr % 64);
            if (!(__atomic_fetch_or(&g_reported32[nr / 64], bit, __ATOMIC_RELAXED) & bit))
                LOGI("syscall", "unimplemented i386 system call %u (%s, pid %d)", nr, t->process->comm,
                     t->process->pid);
        }
    }
    f->rax = (u64)(u32)r;
}
