// tmpfs: in-memory filesystem whose page cache is the storage. Used for the
// root filesystem (unpacked from the initrd), /tmp, /run, /dev and shared
// memory.
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/vfs.h>

extern "C" void* memcpy(void*, const void*, size_t);
extern "C" void* memset(void*, int, size_t);

using nstd::String;
using nstd::StringView;
using namespace err;

namespace {

struct TmpfsSuper : SuperBlock {
    TmpfsSuper() { fstype = "tmpfs"; }
};

u64 g_next_dev = 0x100;

class TmpfsInode : public Inode {
public:
    TmpfsInode(SuperBlock* s, u32 m) : Inode(s, s->next_ino++, m) {}
    ~TmpfsInode() override {
        for (auto& e : entries)
            if (e.ino) e.ino->put();
        for (u64 p : pages)
            if (p) pmm::put(p);
    }

    struct Entry {
        String name;
        Inode* ino = nullptr;
    };
    nstd::Vector<Entry> entries;            // directory entries (ino == null: removed)
    nstd::HashMap<String, usize> index;     // name -> entries index
    usize live = 0;
    nstd::Vector<u64> pages;                // file data pages (0 = hole)
    String target;                          // symlink target

    Inode* find(StringView name) {
        usize* i = index.find(name);
        return i ? entries[*i].ino : nullptr;
    }

    i64 add_entry(StringView name, Inode* child) {
        if (name.size() > 255) return -ENAMETOOLONG;
        if (index.find(name)) return -EEXIST;
        Entry e;
        e.name = String(name);
        e.ino = child;
        if (!entries.push_back(nstd::move(e))) return -ENOMEM;
        if (!index.insert(String(name), entries.size() - 1)) {
            entries.pop_back();
            return -ENOMEM;
        }
        live++;
        mtime = ctime = now_timespec();
        return 0;
    }

    Inode* remove_entry(StringView name) {
        usize* i = index.find(name);
        if (!i) return nullptr;
        usize idx = *i;
        Inode* child = entries[idx].ino;
        entries[idx].ino = nullptr;
        entries[idx].name = String();
        index.remove(name);
        live--;
        mtime = ctime = now_timespec();
        compact();
        return child;
    }

    void compact() {
        // Reclaim tombstones occasionally (readdir cookies may shift).
        if (entries.size() < 256 || live * 2 > entries.size()) return;
        nstd::Vector<Entry> n;
        index.clear();
        for (auto& e : entries) {
            if (!e.ino) continue;
            index.insert(e.name, n.size());
            n.push_back(nstd::move(e));
        }
        entries = nstd::move(n);
    }

    i64 lookup(StringView name, Inode** out) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        MutexGuard g(lock);
        Inode* c = find(name);
        if (!c) return -ENOENT;
        c->get();
        *out = c;
        return 0;
    }

    i64 make_child(StringView name, u32 m, u32 u, u32 gr, TmpfsInode** out) {
        if (find(name)) return -EEXIST;
        auto* c = new TmpfsInode(sb, m);
        if (!c) return -ENOMEM;
        c->uid = u;
        c->gid = gr;
        if (S_ISDIR(m)) c->nlink = 2;
        i64 r = add_entry(name, c);
        if (r < 0) {
            c->put();
            return r;
        }
        if (S_ISDIR(m)) nlink++;
        *out = c;
        return 0;
    }

    // Directory operations run with this->lock held by the VFS.
    i64 create(StringView name, u32 m, u32 u, u32 gr, Inode** out) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        if (Inode* e = find(name)) {
            e->get();
            *out = e;
            return -EEXIST;
        }
        TmpfsInode* c;
        i64 r = make_child(name, m, u, gr, &c);
        if (r < 0) return r;
        c->get();
        *out = c;
        return 0;
    }
    i64 mkdir(StringView name, u32 m, u32 u, u32 gr) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        TmpfsInode* c;
        return make_child(name, m, u, gr, &c);
    }
    i64 mknod(StringView name, u32 m, u32 dev, u32 u, u32 gr) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        TmpfsInode* c;
        i64 r = make_child(name, m, u, gr, &c);
        if (r == 0) c->rdev = dev;
        return r;
    }
    i64 symlink(StringView name, StringView tgt, u32 u, u32 gr) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        TmpfsInode* c;
        i64 r = make_child(name, S_IFLNK | 0777, u, gr, &c);
        if (r == 0) {
            c->target = String(tgt);
            c->size = tgt.size();
        }
        return r;
    }
    i64 link(StringView name, Inode* t) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        if (t->sb != sb) return -EXDEV;
        t->get();
        i64 r = add_entry(name, t);
        if (r < 0) {
            t->put();
            return r;
        }
        t->nlink++;
        t->ctime = now_timespec();
        return 0;
    }
    i64 unlink(StringView name) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        Inode* c = find(name);
        if (!c) return -ENOENT;
        if (S_ISDIR(c->mode)) return -EISDIR;
        remove_entry(name);
        c->nlink--;
        c->ctime = now_timespec();
        c->put();
        return 0;
    }
    i64 rmdir(StringView name) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        Inode* c = find(name);
        if (!c) return -ENOENT;
        if (!S_ISDIR(c->mode)) return -ENOTDIR;
        auto* tc = static_cast<TmpfsInode*>(c);
        {
            MutexGuard g(tc->lock);
            if (tc->live) return -ENOTEMPTY;
        }
        remove_entry(name);
        c->nlink = 0;
        nlink--;
        c->put();
        return 0;
    }
    i64 rename(StringView oldname, Inode* newdir_, StringView newname) override {
        auto* newdir = static_cast<TmpfsInode*>(newdir_);
        Inode* c = find(oldname);
        if (!c) return -ENOENT;
        if (Inode* existing = newdir->find(newname)) {
            if (existing == c) return 0;
            if (S_ISDIR(existing->mode)) {
                auto* te = static_cast<TmpfsInode*>(existing);
                if (te != newdir && te != this) {
                    MutexGuard g(te->lock);
                    if (te->live) return -ENOTEMPTY;
                }
                newdir->nlink--;
            }
            newdir->remove_entry(newname);
            existing->nlink = S_ISDIR(existing->mode) ? 0 : existing->nlink - 1;
            existing->put();
        }
        c->get();
        remove_entry(oldname);
        i64 r = newdir->add_entry(newname, c);
        if (r < 0) {
            add_entry(oldname, c);  // put it back
            return r;
        }
        c->put();  // drop the temporary reference (directory entry keeps one)
        if (S_ISDIR(c->mode) && newdir != this) {
            nlink--;
            newdir->nlink++;
        }
        c->ctime = now_timespec();
        return 0;
    }
    i64 readdir(u64* pos, DirEmit emit, void* ctx) override {
        if (!S_ISDIR(mode)) return -ENOTDIR;
        MutexGuard g(lock);
        i64 count = 0;
        // Cookies: 0 = ".", 1 = "..", 2+i = entries[i]
        while (*pos < 2) {
            bool ok = *pos == 0 ? emit(ctx, ".", ino, DT_DIR) : emit(ctx, "..", ino, DT_DIR);
            if (!ok) return count;
            (*pos)++;
            count++;
        }
        while (*pos - 2 < entries.size()) {
            Entry& e = entries[*pos - 2];
            if (e.ino) {
                if (!emit(ctx, e.name.view(), e.ino->ino, mode_to_dtype(e.ino->mode))) return count;
                count++;
            }
            (*pos)++;
        }
        return count;
    }
    i64 readlink(char* buf, usize cap) override {
        if (!S_ISLNK(mode)) return -EINVAL;
        usize n = target.size() < cap ? target.size() : cap;
        memcpy(buf, target.c_str(), n);
        return (i64)n;
    }

    // ---- file data ----
    // Returns the page for `index` with an extra reference, allocating it if needed.
    u64 get_page_locked(u64 index, bool alloc) {
        if (index >= pages.size()) {
            if (!alloc) return 0;
            if (!pages.resize(index + 1)) return 0;
        }
        u64 p = pages[index];
        if (!p && alloc) {
            p = pmm::alloc_page(true);
            if (!p) return 0;
            pmm::page_of(p)->flags |= PG_CACHE;
            pages[index] = p;
        }
        if (p) pmm::get(p);
        return p;
    }

    i64 read(u64 off, UBuf buf, usize n) override {
        if (S_ISDIR(mode)) return -EISDIR;
        usize done = 0;
        while (done < n) {
            u64 pg;
            usize chunk;
            {
                MutexGuard g(lock);
                if (off >= size) break;
                u64 avail = size - off;
                chunk = PAGE_SIZE - (off % PAGE_SIZE);
                if (chunk > n - done) chunk = n - done;
                if (chunk > avail) chunk = (usize)avail;
                pg = get_page_locked(off / PAGE_SIZE, false);
            }
            bool ok = pg ? buf.write(done, phys_to_virt<u8>(pg) + off % PAGE_SIZE, chunk) : buf.zero(done, chunk);
            if (pg) pmm::put(pg);
            if (!ok) return done ? (i64)done : -EFAULT;
            done += chunk;
            off += chunk;
        }
        return (i64)done;
    }

    i64 write(u64 off, UBuf buf, usize n) override {
        if (S_ISDIR(mode)) return -EISDIR;
        if (off + n < off) return -EFBIG;
        usize done = 0;
        while (done < n) {
            usize chunk = PAGE_SIZE - (off % PAGE_SIZE);
            if (chunk > n - done) chunk = n - done;
            u64 pg;
            {
                MutexGuard g(lock);
                pg = get_page_locked(off / PAGE_SIZE, true);
            }
            if (!pg) return done ? (i64)done : -ENOSPC;
            bool ok = buf.read(done, phys_to_virt<u8>(pg) + off % PAGE_SIZE, chunk);
            pmm::put(pg);
            if (!ok) return done ? (i64)done : -EFAULT;
            done += chunk;
            off += chunk;
            MutexGuard g(lock);
            if (off > size) size = off;
        }
        mtime = ctime = now_timespec();
        return (i64)done;
    }

    i64 truncate(u64 ns) override {
        if (S_ISDIR(mode)) return -EISDIR;
        if (!S_ISREG(mode)) return -EINVAL;
        MutexGuard g(lock);
        u64 keep = (ns + PAGE_SIZE - 1) / PAGE_SIZE;
        for (u64 i = keep; i < pages.size(); i++) {
            if (pages[i]) pmm::put(pages[i]);
        }
        if (pages.size() > keep) pages.resize(keep);
        if (ns % PAGE_SIZE && keep > 0 && keep <= pages.size() && pages[keep - 1])
            memset(phys_to_virt<u8>(pages[keep - 1]) + ns % PAGE_SIZE, 0, PAGE_SIZE - ns % PAGE_SIZE);
        size = ns;
        mtime = ctime = now_timespec();
        return 0;
    }

    i64 fault_page(u64 index, PageRef* out) override {
        if (!S_ISREG(mode)) return -ENODEV;
        MutexGuard g(lock);
        if (index >= (size + PAGE_SIZE - 1) / PAGE_SIZE) return -ENXIO;
        u64 p = get_page_locked(index, true);
        if (!p) return -ENOMEM;
        out->phys = p;
        out->pte_flags = 0;
        out->noref = false;
        return 0;
    }

    // Adopts an existing physical page (initrd data) as page `index`.
    void adopt_page(u64 index, u64 phys) {
        if (index >= pages.size()) pages.resize(index + 1);
        pmm::page_of(phys)->flags |= PG_CACHE;
        pages[index] = phys;
    }
};

// Parses "mode=NNNN" (octal) from comma separated mount options.
u32 parse_mode_option(const char* data, u32 def) {
    if (!data) return def;
    for (const char* p = data; *p;) {
        if (p[0] == 'm' && p[1] == 'o' && p[2] == 'd' && p[3] == 'e' && p[4] == '=') {
            u32 m = 0;
            for (p += 5; *p >= '0' && *p <= '7'; p++) m = m * 8 + (u32)(*p - '0');
            return m & 07777;
        }
        while (*p && *p != ',') p++;
        if (*p == ',') p++;
    }
    return def;
}

i64 tmpfs_mount(const char*, u32, const char* data, SuperBlock** out) {
    auto* sb = new TmpfsSuper();
    sb->dev = g_next_dev++;
    auto* root = new TmpfsInode(sb, S_IFDIR | parse_mode_option(data, 01777));
    root->nlink = 2;
    sb->root = root;
    *out = sb;
    return 0;
}

const FileSystemType g_tmpfs_type = {"tmpfs", tmpfs_mount, true};
const FileSystemType g_ramfs_type = {"ramfs", tmpfs_mount, true};
SuperBlock* g_shm_sb = nullptr;

}  // namespace

void tmpfs_register() {
    register_filesystem(&g_tmpfs_type);
    register_filesystem(&g_ramfs_type);
}

SuperBlock* tmpfs_create() {
    SuperBlock* sb = nullptr;
    tmpfs_mount("", 0, "", &sb);
    return sb;
}

void tmpfs_set_mode(Inode* ino, u32 mode) { ino->mode = mode; }

// Used by the initrd unpacker: adopts page-aligned module data without copying.
void tmpfs_adopt_page(Inode* ino, u64 index, u64 phys) { static_cast<TmpfsInode*>(ino)->adopt_page(index, phys); }

// Unlinked file for MAP_SHARED|MAP_ANONYMOUS mappings and memfd_create().
File* shmem_file_create(u64 size) {
    if (!g_shm_sb) tmpfs_mount("", 0, "", &g_shm_sb);
    auto* ino = new TmpfsInode(g_shm_sb, S_IFREG | 0600);
    ino->size = size;
    ino->nlink = 0;
    auto* f = new InodeFile();
    f->inode = ino;  // takes the creation reference
    f->flags = O_RDWR;
    return f;
}
