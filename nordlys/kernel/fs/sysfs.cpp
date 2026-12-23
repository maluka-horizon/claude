// sysfs: a tmpfs-backed tree populated at boot with the topology files that
// Linux programs read (CPU masks, kernel settings, device classes).
#include <kernel/cpu.h>
#include <kernel/log.h>
#include <kernel/vfs.h>
#include <nstd/format.h>

extern "C" size_t strlen(const char*);
SuperBlock* tmpfs_create();

using namespace err;

namespace {

i64 sysfs_mount(const char*, u32, const char*, SuperBlock** out) {
    SuperBlock* sb = tmpfs_create();
    sb->fstype = "sysfs";
    sb->root->mode = S_IFDIR | 0755;
    *out = sb;
    return 0;
}

const FileSystemType g_sysfs_type = {"sysfs", sysfs_mount, true};

void mkdirs(const char* path) {
    char buf[256];
    usize n = strlen(path);
    if (n >= sizeof(buf)) return;
    for (usize i = 1; i <= n; i++) {
        if (path[i] == '/' || path[i] == 0) {
            for (usize k = 0; k < i; k++) buf[k] = path[k];
            buf[i] = 0;
            Path none;
            i64 r = vfs::mkdir(none, buf, 0755);
            if (r < 0 && r != -EEXIST) {
                LOGW("sysfs", "mkdir %s: error %lld", buf, (long long)-r);
                return;
            }
        }
    }
}

void put(const char* path, const char* text) {
    i64 r = vfs::write_file(path, text, strlen(text), 0444);
    if (r < 0) LOGW("sysfs", "%s: error %lld", path, (long long)-r);
}

}  // namespace

void sysfs_register() { register_filesystem(&g_sysfs_type); }

void sysfs_populate() {
    char buf[96];
    char path[128];
    u32 n = g_cpu_count ? g_cpu_count : 1;
    if (n == 1) nstd::snformat(buf, sizeof(buf), "0\n");
    else nstd::snformat(buf, sizeof(buf), "0-%u\n", n - 1);
    mkdirs("/sys/devices/system/cpu");
    put("/sys/devices/system/cpu/online", buf);
    put("/sys/devices/system/cpu/possible", buf);
    put("/sys/devices/system/cpu/present", buf);
    put("/sys/devices/system/cpu/offline", "\n");
    put("/sys/devices/system/cpu/kernel_max", "63\n");
    for (u32 i = 0; i < n; i++) {
        nstd::snformat(path, sizeof(path), "/sys/devices/system/cpu/cpu%u", i);
        mkdirs(path);
        nstd::snformat(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/online", i);
        put(path, "1\n");
    }
    mkdirs("/sys/devices/system/node/node0");
    nstd::snformat(path, sizeof(path), "/sys/devices/system/node/node0/cpulist");
    put(path, buf);
    put("/sys/devices/system/node/online", "0\n");
    put("/sys/devices/system/node/possible", "0\n");
    mkdirs("/sys/kernel/mm/transparent_hugepage");
    put("/sys/kernel/mm/transparent_hugepage/enabled", "always madvise [never]\n");
    put("/sys/kernel/mm/transparent_hugepage/defrag", "always defer defer+madvise madvise [never]\n");
    static const char* const dirs[] = {
        "/sys/class/tty",  "/sys/class/input", "/sys/class/graphics", "/sys/class/drm",  "/sys/class/net",
        "/sys/class/block", "/sys/block",      "/sys/bus/pci/devices", "/sys/dev/char",  "/sys/dev/block",
        "/sys/fs/cgroup",  "/sys/firmware",    "/sys/power",          "/sys/module",     "/sys/kernel/security",
    };
    for (const char* d : dirs) mkdirs(d);
}
