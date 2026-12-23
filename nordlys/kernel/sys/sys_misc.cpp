// Miscellaneous system calls: reboot, syslog, hints (fadvise, readahead),
// extended attributes, unshare, and explicit "not supported" answers for
// interfaces that are not implemented yet (so that libc fallbacks run).
#include <kernel/acpi.h>
#include <kernel/log.h>
#include <kernel/signal.h>
#include <kernel/syscall.h>

extern "C" void* memcpy(void*, const void*, size_t);

using namespace err;
using nstd::RefPtr;

namespace sys {
void set(u32 nr, Fn f);

namespace {

bool is_root() { return current_process()->cred.euid == 0; }

i64 sys_reboot(u32 magic1, u32 magic2, u32 cmd, void*) {
    if (!is_root()) return -EPERM;
    if (magic1 != 0xfee1dead || (magic2 != 672274793 && magic2 != 85072278 && magic2 != 369367448 &&
                                 magic2 != 537993216))
        return -EINVAL;
    switch (cmd) {
        case 0x01234567:  // RESTART
        case 0xA1B2C3D4:  // RESTART2
            LOGI("power", "reboot requested by pid %d", current_process()->pid);
            acpi::reboot();
        case 0x4321FEDC:  // POWER_OFF
        case 0xCDEF0123:  // HALT
            LOGI("power", "power-off requested by pid %d", current_process()->pid);
            acpi::shutdown();
        case 0x89ABCDEF:  // CAD_ON
        case 0x00000000:  // CAD_OFF
            return 0;
    }
    return -EINVAL;
}

// klogctl(2)
i64 sys_syslog(int type, char* ubuf, int len) {
    switch (type) {
        case 0:  // CLOSE
        case 1:  // OPEN
        case 6:  // CONSOLE_OFF
        case 7:  // CONSOLE_ON
        case 8:  // CONSOLE_LEVEL
            return 0;
        case 10:  // SIZE_BUFFER
            return (i64)log_ring_size();
        case 9:  // SIZE_UNREAD
            return 0;
        case 2:  // READ (destructive: not supported, behave like READ_ALL)
        case 3:  // READ_ALL
        case 4: {  // READ_CLEAR
            if (len < 0) return -EINVAL;
            if (len == 0) return 0;
            usize cap = (usize)len;
            if (cap > 1u << 20) cap = 1u << 20;
            char* k = static_cast<char*>(kmalloc(cap));
            if (!k) return -ENOMEM;
            usize total = log_ring_size();
            usize off = total > cap ? total - cap : 0;
            usize n = log_read_ring(k, cap, off);
            i64 r = copy_to_user(ubuf, k, n) ? (i64)n : -EFAULT;
            kfree(k);
            return r;
        }
        case 5:  // CLEAR
            return is_root() ? 0 : -EPERM;
    }
    return -EINVAL;
}

// Advice-only calls: accepted, no effect needed for correctness.
i64 sys_fadvise64(int fd, i64, i64, int advice) {
    if (!fd_get(fd)) return -EBADF;
    if (advice < 0 || advice > 5) return -EINVAL;
    return 0;
}
i64 sys_readahead(int fd, i64, usize) { return fd_get(fd) ? 0 : -EBADF; }
i64 sys_sync_file_range(int fd, i64, i64, u32) { return fd_get(fd) ? 0 : -EBADF; }
i64 sys_ioprio_get(int, int) { return (2 << 13) | 4; }  // IOPRIO_CLASS_BE, level 4
i64 sys_ioprio_set(int, int, int) { return 0; }
i64 sys_vhangup() { return is_root() ? 0 : -EPERM; }

// Extended attributes: no file system in Nordlys stores them yet.
i64 sys_getxattr(const char*, const char*, void*, usize) { return -EOPNOTSUPP; }
i64 sys_fgetxattr(int fd, const char*, void*, usize) { return fd_get(fd) ? -EOPNOTSUPP : -EBADF; }
i64 sys_setxattr(const char*, const char*, const void*, usize, int) { return -EOPNOTSUPP; }
i64 sys_fsetxattr(int fd, const char*, const void*, usize, int) { return fd_get(fd) ? -EOPNOTSUPP : -EBADF; }
i64 sys_listxattr(const char*, char*, usize) { return 0; }
i64 sys_flistxattr(int fd, char*, usize) { return fd_get(fd) ? 0 : -EBADF; }
i64 sys_removexattr(const char*, const char*) { return -EOPNOTSUPP; }
i64 sys_fremovexattr(int fd, const char*) { return fd_get(fd) ? -EOPNOTSUPP : -EBADF; }

i64 sys_unshare(u64 flags) {
    // Namespaces are not supported; unsharing resources a process already
    // owns alone is a no-op.
    constexpr u64 NS_FLAGS = 0x20000ull | 0x02000000ull | 0x04000000ull | 0x08000000ull | 0x10000000ull |
                             0x20000000ull | 0x40000000ull | 0x00000080ull;
    if (flags & NS_FLAGS) return -EINVAL;
    return 0;
}

i64 sys_enosys() { return -ENOSYS; }
i64 sys_eperm() { return -EPERM; }

// Sockets: AF_UNIX arrives with the userland milestone; other families with
// the network stack.
i64 sys_socket(int family, int, int) {
    (void)family;
    return -EAFNOSUPPORT;
}
i64 sys_socketpair(int, int, int, int*) { return -EAFNOSUPPORT; }
i64 sys_sock_badf(int fd) { return fd_get(fd) ? -ENOTSOCK : -EBADF; }

}  // namespace

void register_misc() {
    set(41, &Wrap<sys_socket>::call);
    set(53, &Wrap<sys_socketpair>::call);
    static const u32 sock_calls[] = {42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 54, 55, 288, 299, 307};
    for (u32 nr : sock_calls) set(nr, &Wrap<sys_sock_badf>::call);
    set(101, &Wrap<sys_eperm>::call);  // ptrace
    set(103, &Wrap<sys_syslog>::call);
    set(153, &Wrap<sys_vhangup>::call);
    set(169, &Wrap<sys_reboot>::call);
    set(187, &Wrap<sys_readahead>::call);
    set(188, &Wrap<sys_setxattr>::call);
    set(189, &Wrap<sys_setxattr>::call);  // lsetxattr
    set(190, &Wrap<sys_fsetxattr>::call);
    set(191, &Wrap<sys_getxattr>::call);
    set(192, &Wrap<sys_getxattr>::call);  // lgetxattr
    set(193, &Wrap<sys_fgetxattr>::call);
    set(194, &Wrap<sys_listxattr>::call);
    set(195, &Wrap<sys_listxattr>::call);  // llistxattr
    set(196, &Wrap<sys_flistxattr>::call);
    set(197, &Wrap<sys_removexattr>::call);
    set(198, &Wrap<sys_removexattr>::call);  // lremovexattr
    set(199, &Wrap<sys_fremovexattr>::call);
    set(221, &Wrap<sys_fadvise64>::call);
    set(251, &Wrap<sys_ioprio_set>::call);
    set(252, &Wrap<sys_ioprio_get>::call);
    set(272, &Wrap<sys_unshare>::call);
    set(277, &Wrap<sys_sync_file_range>::call);
    set(334, &Wrap<sys_enosys>::call);  // rseq: glibc falls back
}

}  // namespace sys
