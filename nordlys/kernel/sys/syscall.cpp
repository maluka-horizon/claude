// System call dispatch (SYSCALL instruction, x86-64 Linux numbering).
#include <kernel/log.h>
#include <kernel/syscall.h>

using namespace err;
using nstd::RefPtr;
using nstd::String;

namespace sys {

constexpr u32 NSYSCALLS = 512;
Fn g_table[NSYSCALLS];
u64 g_reported[NSYSCALLS / 64];

void set(u32 nr, Fn f) {
    if (nr < NSYSCALLS) g_table[nr] = f;
}

Fn table64(u32 nr) { return nr < NSYSCALLS ? g_table[nr] : nullptr; }

void register_fs();
void register_mm();
void register_proc();
void register_signal();
void register_time();
void register_poll();
void register_misc();
void register_compat32();
void register_tls64();

void init_tables() {
    register_fs();
    register_mm();
    register_proc();
    register_signal();
    register_time();
    register_poll();
    register_misc();
    register_tls64();
    register_compat32();
}

RefPtr<File> fd_get(int fd) {
    Process* p = current_process();
    if (!p->files) return nullptr;
    return p->files->get(fd);
}

u32 nofile_limit() {
    u64 l = current_process()->rlimits[7].cur;
    return l > 1048576 ? 1048576 : (u32)l;
}

i64 fd_install(RefPtr<File> f, bool cloexec, int min_fd) {
    Process* p = current_process();
    return p->files->alloc(nstd::move(f), cloexec, min_fd, (int)nofile_limit());
}

i64 get_path(const char* upath, String* out, bool allow_empty) {
    char* buf = static_cast<char*>(kmalloc(4096));
    if (!buf) return -ENOMEM;
    i64 n = strncpy_from_user(buf, upath, 4096);
    if (n >= 0) {
        if (n == 0 && !allow_empty) n = -ENOENT;
        else *out = String(buf, (usize)n);
    }
    kfree(buf);
    return n < 0 ? n : 0;
}

i64 dirfd_base(int dirfd, Path* out) {
    if (dirfd == AT_FDCWD) {
        *out = Path();
        return 0;
    }
    RefPtr<File> f = fd_get(dirfd);
    if (!f) return -EBADF;
    if (!f->path.valid()) return -ENOTDIR;
    *out = f->path;
    return 0;
}

}  // namespace sys

extern "C" void syscall_dispatch(TrapFrame* f) {
    Thread* t = current_thread();
    t->user_frame = f;
    this_cpu()->syscall_count++;
    u64 nr = f->rax;
    f->error = nr;  // original number, for system call restart
    sys::Args a{{f->rdi, f->rsi, f->rdx, f->r10, f->r8, f->r9}};
    i64 r;
    if (nr < sys::NSYSCALLS && sys::g_table[nr]) {
        r = sys::g_table[nr](a);
    } else {
        r = -ENOSYS;
        if (nr < sys::NSYSCALLS) {
            u64 bit = 1ull << (nr % 64);
            if (!(__atomic_fetch_or(&sys::g_reported[nr / 64], bit, __ATOMIC_RELAXED) & bit))
                LOGI("syscall", "unimplemented system call %llu (%s, pid %d)", (unsigned long long)nr,
                     t->process->comm, t->process->pid);
        }
    }
    f->rax = (u64)r;
}
