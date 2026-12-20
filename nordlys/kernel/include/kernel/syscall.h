// System call layer (Linux x86-64 ABI is the native ABI of Nordlys).
#pragma once
#include <kernel/cpu.h>
#include <kernel/interrupts.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/sched.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <nstd/utility.h>

namespace sig {
struct SigInfo;
}

namespace sys {

struct Args {
    u64 a[6];
};
using Fn = i64 (*)(const Args&);

// Adapts a typed handler i64 f(T0, T1, ...) to the table signature.
template <class T> inline T arg_cast(u64 v) {
    if constexpr (nstd::is_pointer_v<T>) return reinterpret_cast<T>(v);
    else return (T)v;
}
template <class T, T... I> struct IntSeq {};
template <usize N> using MakeIndexSeq = __make_integer_seq<IntSeq, usize, N>;

template <auto F> struct Wrap;
template <class R, class... A, R (*F)(A...)> struct Wrap<F> {
    template <usize... I> static i64 call_impl(const Args& s, IntSeq<usize, I...>) {
        return (i64)F(arg_cast<A>(s.a[I])...);
    }
    static i64 call(const Args& s) { return call_impl(s, MakeIndexSeq<sizeof...(A)>{}); }
};

// The user TrapFrame of the current system call.
inline TrapFrame* frame() { return current_thread()->user_frame; }

// ---- helpers shared by handlers ----
constexpr int AT_FDCWD = -100;
constexpr u32 AT_SYMLINK_NOFOLLOW = 0x100, AT_REMOVEDIR = 0x200, AT_SYMLINK_FOLLOW = 0x400, AT_NO_AUTOMOUNT = 0x800,
              AT_EMPTY_PATH = 0x1000, AT_EACCESS = 0x200;

nstd::RefPtr<File> fd_get(int fd);
i64 fd_install(nstd::RefPtr<File> f, bool cloexec, int min_fd = 0);
// Copies a user path (max PATH_MAX). Empty paths give -ENOENT unless allow_empty.
i64 get_path(const char* upath, nstd::String* out, bool allow_empty = false);
// Base directory for *at() calls (invalid Path = current directory).
i64 dirfd_base(int dirfd, Path* out);
u32 nofile_limit();

// The x86-64 handler for `nr` (nullptr if none); used by the i386 layer.
Fn table64(u32 nr);
// Shared with the i386 layer (compat = 32-bit argv/envp arrays, i386 siginfo).
i64 execveat_common(int dirfd, const char* upath, u64 argv, u64 envp, u32 flags, bool compat);
i64 do_sigtimedwait(u64 set, const u64* timeout_ns, sig::SigInfo* info);

void init_tables();
}  // namespace sys
