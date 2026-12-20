// Per-process file descriptor tables and filesystem contexts.
#include <kernel/log.h>
#include <kernel/vfs.h>

using nstd::RefPtr;
using namespace err;

i64 FdTable::alloc(RefPtr<File> f, bool cloexec, int min_fd, int limit) {
    MutexGuard g(lock);
    if (min_fd < 0) return -EINVAL;
    for (int fd = min_fd; fd < limit; fd++) {
        if ((usize)fd >= fds.size()) {
            if (!fds.resize((usize)fd + 1)) return -ENOMEM;
        }
        if (!fds[fd].file) {
            fds[fd].file = nstd::move(f);
            fds[fd].cloexec = cloexec;
            return fd;
        }
    }
    return -EMFILE;
}

RefPtr<File> FdTable::get(int fd) {
    MutexGuard g(lock);
    if (fd < 0 || (usize)fd >= fds.size()) return nullptr;
    return fds[fd].file;
}

i64 FdTable::close(int fd) {
    RefPtr<File> f;
    {
        MutexGuard g(lock);
        if (fd < 0 || (usize)fd >= fds.size() || !fds[fd].file) return -EBADF;
        f = nstd::move(fds[fd].file);
        fds[fd].file = nullptr;
        fds[fd].cloexec = false;
    }
    return 0;  // the file is released when `f` goes out of scope (outside the lock)
}

i64 FdTable::dup2(int oldfd, int newfd, bool cloexec, int limit) {
    if (newfd < 0 || newfd >= limit) return -EBADF;
    RefPtr<File> old;
    {
        MutexGuard g(lock);
        if (oldfd < 0 || (usize)oldfd >= fds.size() || !fds[oldfd].file) return -EBADF;
        if ((usize)newfd >= fds.size() && !fds.resize((usize)newfd + 1)) return -ENOMEM;
        old = nstd::move(fds[newfd].file);
        fds[newfd].file = fds[oldfd].file;
        fds[newfd].cloexec = cloexec;
    }
    return newfd;
}

FdTable* FdTable::clone() {
    auto* t = new FdTable();
    if (!t) return nullptr;
    MutexGuard g(lock);
    if (!t->fds.resize(fds.size())) {
        delete t;
        return nullptr;
    }
    for (usize i = 0; i < fds.size(); i++) t->fds[i] = fds[i];
    return t;
}

void FdTable::close_on_exec() {
    nstd::Vector<RefPtr<File>> dropped;
    MutexGuard g(lock);
    for (usize i = 0; i < fds.size(); i++) {
        if (fds[i].file && fds[i].cloexec) {
            dropped.push_back(nstd::move(fds[i].file));
            fds[i].file = nullptr;
            fds[i].cloexec = false;
        }
    }
}

void FdTable::close_all() {
    nstd::Vector<Entry> old;
    {
        MutexGuard g(lock);
        old = nstd::move(fds);
        fds = nstd::Vector<Entry>();
    }
}
