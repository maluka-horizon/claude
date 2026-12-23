// File and file system system calls.
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/syscall.h>
#include <kernel/time.h>
#include <kernel/tty.h>
#include <nstd/format.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);

i64 pipe_create(nstd::RefPtr<File>* rd, nstd::RefPtr<File>* wr, u32 flags);
File* shmem_file_create(u64 size);

using namespace err;
using nstd::RefPtr;
using nstd::String;
using nstd::StringView;

namespace sys {
void set(u32 nr, Fn f);

namespace {

constexpr usize MAX_RW = 0x7ffff000;

// ---- read / write ----------------------------------------------------------------------
i64 do_read(File* f, UBuf buf, usize n, i64 off) {
    if (!f->readable()) return -EBADF;
    if (n > MAX_RW) n = MAX_RW;
    if (off >= 0) {
        if (f->is_stream()) return -ESPIPE;
        u64 p = (u64)off;
        return f->read(buf, n, &p);
    }
    if (f->is_stream()) {
        u64 dummy = 0;
        return f->read(buf, n, &dummy);
    }
    MutexGuard g(f->pos_lock);
    return f->read(buf, n, &f->pos);
}

i64 do_write(File* f, UBuf buf, usize n, i64 off) {
    if (!f->writable()) return -EBADF;
    if (n > MAX_RW) n = MAX_RW;
    if (off >= 0) {
        if (f->is_stream()) return -ESPIPE;
        u64 p = (u64)off;
        return f->write(buf, n, &p);
    }
    if (f->is_stream()) {
        u64 dummy = 0;
        return f->write(buf, n, &dummy);
    }
    MutexGuard g(f->pos_lock);
    if ((f->flags & O_APPEND) && f->inode) f->pos = f->inode->size;
    i64 r = f->write(buf, n, &f->pos);
    return r;
}

i64 sys_read(int fd, void* buf, usize n) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!user_range_ok((u64)buf, n)) return -EFAULT;
    return do_read(f.get(), UBuf::from_user(buf), n, -1);
}

i64 sys_write(int fd, const void* buf, usize n) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!user_range_ok((u64)buf, n)) return -EFAULT;
    return do_write(f.get(), UBuf::from_user(const_cast<void*>(buf)), n, -1);
}

i64 sys_pread64(int fd, void* buf, usize n, i64 off) {
    if (off < 0) return -EINVAL;
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!user_range_ok((u64)buf, n)) return -EFAULT;
    return do_read(f.get(), UBuf::from_user(buf), n, off);
}

i64 sys_pwrite64(int fd, const void* buf, usize n, i64 off) {
    if (off < 0) return -EINVAL;
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!user_range_ok((u64)buf, n)) return -EFAULT;
    return do_write(f.get(), UBuf::from_user(const_cast<void*>(buf)), n, off);
}

struct IoVec {
    u64 base, len;
};

i64 do_rw_vec(int fd, const IoVec* uiov, int cnt, i64 off, bool write) {
    if (cnt < 0 || cnt > 1024) return -EINVAL;
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    IoVec iov[64];
    i64 total = 0;
    for (int base = 0; base < cnt; base += 64) {
        int k = cnt - base < 64 ? cnt - base : 64;
        if (!copy_from_user(iov, uiov + base, sizeof(IoVec) * (usize)k)) return total ? total : -EFAULT;
        for (int i = 0; i < k; i++) {
            if (iov[i].len == 0) continue;
            if (!user_range_ok(iov[i].base, iov[i].len)) return total ? total : -EFAULT;
            UBuf b = UBuf::from_user(reinterpret_cast<void*>(iov[i].base));
            i64 r = write ? do_write(f.get(), b, iov[i].len, off) : do_read(f.get(), b, iov[i].len, off);
            if (r < 0) return total ? total : r;
            total += r;
            if (off >= 0) off += r;
            if ((u64)r < iov[i].len) return total;
        }
    }
    return total;
}

i64 sys_readv(int fd, const IoVec* iov, int cnt) { return do_rw_vec(fd, iov, cnt, -1, false); }
i64 sys_writev(int fd, const IoVec* iov, int cnt) { return do_rw_vec(fd, iov, cnt, -1, true); }
i64 sys_preadv(int fd, const IoVec* iov, int cnt, i64 off) {
    if (off < 0) return -EINVAL;
    return do_rw_vec(fd, iov, cnt, off, false);
}
i64 sys_pwritev(int fd, const IoVec* iov, int cnt, i64 off) {
    if (off < 0) return -EINVAL;
    return do_rw_vec(fd, iov, cnt, off, true);
}
i64 sys_preadv2(int fd, const IoVec* iov, int cnt, i64 off, u64, int) {
    return do_rw_vec(fd, iov, cnt, off == -1 ? -1 : off, false);
}
i64 sys_pwritev2(int fd, const IoVec* iov, int cnt, i64 off, u64, int) {
    return do_rw_vec(fd, iov, cnt, off == -1 ? -1 : off, true);
}

i64 sys_lseek(int fd, i64 off, int whence) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    return f->seek(off, whence);
}

// ---- open / close ------------------------------------------------------------------------
i64 do_open(int dirfd, const char* upath, u32 flags, u32 mode) {
    String path;
    i64 r = get_path(upath, &path);
    if (r < 0) return r;
    Path base;
    if (path[0] != '/') {
        r = dirfd_base(dirfd, &base);
        if (r < 0) return r;
    }
    RefPtr<File> f;
    r = vfs::open(base, path.view(), flags | O_LARGEFILE, mode, &f);
    if (r < 0) return r;
    return fd_install(nstd::move(f), flags & O_CLOEXEC);
}

i64 sys_open(const char* path, u32 flags, u32 mode) { return do_open(AT_FDCWD, path, flags, mode); }
i64 sys_openat(int dirfd, const char* path, u32 flags, u32 mode) { return do_open(dirfd, path, flags, mode); }
i64 sys_creat(const char* path, u32 mode) { return do_open(AT_FDCWD, path, O_CREAT | O_WRONLY | O_TRUNC, mode); }

struct OpenHow {
    u64 flags, mode, resolve;
};
i64 sys_openat2(int dirfd, const char* path, const OpenHow* uhow, usize size) {
    if (size < sizeof(OpenHow)) return -EINVAL;
    OpenHow how;
    if (!copy_from_user(&how, uhow, sizeof(how))) return -EFAULT;
    return do_open(dirfd, path, (u32)how.flags, (u32)how.mode);
}

i64 sys_close(int fd) { return current_process()->files->close(fd); }

i64 sys_close_range(u32 first, u32 last, u32 flags) {
    if (first > last) return -EINVAL;
    FdTable* t = current_process()->files;
    if (flags & 4) {  // CLOSE_RANGE_CLOEXEC
        MutexGuard g(t->lock);
        for (usize i = first; i < t->fds.size() && i <= last; i++)
            if (t->fds[i].file) t->fds[i].cloexec = true;
        return 0;
    }
    usize n;
    {
        MutexGuard g(t->lock);
        n = t->fds.size();
    }
    for (usize i = first; i < n && i <= last; i++) t->close((int)i);
    return 0;
}

i64 sys_dup(int fd) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    return fd_install(nstd::move(f), false);
}

i64 sys_dup2(int oldfd, int newfd) {
    if (oldfd == newfd) return fd_get(oldfd) ? newfd : -EBADF;
    return current_process()->files->dup2(oldfd, newfd, false, (int)nofile_limit());
}

i64 sys_dup3(int oldfd, int newfd, u32 flags) {
    if (oldfd == newfd) return -EINVAL;
    if (flags & ~O_CLOEXEC) return -EINVAL;
    return current_process()->files->dup2(oldfd, newfd, flags & O_CLOEXEC, (int)nofile_limit());
}

i64 sys_fcntl(int fd, int cmd, u64 arg) {
    FdTable* t = current_process()->files;
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    switch (cmd) {
        case 0:     // F_DUPFD
        case 1030:  // F_DUPFD_CLOEXEC
            if (arg >= nofile_limit()) return -EINVAL;
            return fd_install(f, cmd == 1030, (int)arg);
        case 1: {  // F_GETFD
            MutexGuard g(t->lock);
            return ((usize)fd < t->fds.size() && t->fds[fd].cloexec) ? 1 : 0;
        }
        case 2: {  // F_SETFD
            MutexGuard g(t->lock);
            if ((usize)fd < t->fds.size() && t->fds[fd].file) t->fds[fd].cloexec = arg & 1;
            return 0;
        }
        case 3:  // F_GETFL
            return f->flags | O_LARGEFILE;
        case 4: {  // F_SETFL
            constexpr u32 changeable = O_APPEND | O_NONBLOCK | O_ASYNC | O_DIRECT | O_NOATIME;
            f->flags = (f->flags & ~changeable) | ((u32)arg & changeable);
            return 0;
        }
        case 5:    // F_GETLK
        case 36: {  // F_OFD_GETLK
            // Advisory record locks are not enforced: report "unlocked".
            u16 type = 2;  // F_UNLCK
            return copy_to_user(reinterpret_cast<void*>(arg), &type, 2) ? 0 : -EFAULT;
        }
        case 6:
        case 7:
        case 37:
        case 38:
            return 0;  // F_SETLK / F_SETLKW / OFD variants: always granted
        case 8:   // F_SETOWN
        case 10:  // F_SETSIG
            return 0;
        case 9:   // F_GETOWN
        case 11:  // F_GETSIG
            return 0;
        case 1031:  // F_SETPIPE_SZ
            return arg < 65536 ? 65536 : (i64)arg;
        case 1032:  // F_GETPIPE_SZ
            return 65536;
        case 1033:  // F_ADD_SEALS
            return 0;
        case 1034:  // F_GET_SEALS
            return 0;
    }
    return -EINVAL;
}

i64 sys_ioctl(int fd, u32 cmd, u64 arg) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    switch (cmd) {
        case 0x5421: {  // FIONBIO
            int v;
            if (!copy_from_user(&v, reinterpret_cast<void*>(arg), 4)) return -EFAULT;
            if (v) f->flags |= O_NONBLOCK;
            else f->flags &= ~O_NONBLOCK;
            return 0;
        }
        case 0x5451:    // FIOCLEX
        case 0x5450: {  // FIONCLEX
            FdTable* t = current_process()->files;
            MutexGuard g(t->lock);
            if ((usize)fd < t->fds.size()) t->fds[fd].cloexec = cmd == 0x5451;
            return 0;
        }
        case 0x5452:  // FIOASYNC
            return 0;
        case 0x541B: {  // FIONREAD on regular files
            if (f->inode && S_ISREG(f->inode->mode)) {
                int v = f->pos < f->inode->size ? (int)(f->inode->size - f->pos) : 0;
                return copy_to_user(reinterpret_cast<void*>(arg), &v, 4) ? 0 : -EFAULT;
            }
            break;
        }
    }
    return f->ioctl(cmd, arg);
}

i64 sys_pipe2(int* ufds, u32 flags) {
    if (flags & ~(O_CLOEXEC | O_NONBLOCK | O_DIRECT)) return -EINVAL;
    RefPtr<File> rd, wr;
    i64 r = pipe_create(&rd, &wr, flags);
    if (r < 0) return r;
    i64 a = fd_install(rd, flags & O_CLOEXEC);
    if (a < 0) return a;
    i64 b = fd_install(wr, flags & O_CLOEXEC);
    if (b < 0) {
        current_process()->files->close((int)a);
        return b;
    }
    int fds[2] = {(int)a, (int)b};
    if (!copy_to_user(ufds, fds, sizeof(fds))) {
        current_process()->files->close((int)a);
        current_process()->files->close((int)b);
        return -EFAULT;
    }
    return 0;
}
i64 sys_pipe(int* ufds) { return sys_pipe2(ufds, 0); }

// ---- stat ----------------------------------------------------------------------------------
struct LinuxStat {
    u64 dev, ino, nlink;
    u32 mode, uid, gid, pad0;
    u64 rdev;
    i64 size, blksize, blocks;
    u64 atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
    i64 unused[3];
};
static_assert(sizeof(LinuxStat) == 144);

void fill_stat(const KStat& k, LinuxStat* s) {
    memset(s, 0, sizeof(*s));
    s->dev = k.dev;
    s->ino = k.ino;
    s->nlink = k.nlink;
    s->mode = k.mode;
    s->uid = k.uid;
    s->gid = k.gid;
    s->rdev = k.rdev;
    s->size = k.size;
    s->blksize = k.blksize;
    s->blocks = k.blocks;
    s->atime = (u64)k.atime.sec;
    s->atime_nsec = (u64)k.atime.nsec;
    s->mtime = (u64)k.mtime.sec;
    s->mtime_nsec = (u64)k.mtime.nsec;
    s->ctime = (u64)k.ctime.sec;
    s->ctime_nsec = (u64)k.ctime.nsec;
}

// Resolves (dirfd, path, flags) for the stat family / *at calls.
i64 resolve_at(int dirfd, const char* upath, u32 atflags, Path* out, bool follow_default = true) {
    String path;
    i64 r = get_path(upath, &path, atflags & AT_EMPTY_PATH);
    if (r < 0) return r;
    Path base;
    if (path.empty() || path[0] != '/') {
        r = dirfd_base(dirfd, &base);
        if (r < 0) return r;
    }
    if (path.empty()) {
        if (dirfd == AT_FDCWD) return vfs::resolve(Path(), ".", 0, out);
        RefPtr<File> f = fd_get(dirfd);
        if (!f) return -EBADF;
        if (!f->path.valid()) return -ENOENT;
        *out = f->path;
        return 0;
    }
    u32 lf = 0;
    if (follow_default && !(atflags & AT_SYMLINK_NOFOLLOW)) lf |= vfs::LOOKUP_FOLLOW;
    if (!follow_default && (atflags & AT_SYMLINK_FOLLOW)) lf |= vfs::LOOKUP_FOLLOW;
    return vfs::resolve(base, path.view(), lf, out);
}

i64 stat_path(int dirfd, const char* upath, u32 flags, LinuxStat* ust) {
    Path p;
    i64 r = resolve_at(dirfd, upath, flags, &p);
    if (r < 0) return r;
    KStat k;
    vfs::stat_inode(p.inode(), &k);
    LinuxStat s;
    fill_stat(k, &s);
    return copy_to_user(ust, &s, sizeof(s)) ? 0 : -EFAULT;
}

i64 sys_stat(const char* path, LinuxStat* st) { return stat_path(AT_FDCWD, path, 0, st); }
i64 sys_lstat(const char* path, LinuxStat* st) { return stat_path(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, st); }
i64 sys_newfstatat(int dirfd, const char* path, LinuxStat* st, u32 flags) { return stat_path(dirfd, path, flags, st); }

i64 fstat_file(File* f, KStat* k) {
    if (f->inode) {
        vfs::stat_inode(f->inode, k);
        return 0;
    }
    // Anonymous files (pipes, sockets, event objects).
    memset(k, 0, sizeof(*k));
    k->mode = S_IFIFO | 0600;
    k->nlink = 1;
    k->blksize = 4096;
    return 0;
}

i64 sys_fstat(int fd, LinuxStat* st) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    KStat k;
    fstat_file(f.get(), &k);
    LinuxStat s;
    fill_stat(k, &s);
    return copy_to_user(st, &s, sizeof(s)) ? 0 : -EFAULT;
}

i64 sys_statx(int dirfd, const char* upath, u32 flags, u32 mask, u8* ubuf) {
    KStat k;
    String path;
    i64 r = get_path(upath, &path, flags & AT_EMPTY_PATH);
    if (r < 0) return r;
    if (path.empty() && dirfd != AT_FDCWD) {
        RefPtr<File> f = fd_get(dirfd);
        if (!f) return -EBADF;
        fstat_file(f.get(), &k);
    } else {
        Path p;
        r = resolve_at(dirfd, upath, flags, &p);
        if (r < 0) return r;
        vfs::stat_inode(p.inode(), &k);
    }
    (void)mask;
    u8 b[256];
    memset(b, 0, sizeof(b));
    auto put32 = [&](usize off, u32 v) { memcpy(b + off, &v, 4); };
    auto put64 = [&](usize off, u64 v) { memcpy(b + off, &v, 8); };
    auto put16 = [&](usize off, u16 v) { memcpy(b + off, &v, 2); };
    put32(0, 0x7ff);  // STATX_BASIC_STATS
    put32(4, (u32)k.blksize);
    put32(16, k.nlink);
    put32(20, k.uid);
    put32(24, k.gid);
    put16(28, (u16)k.mode);
    put64(32, k.ino);
    put64(40, (u64)k.size);
    put64(48, (u64)k.blocks);
    auto ts = [&](usize off, const Timespec& t) {
        put64(off, (u64)t.sec);
        put32(off + 8, (u32)t.nsec);
    };
    ts(64, k.atime);
    ts(80, k.ctime);  // btime: not tracked, use ctime
    ts(96, k.ctime);
    ts(112, k.mtime);
    put32(128, dev_major((u32)k.rdev));
    put32(132, dev_minor((u32)k.rdev));
    put32(136, dev_major((u32)k.dev));
    put32(140, dev_minor((u32)k.dev));
    return copy_to_user(ubuf, b, sizeof(b)) ? 0 : -EFAULT;
}

i64 do_access(int dirfd, const char* upath, int mode, u32 flags) {
    if (mode & ~7) return -EINVAL;
    Path p;
    i64 r = resolve_at(dirfd, upath, flags & (AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH), &p);
    if (r < 0) return r;
    if (!mode) return 0;
    return vfs::check_access(p.inode(), (u32)mode);
}
i64 sys_access(const char* path, int mode) { return do_access(AT_FDCWD, path, mode, 0); }
i64 sys_faccessat(int dirfd, const char* path, int mode) { return do_access(dirfd, path, mode, 0); }
i64 sys_faccessat2(int dirfd, const char* path, int mode, u32 flags) { return do_access(dirfd, path, mode, flags); }

// ---- directories ---------------------------------------------------------------------------
struct DentCtx {
    u8* buf;
    usize cap, used;
    File* f;
    bool old_format;
};

bool dent_emit(void* vctx, StringView name, u64 ino, u8 type) {
    auto* c = static_cast<DentCtx*>(vctx);
    usize reclen;
    if (c->old_format) reclen = nstd::align_up(8 + 8 + 2 + name.size() + 2, (usize)8);
    else reclen = nstd::align_up(8 + 8 + 2 + 1 + name.size() + 1, (usize)8);
    if (c->used + reclen > c->cap) return false;
    u8* e = c->buf + c->used;
    memset(e, 0, reclen);
    u64 off = c->f->pos + 1;
    memcpy(e, &ino, 8);
    memcpy(e + 8, &off, 8);
    u16 rl = (u16)reclen;
    memcpy(e + 16, &rl, 2);
    if (c->old_format) {
        memcpy(e + 18, name.data(), name.size());
        e[reclen - 1] = type;
    } else {
        e[18] = type;
        memcpy(e + 19, name.data(), name.size());
    }
    c->used += reclen;
    return true;
}

i64 do_getdents(int fd, void* udirp, usize count, bool old_format) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!f->inode || !S_ISDIR(f->inode->mode)) return -ENOTDIR;
    if (count > 65536) count = 65536;
    u8* kbuf = static_cast<u8*>(kmalloc(count));
    if (!kbuf) return -ENOMEM;
    DentCtx c{kbuf, count, 0, f.get(), old_format};
    i64 r = f->readdir(dent_emit, &c);
    if (r >= 0) {
        if (c.used == 0 && r == 0) r = 0;
        else if (c.used == 0) r = -EINVAL;
        else r = copy_to_user(udirp, kbuf, c.used) ? (i64)c.used : -EFAULT;
    }
    kfree(kbuf);
    return r;
}

i64 sys_getdents64(int fd, void* dirp, usize count) { return do_getdents(fd, dirp, count, false); }
i64 sys_getdents(int fd, void* dirp, usize count) { return do_getdents(fd, dirp, count, true); }

i64 sys_getcwd(char* ubuf, usize size) {
    Process* p = current_process();
    Path root, cwd;
    {
        bool irq = p->fs->lock.lock();
        root = p->fs->root;
        cwd = p->fs->cwd;
        p->fs->lock.unlock(irq);
    }
    String s;
    i64 r = vfs::path_of(cwd, root, &s);
    if (r < 0) return r;
    if (s.size() + 1 > size) return -ERANGE;
    if (!copy_to_user(ubuf, s.c_str(), s.size() + 1)) return -EFAULT;
    return (i64)(s.size() + 1);
}

i64 set_cwd(const Path& p) {
    if (!S_ISDIR(p.inode()->mode)) return -ENOTDIR;
    i64 r = vfs::check_access(p.inode(), 1);
    if (r < 0) return r;
    FsContext* fs = current_process()->fs;
    Path old;
    bool irq = fs->lock.lock();
    old = fs->cwd;
    fs->cwd = p;
    fs->lock.unlock(irq);
    return 0;
}

i64 sys_chdir(const char* upath) {
    String path;
    i64 r = get_path(upath, &path);
    if (r < 0) return r;
    Path p;
    r = vfs::resolve(Path(), path.view(), vfs::LOOKUP_FOLLOW | vfs::LOOKUP_DIRECTORY, &p);
    if (r < 0) return r;
    return set_cwd(p);
}

i64 sys_fchdir(int fd) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!f->path.valid()) return -ENOTDIR;
    return set_cwd(f->path);
}

i64 sys_chroot(const char* upath) {
    if (current_process()->cred.euid != 0) return -EPERM;
    String path;
    i64 r = get_path(upath, &path);
    if (r < 0) return r;
    Path p;
    r = vfs::resolve(Path(), path.view(), vfs::LOOKUP_FOLLOW | vfs::LOOKUP_DIRECTORY, &p);
    if (r < 0) return r;
    FsContext* fs = current_process()->fs;
    bool irq = fs->lock.lock();
    fs->root = p;
    fs->lock.unlock(irq);
    return 0;
}

i64 path_and_base(int dirfd, const char* upath, String* path, Path* base) {
    i64 r = get_path(upath, path);
    if (r < 0) return r;
    if ((*path)[0] != '/') return dirfd_base(dirfd, base);
    *base = Path();
    return 0;
}

i64 sys_mkdirat(int dirfd, const char* upath, u32 mode) {
    String path;
    Path base;
    i64 r = path_and_base(dirfd, upath, &path, &base);
    if (r < 0) return r;
    return vfs::mkdir(base, path.view(), mode);
}
i64 sys_mkdir(const char* path, u32 mode) { return sys_mkdirat(AT_FDCWD, path, mode); }

i64 sys_mknodat(int dirfd, const char* upath, u32 mode, u32 dev) {
    String path;
    Path base;
    i64 r = path_and_base(dirfd, upath, &path, &base);
    if (r < 0) return r;
    u32 type = mode & S_IFMT;
    if (type == 0) mode |= S_IFREG;
    if ((S_ISCHR(mode) || S_ISBLK(mode)) && current_process()->cred.euid != 0) return -EPERM;
    if (S_ISREG(mode)) {
        RefPtr<File> f;
        r = vfs::open(base, path.view(), O_CREAT | O_EXCL | O_WRONLY, mode & 07777, &f);
        return r < 0 ? r : 0;
    }
    return vfs::mknod(base, path.view(), mode, dev);
}
i64 sys_mknod(const char* path, u32 mode, u32 dev) { return sys_mknodat(AT_FDCWD, path, mode, dev); }

i64 sys_unlinkat(int dirfd, const char* upath, u32 flags) {
    if (flags & ~AT_REMOVEDIR) return -EINVAL;
    String path;
    Path base;
    i64 r = path_and_base(dirfd, upath, &path, &base);
    if (r < 0) return r;
    return (flags & AT_REMOVEDIR) ? vfs::rmdir(base, path.view()) : vfs::unlink(base, path.view());
}
i64 sys_unlink(const char* path) { return sys_unlinkat(AT_FDCWD, path, 0); }
i64 sys_rmdir(const char* path) { return sys_unlinkat(AT_FDCWD, path, AT_REMOVEDIR); }

i64 sys_renameat2(int odirfd, const char* uold, int ndirfd, const char* unew, u32 flags) {
    String op, np;
    Path ob, nb;
    i64 r = path_and_base(odirfd, uold, &op, &ob);
    if (r < 0) return r;
    r = path_and_base(ndirfd, unew, &np, &nb);
    if (r < 0) return r;
    return vfs::rename(ob, op.view(), nb, np.view(), flags);
}
i64 sys_renameat(int od, const char* o, int nd, const char* n) { return sys_renameat2(od, o, nd, n, 0); }
i64 sys_rename(const char* o, const char* n) { return sys_renameat2(AT_FDCWD, o, AT_FDCWD, n, 0); }

i64 sys_linkat(int odirfd, const char* uold, int ndirfd, const char* unew, u32 flags) {
    String op, np;
    Path ob, nb;
    i64 r = path_and_base(odirfd, uold, &op, &ob);
    if (r < 0) return r;
    r = path_and_base(ndirfd, unew, &np, &nb);
    if (r < 0) return r;
    return vfs::link(ob, op.view(), nb, np.view(), flags);
}
i64 sys_link(const char* o, const char* n) { return sys_linkat(AT_FDCWD, o, AT_FDCWD, n, 0); }

i64 sys_symlinkat(const char* utarget, int dirfd, const char* upath) {
    String target, path;
    Path base;
    i64 r = get_path(utarget, &target);
    if (r < 0) return r;
    r = path_and_base(dirfd, upath, &path, &base);
    if (r < 0) return r;
    return vfs::symlink(target.view(), base, path.view());
}
i64 sys_symlink(const char* t, const char* p) { return sys_symlinkat(t, AT_FDCWD, p); }

i64 sys_readlinkat(int dirfd, const char* upath, char* ubuf, int size) {
    if (size <= 0) return -EINVAL;
    String path;
    Path base;
    i64 r = get_path(upath, &path, true);
    if (r < 0) return r;
    if (path.empty() || path[0] != '/') {
        r = dirfd_base(dirfd, &base);
        if (r < 0) return r;
    }
    char* kbuf = static_cast<char*>(kmalloc(4096));
    if (!kbuf) return -ENOMEM;
    usize cap = (usize)size < 4096 ? (usize)size : 4096;
    if (path.empty()) {
        Inode* ino = base.inode();
        r = (ino && S_ISLNK(ino->mode)) ? ino->readlink(kbuf, cap) : -ENOENT;
    } else {
        r = vfs::readlink(base, path.view(), kbuf, cap);
    }
    if (r > 0 && !copy_to_user(ubuf, kbuf, (usize)r)) r = -EFAULT;
    kfree(kbuf);
    return r;
}
i64 sys_readlink(const char* path, char* buf, int size) { return sys_readlinkat(AT_FDCWD, path, buf, size); }

// ---- attributes --------------------------------------------------------------------------------
bool owner_or_root(Inode* ino) {
    const Credentials& c = current_process()->cred;
    return c.fsuid == 0 || c.fsuid == ino->uid;
}

i64 chmod_inode(Inode* ino, u32 mode) {
    if (!owner_or_root(ino)) return -EPERM;
    MutexGuard g(ino->lock);
    ino->mode = (ino->mode & S_IFMT) | (mode & 07777);
    ino->ctime = now_timespec();
    return 0;
}

i64 chown_inode(Inode* ino, u32 uid, u32 gid) {
    const Credentials& c = current_process()->cred;
    if (c.euid != 0) {
        if (uid != (u32)-1 && uid != ino->uid) return -EPERM;
        if (gid != (u32)-1 && c.fsuid != ino->uid) return -EPERM;
    }
    MutexGuard g(ino->lock);
    if (uid != (u32)-1) ino->uid = uid;
    if (gid != (u32)-1) ino->gid = gid;
    if (!S_ISDIR(ino->mode)) ino->mode &= ~(S_ISUID | S_ISGID);
    ino->ctime = now_timespec();
    return 0;
}

i64 sys_fchmodat(int dirfd, const char* path, u32 mode) {
    Path p;
    i64 r = resolve_at(dirfd, path, 0, &p);
    if (r < 0) return r;
    return chmod_inode(p.inode(), mode);
}
i64 sys_chmod(const char* path, u32 mode) { return sys_fchmodat(AT_FDCWD, path, mode); }
i64 sys_fchmod(int fd, u32 mode) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!f->inode) return -EINVAL;
    return chmod_inode(f->inode, mode);
}
i64 sys_fchownat(int dirfd, const char* path, u32 uid, u32 gid, u32 flags) {
    Path p;
    i64 r = resolve_at(dirfd, path, flags, &p);
    if (r < 0) return r;
    return chown_inode(p.inode(), uid, gid);
}
i64 sys_chown(const char* path, u32 uid, u32 gid) { return sys_fchownat(AT_FDCWD, path, uid, gid, 0); }
i64 sys_lchown(const char* path, u32 uid, u32 gid) {
    return sys_fchownat(AT_FDCWD, path, uid, gid, AT_SYMLINK_NOFOLLOW);
}
i64 sys_fchown(int fd, u32 uid, u32 gid) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!f->inode) return -EINVAL;
    return chown_inode(f->inode, uid, gid);
}

i64 sys_umask(u32 mask) {
    Process* p = current_process();
    u32 old = p->umask_;
    p->umask_ = mask & 0777;
    return old;
}

i64 truncate_inode(Inode* ino, i64 len) {
    if (len < 0) return -EINVAL;
    if (S_ISDIR(ino->mode)) return -EISDIR;
    if (!S_ISREG(ino->mode)) return -EINVAL;
    return ino->truncate((u64)len);
}

i64 sys_truncate(const char* upath, i64 len) {
    Path p;
    i64 r = resolve_at(AT_FDCWD, upath, 0, &p);
    if (r < 0) return r;
    r = vfs::check_access(p.inode(), 2);
    if (r < 0) return r;
    return truncate_inode(p.inode(), len);
}

i64 sys_ftruncate(int fd, i64 len) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!f->writable()) return -EINVAL;
    if (!f->inode) return -EINVAL;
    if (len < 0) return -EINVAL;
    return f->truncate((u64)len);
}

i64 sys_fallocate(int fd, int mode, i64 off, i64 len) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!f->writable() || !f->inode || !S_ISREG(f->inode->mode)) return -EBADF;
    if (off < 0 || len <= 0) return -EINVAL;
    if (mode != 0 && mode != 1) return -EOPNOTSUPP;  // 1 = FALLOC_FL_KEEP_SIZE
    if (mode == 0 && (u64)(off + len) > f->inode->size) return f->truncate((u64)(off + len));
    return 0;
}

i64 sys_fsync(int fd) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    return f->fsync();
}
i64 sys_sync() { return 0; }
i64 sys_syncfs(int fd) { return fd_get(fd) ? 0 : -EBADF; }

i64 statfs_path(const Path& p, void* ubuf) {
    u8 buf[120];
    SuperBlock* sb = p.mnt ? p.mnt->sb : (p.inode() ? p.inode()->sb : nullptr);
    if (!sb) return -ENOSYS;
    sb->statfs(buf);
    return copy_to_user(ubuf, buf, sizeof(buf)) ? 0 : -EFAULT;
}

i64 sys_statfs(const char* upath, void* ubuf) {
    Path p;
    i64 r = resolve_at(AT_FDCWD, upath, 0, &p);
    if (r < 0) return r;
    return statfs_path(p, ubuf);
}

i64 sys_fstatfs(int fd, void* ubuf) {
    RefPtr<File> f = fd_get(fd);
    if (!f) return -EBADF;
    if (!f->path.valid()) {
        u8 buf[120];
        memset(buf, 0, sizeof(buf));
        u64 magic = 0x50495045;  // PIPEFS_MAGIC
        memcpy(buf, &magic, 8);
        return copy_to_user(ubuf, buf, sizeof(buf)) ? 0 : -EFAULT;
    }
    return statfs_path(f->path, ubuf);
}

// ---- times ------------------------------------------------------------------------------------
constexpr i64 UTIME_NOW = (1l << 30) - 1, UTIME_OMIT = (1l << 30) - 2;

i64 set_times(Inode* ino, const Timespec* ts) {
    Timespec now = now_timespec();
    bool explicit_time = ts && !(ts[0].nsec == UTIME_NOW && ts[1].nsec == UTIME_NOW);
    if (explicit_time ? !owner_or_root(ino) : (!owner_or_root(ino) && vfs::check_access(ino, 2) < 0)) return -EPERM;
    MutexGuard g(ino->lock);
    if (!ts) {
        ino->atime = ino->mtime = now;
    } else {
        if (ts[0].nsec != UTIME_OMIT) ino->atime = ts[0].nsec == UTIME_NOW ? now : ts[0];
        if (ts[1].nsec != UTIME_OMIT) ino->mtime = ts[1].nsec == UTIME_NOW ? now : ts[1];
    }
    ino->ctime = now;
    return 0;
}

i64 sys_utimensat(int dirfd, const char* upath, const Timespec* uts, u32 flags) {
    Timespec ts[2];
    if (uts) {
        if (!copy_from_user(ts, uts, sizeof(ts))) return -EFAULT;
        for (auto& t : ts)
            if (t.nsec != UTIME_NOW && t.nsec != UTIME_OMIT && (t.nsec < 0 || t.nsec >= 1000000000)) return -EINVAL;
    }
    Inode* ino;
    Path p;
    RefPtr<File> f;
    if (!upath) {
        f = fd_get(dirfd);
        if (!f) return -EBADF;
        ino = f->inode;
        if (!ino) return -EINVAL;
    } else {
        i64 r = resolve_at(dirfd, upath, flags, &p);
        if (r < 0) return r;
        ino = p.inode();
    }
    return set_times(ino, uts ? ts : nullptr);
}

struct Timeval {
    i64 sec, usec;
};

i64 sys_futimesat(int dirfd, const char* upath, const Timeval* utv) {
    Timespec ts[2];
    if (utv) {
        Timeval tv[2];
        if (!copy_from_user(tv, utv, sizeof(tv))) return -EFAULT;
        for (int i = 0; i < 2; i++) ts[i] = Timespec{tv[i].sec, tv[i].usec * 1000};
    }
    Path p;
    i64 r = resolve_at(dirfd, upath, 0, &p);
    if (r < 0) return r;
    return set_times(p.inode(), utv ? ts : nullptr);
}
i64 sys_utimes(const char* path, const Timeval* tv) { return sys_futimesat(AT_FDCWD, path, tv); }
i64 sys_utime(const char* upath, const i64* ubuf) {
    Timespec ts[2];
    if (ubuf) {
        i64 b[2];
        if (!copy_from_user(b, ubuf, sizeof(b))) return -EFAULT;
        ts[0] = Timespec{b[0], 0};
        ts[1] = Timespec{b[1], 0};
    }
    Path p;
    i64 r = resolve_at(AT_FDCWD, upath, 0, &p);
    if (r < 0) return r;
    return set_times(p.inode(), ubuf ? ts : nullptr);
}

// ---- mounts --------------------------------------------------------------------------------------
i64 sys_mount(const char* usrc, const char* utarget, const char* utype, u64 flags, const void* udata) {
    if (current_process()->cred.euid != 0) return -EPERM;
    String src, target, type;
    i64 r = get_path(utarget, &target);
    if (r < 0) return r;
    if (usrc && get_path(usrc, &src, true) < 0) src = String();
    if (utype && get_path(utype, &type, true) < 0) type = String();
    char data[4096];
    data[0] = 0;
    if (udata) {
        i64 n = strncpy_from_user(data, static_cast<const char*>(udata), sizeof(data));
        if (n < 0) data[0] = 0;
    }
    constexpr u64 MS_RDONLY = 1, MS_REMOUNT = 32, MS_BIND = 4096, MS_REC = 16384, MS_PRIVATE = 1 << 18,
                  MS_SLAVE = 1 << 19, MS_SHARED = 1 << 20, MS_MOVE = 8192;
    if (flags & (MS_PRIVATE | MS_SLAVE | MS_SHARED)) return 0;  // propagation types: no-op
    if (flags & MS_MOVE) return -EINVAL;
    u32 kf = (u32)(flags & (MS_RDONLY | MS_REMOUNT | MS_BIND));
    (void)MS_REC;
    return vfs::mount(src.view(), Path(), target.view(), type.view(), kf, data);
}

i64 sys_umount2(const char* utarget, int flags) {
    if (current_process()->cred.euid != 0) return -EPERM;
    String target;
    i64 r = get_path(utarget, &target);
    if (r < 0) return r;
    return vfs::umount(Path(), target.view(), (u32)flags);
}

i64 sys_flock(int fd, int) { return fd_get(fd) ? 0 : -EBADF; }

// ---- data copying -------------------------------------------------------------------------------
i64 copy_between(File* in, File* out, i64* in_off, i64* out_off, usize count) {
    if (!in->readable() || !out->writable()) return -EBADF;
    if (count > MAX_RW) count = MAX_RW;
    u8* buf = static_cast<u8*>(kmalloc(65536));
    if (!buf) return -ENOMEM;
    i64 total = 0;
    while ((usize)total < count) {
        usize chunk = count - (usize)total < 65536 ? count - (usize)total : 65536;
        i64 r = do_read(in, UBuf::kernel(buf), chunk, in_off ? *in_off : -1);
        if (r <= 0) {
            if (r < 0 && !total) total = r;
            break;
        }
        if (in_off) *in_off += r;
        i64 w = do_write(out, UBuf::kernel(buf), (usize)r, out_off ? *out_off : -1);
        if (w < 0) {
            if (!total) total = w;
            break;
        }
        if (out_off) *out_off += w;
        total += w;
        if (w < r) break;
    }
    kfree(buf);
    return total;
}

i64 sys_sendfile(int out_fd, int in_fd, i64* uoff, usize count) {
    RefPtr<File> in = fd_get(in_fd), out = fd_get(out_fd);
    if (!in || !out) return -EBADF;
    if (uoff) {
        i64 off;
        if (!copy_from_user(&off, uoff, 8)) return -EFAULT;
        i64 r = copy_between(in.get(), out.get(), &off, nullptr, count);
        if (!copy_to_user(uoff, &off, 8)) return -EFAULT;
        return r;
    }
    return copy_between(in.get(), out.get(), nullptr, nullptr, count);
}

i64 sys_copy_file_range(int in_fd, i64* uin_off, int out_fd, i64* uout_off, usize count, u32 flags) {
    if (flags) return -EINVAL;
    RefPtr<File> in = fd_get(in_fd), out = fd_get(out_fd);
    if (!in || !out) return -EBADF;
    i64 ioff = 0, ooff = 0;
    if (uin_off && !copy_from_user(&ioff, uin_off, 8)) return -EFAULT;
    if (uout_off && !copy_from_user(&ooff, uout_off, 8)) return -EFAULT;
    i64 r = copy_between(in.get(), out.get(), uin_off ? &ioff : nullptr, uout_off ? &ooff : nullptr, count);
    if (uin_off && !copy_to_user(uin_off, &ioff, 8)) return -EFAULT;
    if (uout_off && !copy_to_user(uout_off, &ooff, 8)) return -EFAULT;
    return r;
}

i64 sys_memfd_create(const char* uname, u32 flags) {
    if (flags & ~7u) return -EINVAL;
    String name;
    i64 r = get_path(uname, &name, true);
    if (r < 0) return r;
    if (name.size() > 249) return -EINVAL;
    File* f = shmem_file_create(0);
    if (!f) return -ENOMEM;
    String an("/memfd:");
    an.append(name.view());
    an.append(" (deleted)");
    f->anon_name = an;
    return fd_install(RefPtr<File>::adopt(f), flags & 1);
}

}  // namespace

void register_fs() {
    set(0, &Wrap<sys_read>::call);
    set(1, &Wrap<sys_write>::call);
    set(2, &Wrap<sys_open>::call);
    set(3, &Wrap<sys_close>::call);
    set(4, &Wrap<sys_stat>::call);
    set(5, &Wrap<sys_fstat>::call);
    set(6, &Wrap<sys_lstat>::call);
    set(8, &Wrap<sys_lseek>::call);
    set(16, &Wrap<sys_ioctl>::call);
    set(17, &Wrap<sys_pread64>::call);
    set(18, &Wrap<sys_pwrite64>::call);
    set(19, &Wrap<sys_readv>::call);
    set(20, &Wrap<sys_writev>::call);
    set(21, &Wrap<sys_access>::call);
    set(22, &Wrap<sys_pipe>::call);
    set(32, &Wrap<sys_dup>::call);
    set(33, &Wrap<sys_dup2>::call);
    set(40, &Wrap<sys_sendfile>::call);
    set(72, &Wrap<sys_fcntl>::call);
    set(73, &Wrap<sys_flock>::call);
    set(74, &Wrap<sys_fsync>::call);
    set(75, &Wrap<sys_fsync>::call);  // fdatasync
    set(76, &Wrap<sys_truncate>::call);
    set(77, &Wrap<sys_ftruncate>::call);
    set(78, &Wrap<sys_getdents>::call);
    set(79, &Wrap<sys_getcwd>::call);
    set(80, &Wrap<sys_chdir>::call);
    set(81, &Wrap<sys_fchdir>::call);
    set(82, &Wrap<sys_rename>::call);
    set(83, &Wrap<sys_mkdir>::call);
    set(84, &Wrap<sys_rmdir>::call);
    set(85, &Wrap<sys_creat>::call);
    set(86, &Wrap<sys_link>::call);
    set(87, &Wrap<sys_unlink>::call);
    set(88, &Wrap<sys_symlink>::call);
    set(89, &Wrap<sys_readlink>::call);
    set(90, &Wrap<sys_chmod>::call);
    set(91, &Wrap<sys_fchmod>::call);
    set(92, &Wrap<sys_chown>::call);
    set(93, &Wrap<sys_fchown>::call);
    set(94, &Wrap<sys_lchown>::call);
    set(95, &Wrap<sys_umask>::call);
    set(132, &Wrap<sys_utime>::call);
    set(133, &Wrap<sys_mknod>::call);
    set(137, &Wrap<sys_statfs>::call);
    set(138, &Wrap<sys_fstatfs>::call);
    set(161, &Wrap<sys_chroot>::call);
    set(162, &Wrap<sys_sync>::call);
    set(165, &Wrap<sys_mount>::call);
    set(166, &Wrap<sys_umount2>::call);
    set(217, &Wrap<sys_getdents64>::call);
    set(235, &Wrap<sys_utimes>::call);
    set(257, &Wrap<sys_openat>::call);
    set(258, &Wrap<sys_mkdirat>::call);
    set(259, &Wrap<sys_mknodat>::call);
    set(260, &Wrap<sys_fchownat>::call);
    set(261, &Wrap<sys_futimesat>::call);
    set(262, &Wrap<sys_newfstatat>::call);
    set(263, &Wrap<sys_unlinkat>::call);
    set(264, &Wrap<sys_renameat>::call);
    set(265, &Wrap<sys_linkat>::call);
    set(266, &Wrap<sys_symlinkat>::call);
    set(267, &Wrap<sys_readlinkat>::call);
    set(268, &Wrap<sys_fchmodat>::call);
    set(269, &Wrap<sys_faccessat>::call);
    set(280, &Wrap<sys_utimensat>::call);
    set(285, &Wrap<sys_fallocate>::call);
    set(292, &Wrap<sys_dup3>::call);
    set(293, &Wrap<sys_pipe2>::call);
    set(295, &Wrap<sys_preadv>::call);
    set(296, &Wrap<sys_pwritev>::call);
    set(306, &Wrap<sys_syncfs>::call);
    set(316, &Wrap<sys_renameat2>::call);
    set(319, &Wrap<sys_memfd_create>::call);
    set(326, &Wrap<sys_copy_file_range>::call);
    set(327, &Wrap<sys_preadv2>::call);
    set(328, &Wrap<sys_pwritev2>::call);
    set(332, &Wrap<sys_statx>::call);
    set(436, &Wrap<sys_close_range>::call);
    set(437, &Wrap<sys_openat2>::call);
    set(439, &Wrap<sys_faccessat2>::call);
}

}  // namespace sys
