// VFS core: default inode/file operations, dentry cache, path resolution,
// mounts and the namespace operations used by system calls.
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/time.h>
#include <kernel/vfs.h>

extern "C" void* memcpy(void*, const void*, size_t);
extern "C" void* memset(void*, int, size_t);

using nstd::RefPtr;
using nstd::String;
using nstd::StringView;
using namespace err;

i64 fifo_open(Inode* ino, u32 flags, File** out);  // pipe.cpp

Timespec now_timespec() {
    u64 ns = time::realtime_ns();
    return {(i64)(ns / time::NS_PER_SEC), (i64)(ns % time::NS_PER_SEC)};
}

// ---- Inode defaults ------------------------------------------------------------

Inode::Inode(SuperBlock* sb_, u64 ino_, u32 mode_) : sb(sb_), ino(ino_), mode(mode_) {
    atime = mtime = ctime = now_timespec();
}
Inode::~Inode() {}
void Inode::put() {
    if (__atomic_sub_fetch(&refs, 1, __ATOMIC_ACQ_REL) == 0) delete this;
}
i64 Inode::lookup(StringView, Inode**) { return S_ISDIR(mode) ? -ENOENT : -ENOTDIR; }
i64 Inode::create(StringView, u32, u32, u32, Inode**) { return S_ISDIR(mode) ? -EACCES : -ENOTDIR; }
i64 Inode::mkdir(StringView, u32, u32, u32) { return S_ISDIR(mode) ? -EACCES : -ENOTDIR; }
i64 Inode::mknod(StringView, u32, u32, u32, u32) { return S_ISDIR(mode) ? -EACCES : -ENOTDIR; }
i64 Inode::symlink(StringView, StringView, u32, u32) { return S_ISDIR(mode) ? -EACCES : -ENOTDIR; }
i64 Inode::link(StringView, Inode*) { return S_ISDIR(mode) ? -EACCES : -ENOTDIR; }
i64 Inode::unlink(StringView) { return S_ISDIR(mode) ? -EACCES : -ENOTDIR; }
i64 Inode::rmdir(StringView) { return S_ISDIR(mode) ? -EACCES : -ENOTDIR; }
i64 Inode::rename(StringView, Inode*, StringView) { return S_ISDIR(mode) ? -EACCES : -ENOTDIR; }
i64 Inode::readdir(u64*, DirEmit, void*) { return -ENOTDIR; }
i64 Inode::readlink(char*, usize) { return -EINVAL; }
i64 Inode::follow_link(Path*) { return -EINVAL; }
i64 Inode::read(u64, UBuf, usize) { return S_ISDIR(mode) ? -EISDIR : -EINVAL; }
i64 Inode::write(u64, UBuf, usize) { return S_ISDIR(mode) ? -EISDIR : -EINVAL; }
i64 Inode::truncate(u64) { return S_ISDIR(mode) ? -EISDIR : -EINVAL; }
i64 Inode::fault_page(u64, PageRef*) { return -ENODEV; }

class PathFile : public File {
public:
    i64 read(UBuf, usize, u64*) override { return -EBADF; }
    i64 write(UBuf, usize, u64*) override { return -EBADF; }
    i64 readdir(DirEmit, void*) override { return -EBADF; }
    bool can_mmap() const override { return false; }
};

i64 Inode::open(u32 flags, File** out) {
    if (S_ISCHR(mode) || S_ISBLK(mode)) return open_chrdev(this, flags, out);
    if (S_ISFIFO(mode)) return fifo_open(this, flags, out);
    if (S_ISSOCK(mode)) return -ENXIO;
    *out = new InodeFile();
    return *out ? 0 : -ENOMEM;
}

void Inode::stat(KStat* st) {
    memset(st, 0, sizeof(*st));
    st->dev = sb ? sb->dev : 0;
    st->ino = ino;
    st->mode = mode;
    st->nlink = nlink;
    st->uid = uid;
    st->gid = gid;
    st->rdev = rdev;
    st->size = (i64)size;
    st->blksize = 4096;
    st->blocks = (i64)((size + 511) / 512);
    st->atime = atime;
    st->mtime = mtime;
    st->ctime = ctime;
}

i64 SuperBlock::statfs(void* out) {
    // struct statfs (x86-64): f_type, f_bsize, f_blocks, f_bfree, f_bavail,
    // f_files, f_ffree, f_fsid[2], f_namelen, f_frsize, f_flags, f_spare[4]
    u64* s = static_cast<u64*>(out);
    memset(s, 0, 120);
    s[0] = 0x01021994;  // TMPFS_MAGIC
    s[1] = block_size;
    s[2] = pmm::total_pages();
    s[3] = pmm::free_page_count();
    s[4] = pmm::free_page_count();
    s[5] = 1 << 20;
    s[6] = 1 << 19;
    s[8] = 255;
    s[9] = block_size;
    return 0;
}

// ---- File defaults ---------------------------------------------------------------

File::~File() {
    if (inode) inode->put();
}
i64 File::read(UBuf, usize, u64*) { return -EINVAL; }
i64 File::write(UBuf, usize, u64*) { return -EINVAL; }
i64 File::ioctl(u32, u64) { return -ENOTTY; }
u32 File::poll(PollTable*) { return POLLIN | POLLOUT | POLLRDNORM | POLLWRNORM; }
i64 File::readdir(DirEmit, void*) { return -ENOTDIR; }
i64 File::fault_page(u64 index, PageRef* out) { return inode ? inode->fault_page(index, out) : -ENODEV; }
i64 File::truncate(u64) { return -EINVAL; }

i64 File::seek(i64 off, int whence) {
    if (is_stream()) return -ESPIPE;
    MutexGuard g(pos_lock);
    i64 base;
    switch (whence) {
        case 0: base = 0; break;                                  // SEEK_SET
        case 1: base = (i64)pos; break;                           // SEEK_CUR
        case 2: base = inode ? (i64)inode->size : 0; break;       // SEEK_END
        case 3: base = 0; break;                                  // SEEK_DATA
        case 4: base = inode ? (i64)inode->size : 0; off = 0; break;  // SEEK_HOLE
        default: return -EINVAL;
    }
    i64 n = base + off;
    if (n < 0) return -EINVAL;
    pos = (u64)n;
    return n;
}

i64 InodeFile::read(UBuf buf, usize n, u64* pos) {
    if (S_ISDIR(inode->mode)) return -EISDIR;
    i64 r = inode->read(*pos, buf, n);
    if (r > 0) *pos += (u64)r;
    return r;
}

i64 InodeFile::write(UBuf buf, usize n, u64* pos) {
    if (flags & O_APPEND) *pos = inode->size;
    i64 r = inode->write(*pos, buf, n);
    if (r > 0) *pos += (u64)r;
    return r;
}

i64 InodeFile::readdir(DirEmit emit, void* ctx) {
    MutexGuard g(pos_lock);
    u64 p = pos;
    i64 r = inode->readdir(&p, emit, ctx);
    pos = p;
    return r;
}

i64 InodeFile::fault_page(u64 index, PageRef* out) { return inode->fault_page(index, out); }
i64 InodeFile::truncate(u64 size) { return inode->truncate(size); }

// ---- dentries ----------------------------------------------------------------------

Dentry::~Dentry() {
    if (parent) {
        bool irq = parent->children_lock.lock();
        Dentry** e = parent->children.find(name.view());
        if (e && *e == this) parent->children.remove(name.view());
        parent->children_lock.unlock(irq);
    }
    if (inode) inode->put();
}

namespace vfs {

nstd::IntrusiveList<Mount, &Mount::node> g_mounts;
Mutex g_mount_lock;

namespace {

Mount* g_root_mount = nullptr;
constexpr u32 MS_RDONLY = 1, MS_REMOUNT = 32, MS_BIND = 4096;

void d_drop(Dentry* d) {
    if (!d || !d->parent) return;
    Dentry* p = d->parent.get();
    bool irq = p->children_lock.lock();
    Dentry** e = p->children.find(d->name.view());
    if (e && *e == d) p->children.remove(d->name.view());
    p->children_lock.unlock(irq);
}

i64 lookup_child(Dentry* parent, StringView name, RefPtr<Dentry>* out) {
    {
        bool irq = parent->children_lock.lock();
        Dentry** e = parent->children.find(name);
        Dentry* hit = (e && (*e)->try_ref()) ? *e : nullptr;
        parent->children_lock.unlock(irq);
        if (hit) {
            *out = RefPtr<Dentry>::adopt(hit);
            return 0;
        }
    }
    if (!parent->inode) return -ENOENT;
    Inode* ino = nullptr;
    i64 r = parent->inode->lookup(name, &ino);
    if (r < 0) return r;
    Dentry* d = new Dentry();
    d->name = String(name);
    d->parent = RefPtr<Dentry>(parent);
    d->inode = ino;
    d->sb = ino->sb;
    Dentry* existing = nullptr;
    {
        bool irq = parent->children_lock.lock();
        Dentry** e = parent->children.find(name);
        if (e && (*e)->try_ref()) existing = *e;
        else parent->children.insert(d->name, d);
        parent->children_lock.unlock(irq);
    }
    if (existing) {
        nstd::unref_object(d);
        *out = RefPtr<Dentry>::adopt(existing);
    } else {
        *out = RefPtr<Dentry>::adopt(d);
    }
    return 0;
}

void follow_mounts(Path* p) {
    while (p->dentry->mounted) {
        Mount* m = p->dentry->mounted;
        p->mnt = m;
        p->dentry = m->root;
    }
}

Path parent_of(Path cur, const Path& root) {
    for (;;) {
        if (cur.dentry == root.dentry && cur.mnt == root.mnt) return cur;
        if (cur.dentry == cur.mnt->root) {
            if (!cur.mnt->parent) return cur;
            Mount* m = cur.mnt;
            cur.mnt = m->parent;
            cur.dentry = m->mountpoint;
            continue;
        }
        if (!cur.dentry->parent) return cur;
        cur.dentry = cur.dentry->parent;
        return cur;
    }
}

void get_root_cwd(Path* root, Path* cwd) {
    Thread* t = g_percpu_ready ? current_thread() : nullptr;
    FsContext* fs = (t && !t->kernel_thread && t->process) ? t->process->fs : nullptr;
    if (fs) {
        bool irq = fs->lock.lock();
        *root = fs->root;
        *cwd = fs->cwd;
        fs->lock.unlock(irq);
    } else {
        *root = root_path();
        *cwd = *root;
    }
}

bool in_group(const Credentials& c, u32 gid) {
    if (c.fsgid == gid) return true;
    for (u32 i = 0; i < c.ngroups; i++)
        if (c.groups[i] == gid) return true;
    return false;
}

i64 walk(Path cur, StringView path, u32 flags, Path* out, String* last, int* links, const Path& root) {
    if (path.empty()) {
        if (flags & LOOKUP_EMPTY) {
            *out = cur;
            return 0;
        }
        return -ENOENT;
    }
    if (path.size() >= 4096) return -ENAMETOOLONG;
    bool must_dir = path[path.size() - 1] == '/';
    if (path[0] == '/') cur = root;
    usize i = 0;
    bool had_component = false;
    while (true) {
        while (i < path.size() && path[i] == '/') i++;
        if (i >= path.size()) break;
        usize j = i;
        while (j < path.size() && path[j] != '/') j++;
        StringView comp = path.substr(i, j - i);
        usize k = j;
        while (k < path.size() && path[k] == '/') k++;
        bool is_last = k >= path.size();
        i = j;
        had_component = true;
        if (comp.size() > 255) return -ENAMETOOLONG;
        Inode* dino = cur.inode();
        if (!S_ISDIR(dino->mode)) return -ENOTDIR;
        if ((flags & LOOKUP_PARENT) && is_last) {
            *last = String(comp);
            *out = cur;
            return 0;
        }
        i64 r = check_access(dino, 1);
        if (r) return r;
        if (comp == StringView(".")) continue;
        if (comp == StringView("..")) {
            cur = parent_of(cur, root);
            continue;
        }
        RefPtr<Dentry> child;
        r = lookup_child(cur.dentry.get(), comp, &child);
        if (r < 0) return r;
        Path next{cur.mnt, child};
        follow_mounts(&next);
        Inode* ci = next.inode();
        if (S_ISLNK(ci->mode) && (!is_last || (flags & LOOKUP_FOLLOW) || must_dir)) {
            if (++*links > 40) return -ELOOP;
            Path target;
            r = ci->follow_link(&target);  // procfs "magic" links
            if (r == -EINVAL) {
                char* buf = static_cast<char*>(kmalloc(4096));
                if (!buf) return -ENOMEM;
                r = ci->readlink(buf, 4096);
                if (r < 0) {
                    kfree(buf);
                    return r;
                }
                r = walk(cur, StringView(buf, (usize)r), LOOKUP_FOLLOW, &target, nullptr, links, root);
                kfree(buf);
            }
            if (r < 0) return r;
            next = target;
        }
        cur = next;
    }
    if (flags & LOOKUP_PARENT) {
        // No final component ("/", or only slashes).
        (void)had_component;
        *last = String();
        *out = cur;
        return 0;
    }
    if ((must_dir || (flags & LOOKUP_DIRECTORY)) && !S_ISDIR(cur.inode()->mode)) return -ENOTDIR;
    *out = cur;
    return 0;
}

u32 current_umask() {
    Thread* t = current_thread();
    return (t && !t->kernel_thread) ? t->process->umask_ : 022;
}

void current_fsids(u32* uid, u32* gid) {
    Thread* t = current_thread();
    if (t && !t->kernel_thread) {
        *uid = t->process->cred.fsuid;
        *gid = t->process->cred.fsgid;
    } else {
        *uid = *gid = 0;
    }
}

bool read_only(const Path& p) { return p.mnt && (p.mnt->flags & MS_RDONLY); }

}  // namespace

Dentry* dentry_alloc(StringView name, const RefPtr<Dentry>& parent, Inode* inode) {
    Dentry* d = new Dentry();
    d->name = String(name);
    d->parent = parent;
    d->inode = inode;
    d->sb = inode ? inode->sb : nullptr;
    return d;
}

Path root_path() {
    Path p;
    p.mnt = g_root_mount;
    if (g_root_mount) p.dentry = g_root_mount->root;
    return p;
}

i64 check_access(Inode* ino, u32 mask) {
    Thread* t = g_percpu_ready ? current_thread() : nullptr;
    if (!t || t->kernel_thread || !mask) return 0;
    const Credentials& c = t->process->cred;
    if (c.fsuid == 0) {
        if ((mask & 1) && !S_ISDIR(ino->mode) && !(ino->mode & 0111)) return -EACCES;
        return 0;
    }
    u32 m;
    if (c.fsuid == ino->uid) m = (ino->mode >> 6) & 7;
    else if (in_group(c, ino->gid)) m = (ino->mode >> 3) & 7;
    else m = ino->mode & 7;
    return (m & mask) == mask ? 0 : -EACCES;
}

void stat_inode(Inode* ino, KStat* st) { ino->stat(st); }

i64 resolve(const Path& base, StringView path, u32 flags, Path* out) {
    Path root, cwd;
    get_root_cwd(&root, &cwd);
    int links = 0;
    return walk(base.valid() ? base : cwd, path, flags, out, nullptr, &links, root);
}

i64 resolve_parent(const Path& base, StringView path, Path* parent, String* last) {
    Path root, cwd;
    get_root_cwd(&root, &cwd);
    int links = 0;
    return walk(base.valid() ? base : cwd, path, LOOKUP_PARENT, parent, last, &links, root);
}

i64 open_path(const Path& p, u32 flags, RefPtr<File>* out) {
    Inode* ino = p.inode();
    if (!ino) return -ENOENT;
    u32 acc = flags & O_ACCMODE;
    if (!(flags & O_PATH)) {
        if (S_ISLNK(ino->mode)) return -ELOOP;
        if ((flags & O_DIRECTORY) && !S_ISDIR(ino->mode)) return -ENOTDIR;
        if (S_ISDIR(ino->mode) && (acc != O_RDONLY || (flags & O_TRUNC))) return -EISDIR;
        u32 mask = acc == O_RDONLY ? 4 : acc == O_WRONLY ? 2 : 6;
        if (flags & O_TRUNC) mask |= 2;
        i64 r = check_access(ino, mask & 6);
        if (r) return r;
        if ((mask & 2) && read_only(p) && (S_ISREG(ino->mode) || S_ISDIR(ino->mode))) return -EROFS;
    } else if ((flags & O_DIRECTORY) && !S_ISDIR(ino->mode)) {
        return -ENOTDIR;
    }
    File* f = nullptr;
    if (flags & O_PATH) {
        f = new PathFile();
    } else {
        i64 r = ino->open(flags, &f);
        if (r < 0) return r;
    }
    if (!f) return -ENOMEM;
    f->flags = flags & ~(O_CREAT | O_EXCL | O_NOCTTY | O_TRUNC | O_CLOEXEC);
    f->path = p;
    if (!f->inode) {
        f->inode = ino;
        ino->get();
    }
    if ((flags & O_TRUNC) && S_ISREG(ino->mode) && !(flags & O_PATH)) {
        i64 r = ino->truncate(0);
        if (r < 0) {
            nstd::unref_object(f);
            return r;
        }
    }
    *out = RefPtr<File>::adopt(f);
    return 0;
}

i64 open(const Path& base, StringView path, u32 flags, u32 mode, RefPtr<File>* out) {
    Path root, cwd;
    get_root_cwd(&root, &cwd);
    Path start = base.valid() ? base : cwd;
    Path p;
    int links = 0;
    if ((flags & O_TMPFILE) == O_TMPFILE) return -EOPNOTSUPP;
    if (flags & O_CREAT) {
        Path dir;
        String last;
        i64 r = walk(start, path, LOOKUP_PARENT, &dir, &last, &links, root);
        if (r < 0) return r;
        if (last.empty() || last == StringView(".") || last == StringView("..") ||
            path[path.size() - 1] == '/') {
            r = walk(start, path, LOOKUP_FOLLOW, &p, nullptr, &links, root);
            if (r < 0) return r;
            if (S_ISDIR(p.inode()->mode)) return -EISDIR;
        } else {
            RefPtr<Dentry> child;
            r = lookup_child(dir.dentry.get(), last.view(), &child);
            if (r == 0) {
                if (flags & O_EXCL) return -EEXIST;
                p = Path{dir.mnt, child};
                follow_mounts(&p);
                if (S_ISLNK(p.inode()->mode)) {
                    if (flags & O_NOFOLLOW) return -ELOOP;
                    r = walk(start, path, LOOKUP_FOLLOW, &p, nullptr, &links, root);
                    if (r < 0) return r;
                }
                if (S_ISDIR(p.inode()->mode)) return -EISDIR;
            } else if (r == -ENOENT) {
                r = check_access(dir.inode(), 3);
                if (r) return r;
                if (read_only(dir)) return -EROFS;
                u32 uid, gid;
                current_fsids(&uid, &gid);
                Inode* ino = nullptr;
                {
                    MutexGuard g(dir.inode()->lock);
                    r = dir.inode()->create(last.view(), S_IFREG | (mode & 07777 & ~current_umask()), uid, gid, &ino);
                }
                if (r == -EEXIST && !(flags & O_EXCL)) {
                    r = 0;
                } else if (r < 0) {
                    return r;
                }
                if (ino) ino->put();
                r = lookup_child(dir.dentry.get(), last.view(), &child);
                if (r < 0) return r;
                p = Path{dir.mnt, child};
                // The creator may open the new file with any access mode.
                return open_path_created(p, flags, out);
            } else {
                return r;
            }
        }
    } else {
        u32 lf = (flags & O_NOFOLLOW) ? 0 : LOOKUP_FOLLOW;
        if (flags & O_DIRECTORY) lf |= LOOKUP_DIRECTORY;
        i64 r = walk(start, path, lf, &p, nullptr, &links, root);
        if (r < 0) return r;
        if ((flags & O_NOFOLLOW) && S_ISLNK(p.inode()->mode) && !(flags & O_PATH)) return -ELOOP;
    }
    return open_path(p, flags, out);
}

i64 open_path_created(const Path& p, u32 flags, RefPtr<File>* out) {
    Inode* ino = p.inode();
    File* f = nullptr;
    i64 r = ino->open(flags, &f);
    if (r < 0) return r;
    f->flags = flags & ~(O_CREAT | O_EXCL | O_NOCTTY | O_TRUNC | O_CLOEXEC);
    f->path = p;
    if (!f->inode) {
        f->inode = ino;
        ino->get();
    }
    *out = RefPtr<File>::adopt(f);
    return 0;
}

static i64 create_common(const Path& base, StringView path, Path* dir, String* last) {
    i64 r = resolve_parent(base, path, dir, last);
    if (r < 0) return r;
    if (last->empty() || *last == StringView(".") || *last == StringView("..")) return -EEXIST;
    r = check_access(dir->inode(), 3);
    if (r) return r;
    if (read_only(*dir)) return -EROFS;
    RefPtr<Dentry> existing;
    if (lookup_child(dir->dentry.get(), last->view(), &existing) == 0) return -EEXIST;
    return 0;
}

i64 mkdir(const Path& base, StringView path, u32 mode) {
    Path dir;
    String last;
    // mkdir("a/") is valid: strip trailing slashes.
    while (path.size() > 1 && path[path.size() - 1] == '/') path = path.substr(0, path.size() - 1);
    i64 r = create_common(base, path, &dir, &last);
    if (r < 0) return r;
    u32 uid, gid;
    current_fsids(&uid, &gid);
    MutexGuard g(dir.inode()->lock);
    return dir.inode()->mkdir(last.view(), (mode & 07777 & ~current_umask()) | S_IFDIR, uid, gid);
}

i64 mknod(const Path& base, StringView path, u32 mode, u32 dev) {
    Path dir;
    String last;
    i64 r = create_common(base, path, &dir, &last);
    if (r < 0) return r;
    u32 uid, gid;
    current_fsids(&uid, &gid);
    u32 type = mode & S_IFMT;
    if (!type) type = S_IFREG;
    MutexGuard g(dir.inode()->lock);
    if (type == S_IFREG) {
        Inode* ino = nullptr;
        r = dir.inode()->create(last.view(), S_IFREG | (mode & 07777 & ~current_umask()), uid, gid, &ino);
        if (ino) ino->put();
        return r;
    }
    return dir.inode()->mknod(last.view(), type | (mode & 07777 & ~current_umask()), dev, uid, gid);
}

i64 symlink(StringView target, const Path& base, StringView path) {
    Path dir;
    String last;
    i64 r = create_common(base, path, &dir, &last);
    if (r < 0) return r;
    u32 uid, gid;
    current_fsids(&uid, &gid);
    MutexGuard g(dir.inode()->lock);
    return dir.inode()->symlink(last.view(), target, uid, gid);
}

i64 link(const Path& obase, StringView opath, const Path& nbase, StringView npath, u32 flags) {
    Path src;
    i64 r = resolve(obase, opath, (flags & 0x400) ? LOOKUP_FOLLOW : 0, &src);  // AT_SYMLINK_FOLLOW
    if (r < 0) return r;
    if (S_ISDIR(src.inode()->mode)) return -EPERM;
    Path dir;
    String last;
    r = create_common(nbase, npath, &dir, &last);
    if (r < 0) return r;
    if (dir.mnt->sb != src.mnt->sb) return -EXDEV;
    MutexGuard g(dir.inode()->lock);
    return dir.inode()->link(last.view(), src.inode());
}

i64 unlink(const Path& base, StringView path) {
    Path dir;
    String last;
    i64 r = resolve_parent(base, path, &dir, &last);
    if (r < 0) return r;
    if (last.empty() || last == StringView(".") || last == StringView("..")) return -EISDIR;
    RefPtr<Dentry> child;
    r = lookup_child(dir.dentry.get(), last.view(), &child);
    if (r < 0) return r;
    if (child->mounted) return -EBUSY;
    if (S_ISDIR(child->inode->mode)) return -EISDIR;
    r = check_access(dir.inode(), 3);
    if (r) return r;
    if (read_only(dir)) return -EROFS;
    {
        MutexGuard g(dir.inode()->lock);
        r = dir.inode()->unlink(last.view());
    }
    if (r == 0) {
        child->deleted = true;
        d_drop(child.get());
    }
    return r;
}

i64 rmdir(const Path& base, StringView path) {
    Path dir;
    String last;
    while (path.size() > 1 && path[path.size() - 1] == '/') path = path.substr(0, path.size() - 1);
    i64 r = resolve_parent(base, path, &dir, &last);
    if (r < 0) return r;
    if (last == StringView(".")) return -EINVAL;
    if (last.empty() || last == StringView("..")) return -ENOTEMPTY;
    RefPtr<Dentry> child;
    r = lookup_child(dir.dentry.get(), last.view(), &child);
    if (r < 0) return r;
    if (!S_ISDIR(child->inode->mode)) return -ENOTDIR;
    if (child->mounted) return -EBUSY;
    r = check_access(dir.inode(), 3);
    if (r) return r;
    if (read_only(dir)) return -EROFS;
    {
        MutexGuard g(dir.inode()->lock);
        r = dir.inode()->rmdir(last.view());
    }
    if (r == 0) {
        child->deleted = true;
        d_drop(child.get());
    }
    return r;
}

i64 rename(const Path& obase, StringView opath, const Path& nbase, StringView npath, u32 flags) {
    constexpr u32 RENAME_NOREPLACE = 1, RENAME_EXCHANGE = 2;
    if (flags & RENAME_EXCHANGE) return -EINVAL;
    Path odir, ndir;
    String olast, nlast;
    i64 r = resolve_parent(obase, opath, &odir, &olast);
    if (r < 0) return r;
    r = resolve_parent(nbase, npath, &ndir, &nlast);
    if (r < 0) return r;
    if (olast.empty() || olast == StringView(".") || olast == StringView("..")) return -EBUSY;
    if (nlast.empty() || nlast == StringView(".") || nlast == StringView("..")) return -EBUSY;
    if (odir.mnt->sb != ndir.mnt->sb || odir.mnt != ndir.mnt) return -EXDEV;
    RefPtr<Dentry> src;
    r = lookup_child(odir.dentry.get(), olast.view(), &src);
    if (r < 0) return r;
    if (src->mounted) return -EBUSY;
    RefPtr<Dentry> dst;
    bool dst_exists = lookup_child(ndir.dentry.get(), nlast.view(), &dst) == 0;
    if (dst_exists) {
        if (flags & RENAME_NOREPLACE) return -EEXIST;
        if (dst.get() == src.get()) return 0;
        if (dst->mounted) return -EBUSY;
        bool sdir = S_ISDIR(src->inode->mode), ddir = S_ISDIR(dst->inode->mode);
        if (sdir && !ddir) return -ENOTDIR;
        if (!sdir && ddir) return -EISDIR;
    }
    // A directory cannot move into its own subtree.
    if (S_ISDIR(src->inode->mode)) {
        for (Dentry* d = ndir.dentry.get(); d; d = d->parent.get())
            if (d == src.get()) return -EINVAL;
    }
    r = check_access(odir.inode(), 3);
    if (r) return r;
    r = check_access(ndir.inode(), 3);
    if (r) return r;
    if (read_only(odir)) return -EROFS;
    {
        // Lock both directories in a stable order.
        Inode* a = odir.inode();
        Inode* b = ndir.inode();
        if (a == b) {
            MutexGuard g(a->lock);
            r = a->rename(olast.view(), b, nlast.view());
        } else {
            Inode* first = a < b ? a : b;
            Inode* second = a < b ? b : a;
            MutexGuard g1(first->lock);
            MutexGuard g2(second->lock);
            r = a->rename(olast.view(), b, nlast.view());
        }
    }
    if (r == 0) {
        d_drop(src.get());
        if (dst_exists) {
            dst->deleted = true;
            d_drop(dst.get());
        }
    }
    return r;
}

i64 readlink(const Path& base, StringView path, char* buf, usize cap) {
    Path p;
    i64 r = resolve(base, path, LOOKUP_EMPTY, &p);
    if (r < 0) return r;
    if (!S_ISLNK(p.inode()->mode)) return -EINVAL;
    return p.inode()->readlink(buf, cap);
}

i64 mount(StringView source, const Path& base, StringView target, StringView fstype, u32 flags, const char* data) {
    Path mp;
    i64 r = resolve(base, target, LOOKUP_FOLLOW, &mp);
    if (r < 0) return r;
    if (flags & MS_REMOUNT) {
        if (mp.dentry != mp.mnt->root) return -EINVAL;
        mp.mnt->flags = (mp.mnt->flags & ~MS_RDONLY) | (flags & MS_RDONLY);
        return 0;
    }
    if (!S_ISDIR(mp.inode()->mode)) return -ENOTDIR;
    Mount* m = new Mount();
    if (flags & MS_BIND) {
        Path src;
        r = resolve(base, source, LOOKUP_FOLLOW, &src);
        if (r < 0) {
            delete m;
            return r;
        }
        m->sb = src.mnt->sb;
        m->root = src.dentry;
    } else {
        const FileSystemType* fs = find_filesystem(fstype);
        if (!fs) {
            delete m;
            return -ENODEV;
        }
        char src_buf[256];
        usize n = source.size() < 255 ? source.size() : 255;
        memcpy(src_buf, source.data(), n);
        src_buf[n] = 0;
        SuperBlock* sb = nullptr;
        r = fs->mount(src_buf, flags, data, &sb);
        if (r < 0) {
            delete m;
            return r;
        }
        m->sb = sb;
        sb->root->get();
        m->root = RefPtr<Dentry>::adopt(dentry_alloc("/", nullptr, sb->root));
    }
    m->source = String(source);
    m->flags = flags & MS_RDONLY;
    MutexGuard g(g_mount_lock);
    if (!g_root_mount && target == StringView("/") && !mp.valid()) {
        // unreachable: root is set up by set_root()
    }
    m->mountpoint = mp.dentry;
    m->parent = mp.mnt;
    mp.dentry->mounted = m;
    g_mounts.push_back(m);
    return 0;
}

i64 umount(const Path& base, StringView target, u32) {
    Path p;
    i64 r = resolve(base, target, LOOKUP_FOLLOW, &p);
    if (r < 0) return r;
    if (p.dentry != p.mnt->root || !p.mnt->parent) return -EINVAL;
    MutexGuard g(g_mount_lock);
    Mount* m = p.mnt;
    if (m->root->mounted) return -EBUSY;
    m->mountpoint->mounted = nullptr;
    g_mounts.remove(m);
    // The Mount object stays allocated: paths held by processes may still
    // reference it.
    return 0;
}

i64 set_root(SuperBlock* sb, const char* fstype) {
    Mount* m = new Mount();
    m->sb = sb;
    sb->root->get();
    m->root = RefPtr<Dentry>::adopt(dentry_alloc("/", nullptr, sb->root));
    m->source = String(fstype);
    g_root_mount = m;
    g_mounts.push_back(m);
    return 0;
}

i64 path_of(const Path& p, const Path& root, String* out) {
    nstd::Vector<Dentry*> parts;
    Path cur = p;
    for (int guard = 0; guard < 4096; guard++) {
        if (cur.dentry == root.dentry && cur.mnt == root.mnt) break;
        if (cur.dentry == cur.mnt->root) {
            if (!cur.mnt->parent) break;
            Mount* m = cur.mnt;
            cur.mnt = m->parent;
            cur.dentry = m->mountpoint;
            continue;
        }
        parts.push_back(cur.dentry.get());
        if (!cur.dentry->parent) break;
        cur.dentry = cur.dentry->parent;
    }
    String s;
    if (parts.size() == 0) s.append("/");
    for (usize i = parts.size(); i > 0; i--) {
        s.append("/");
        s.append(parts[i - 1]->name.view());
    }
    if (p.dentry->deleted) s.append(" (deleted)");
    *out = nstd::move(s);
    return 0;
}

i64 read_file(StringView path, nstd::Vector<u8>* out) {
    RefPtr<File> f;
    i64 r = open(Path{}, path, O_RDONLY, 0, &f);
    if (r < 0) return r;
    u64 size = f->inode ? f->inode->size : 0;
    if (!out->resize(size)) return -ENOMEM;
    u64 pos = 0;
    while (pos < size) {
        i64 n = f->read(UBuf::kernel(out->data() + pos), size - pos, &pos);
        if (n <= 0) break;
    }
    out->resize(pos);
    return (i64)pos;
}

i64 write_file(StringView path, const void* data, usize n, u32 mode) {
    RefPtr<File> f;
    i64 r = open(Path{}, path, O_WRONLY | O_CREAT | O_TRUNC, mode, &f);
    if (r < 0) return r;
    u64 pos = 0;
    return f->write(UBuf::kernel(const_cast<void*>(data)), n, &pos);
}

}  // namespace vfs

// ---- filesystem registry -----------------------------------------------------------

namespace {
const FileSystemType* g_fstypes[16];
usize g_nfstypes = 0;
}  // namespace

void register_filesystem(const FileSystemType* fs) {
    if (g_nfstypes < 16) g_fstypes[g_nfstypes++] = fs;
}

const FileSystemType* find_filesystem(StringView name) {
    for (usize i = 0; i < g_nfstypes; i++)
        if (StringView(g_fstypes[i]->name) == name) return g_fstypes[i];
    return nullptr;
}

// ---- poll tables ---------------------------------------------------------------------

void PollTable::add(WaitQueue& wq) {
    auto* e = new PollEntry();
    if (!e) return;
    e->wq = &wq;
    e->waiter.thread = thread ? thread : current_thread();
    if (!entries.push_back(e)) {
        delete e;
        return;
    }
    wq.add(&e->waiter);
}

PollTable::~PollTable() {
    for (PollEntry* e : entries) {
        e->wq->remove(&e->waiter);
        delete e;
    }
}
