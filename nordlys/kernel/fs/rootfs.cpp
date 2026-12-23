// Root file system setup: tmpfs root populated from the initrd (NLRD1, see
// tools/mkinitrd.py) and the standard mounts.
#include <kernel/boot.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/vfs.h>
#include <nstd/format.h>

extern "C" void* memcpy(void*, const void*, size_t);
extern "C" int memcmp(const void*, const void*, size_t);

void tmpfs_register();
SuperBlock* tmpfs_create();
void tmpfs_adopt_page(Inode* ino, u64 index, u64 phys);
void devfs_populate();
void procfs_register();
void sysfs_register();
void sysfs_populate();

using namespace err;
using nstd::String;
using nstd::StringView;

namespace {

struct NSTD_PACKED InitrdHeader {
    char magic[8];
    u32 version, count;
    u64 table_offset, table_size, total_size;
};
struct NSTD_PACKED InitrdEntry {
    u32 mode, uid, gid, reserved;
    u64 mtime, data_offset, size;
    u16 path_len, link_len;
};
static_assert(sizeof(InitrdHeader) == 40);
static_assert(sizeof(InitrdEntry) == 44);

struct Stats {
    u32 files = 0, dirs = 0, links = 0, errors = 0;
    u64 bytes = 0, adopted_pages = 0, copied_pages = 0;
};

i64 unpack_one(const BootModule& m, const InitrdEntry& e, StringView rel, StringView link, Stats& st) {
    char path[512];
    if (rel.size() + 2 > sizeof(path)) return -ENAMETOOLONG;
    path[0] = '/';
    memcpy(path + 1, rel.data(), rel.size());
    path[rel.size() + 1] = 0;
    StringView p(path, rel.size() + 1);
    Path none;
    u32 perm = e.mode & 07777;
    if (S_ISDIR(e.mode)) {
        i64 r = vfs::mkdir(none, p, perm);
        if (r < 0 && r != -EEXIST) return r;
        Path d;
        if (vfs::resolve(none, p, 0, &d) == 0) {
            d.inode()->mode = S_IFDIR | perm;
            d.inode()->mtime = Timespec{(i64)e.mtime, 0};
        }
        st.dirs++;
        return 0;
    }
    if (S_ISLNK(e.mode)) {
        i64 r = vfs::symlink(link, none, p);
        if (r < 0) return r;
        st.links++;
        return 0;
    }
    if (!S_ISREG(e.mode)) return 0;
    nstd::RefPtr<File> f;
    i64 r = vfs::open(none, p, O_CREAT | O_EXCL | O_WRONLY, perm, &f);
    if (r < 0) return r;
    Inode* ino = f->inode;
    ino->mode = S_IFREG | perm;
    u64 npages = (e.size + PAGE_SIZE - 1) / PAGE_SIZE;
    u64 base = m.phys + e.data_offset;
    bool aligned = (base & (PAGE_SIZE - 1)) == 0;
    for (u64 i = 0; i < npages; i++) {
        u64 phys = base + i * PAGE_SIZE;
        if (aligned && pmm::adopt_reserved_page(phys)) {
            tmpfs_adopt_page(ino, i, phys);
            st.adopted_pages++;
        } else {
            // Fallback (unaligned module or page already in use): copy.
            u64 n = e.size - i * PAGE_SIZE;
            if (n > PAGE_SIZE) n = PAGE_SIZE;
            const u8* src = static_cast<const u8*>(m.virt) + e.data_offset + i * PAGE_SIZE;
            r = ino->write(i * PAGE_SIZE, UBuf::kernel(const_cast<u8*>(src)), n);
            if (r < 0) return r;
            st.copied_pages++;
        }
    }
    ino->size = e.size;
    ino->mtime = ino->ctime = Timespec{(i64)e.mtime, 0};
    st.files++;
    st.bytes += e.size;
    return 0;
}

void unpack_initrd(const BootModule& m) {
    if (m.size < sizeof(InitrdHeader)) return;
    const u8* img = static_cast<const u8*>(m.virt);
    InitrdHeader h;
    memcpy(&h, img, sizeof(h));
    if (memcmp(h.magic, "NLRD1\0\0\0", 8) != 0 || h.version != 1) {
        LOGW("initrd", "module %s is not an NLRD1 image", m.path);
        return;
    }
    if (h.table_offset + h.table_size > m.size || h.total_size > m.size + PAGE_SIZE) {
        LOGE("initrd", "corrupt header");
        return;
    }
    Stats st;
    u64 off = h.table_offset;
    u64 end = h.table_offset + h.table_size;
    for (u32 i = 0; i < h.count && off + sizeof(InitrdEntry) <= end; i++) {
        InitrdEntry e;
        memcpy(&e, img + off, sizeof(e));
        u64 rec = sizeof(InitrdEntry) + e.path_len + e.link_len;
        if (off + rec > end) break;
        StringView rel(reinterpret_cast<const char*>(img + off + sizeof(e)), e.path_len);
        StringView link(reinterpret_cast<const char*>(img + off + sizeof(e) + e.path_len), e.link_len);
        off += (rec + 7) & ~7ull;
        if (S_ISREG(e.mode) && e.data_offset + e.size > m.size) {
            st.errors++;
            continue;
        }
        i64 r = unpack_one(m, e, rel, link, st);
        if (r < 0) {
            st.errors++;
            LOGW("initrd", "%.*s: error %lld", (int)rel.size(), rel.data(), (long long)-r);
        }
    }
    // Header and table pages are no longer needed.
    u64 data_start = (h.table_offset + h.table_size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    u64 released = 0;
    if ((m.phys & (PAGE_SIZE - 1)) == 0)
        for (u64 o = 0; o < data_start && o < m.size; o += PAGE_SIZE)
            if (pmm::adopt_reserved_page(m.phys + o)) {
                pmm::put(m.phys + o);
                released++;
            }
    LOGI("initrd", "%u files (%llu KiB), %u dirs, %u links; %llu pages adopted, %llu copied, %u errors",
         st.files, (unsigned long long)(st.bytes / 1024), st.dirs, st.links, (unsigned long long)st.adopted_pages,
         (unsigned long long)st.copied_pages, st.errors);
    (void)released;
}

void ensure_dir(const char* path, u32 mode) {
    Path none;
    i64 r = vfs::mkdir(none, path, mode);
    if (r < 0 && r != -EEXIST) LOGW("vfs", "mkdir %s: error %lld", path, (long long)-r);
}

void mount_or_warn(const char* src, const char* target, const char* type, const char* data) {
    Path none;
    i64 r = vfs::mount(src, none, target, type, 0, data);
    if (r < 0) LOGW("vfs", "mount %s on %s: error %lld", type, target, (long long)-r);
}

}  // namespace

namespace vfs {

void init() {
    tmpfs_register();
    procfs_register();
    sysfs_register();
    SuperBlock* root = tmpfs_create();
    root->root->mode = S_IFDIR | 0755;
    set_root(root, "rootfs");
    bool found = false;
    for (usize i = 0; i < g_boot.module_count; i++) {
        const BootModule& m = g_boot.modules[i];
        if (m.size >= 8 && memcmp(m.virt, "NLRD1", 5) == 0) {
            unpack_initrd(m);
            found = true;
        }
    }
    if (!found) LOGW("initrd", "no initrd module; root file system is empty");
    ensure_dir("/dev", 0755);
    mount_or_warn("devtmpfs", "/dev", "tmpfs", "mode=755");
    devfs_populate();
    mount_or_warn("devpts", "/dev/pts", "devpts", nullptr);
    mount_or_warn("shm", "/dev/shm", "tmpfs", "mode=1777");
    ensure_dir("/proc", 0555);
    mount_or_warn("proc", "/proc", "proc", nullptr);
    ensure_dir("/sys", 0555);
    mount_or_warn("sysfs", "/sys", "sysfs", nullptr);
    sysfs_populate();
    ensure_dir("/tmp", 01777);
    mount_or_warn("tmpfs", "/tmp", "tmpfs", "mode=1777");
    ensure_dir("/run", 0755);
    mount_or_warn("tmpfs", "/run", "tmpfs", "mode=755");
}

}  // namespace vfs
