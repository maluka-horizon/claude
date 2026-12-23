// Character device registry and the memory devices (/dev/null, zero, full,
// random, urandom, kmsg).
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/time.h>
#include <kernel/vfs.h>

extern "C" void* memset(void*, int, size_t);

using namespace err;

namespace {

struct ChrDev {
    u32 major, minor_first, minor_count;
    CharDevOpen open;
};
ChrDev g_chrdevs[64];
usize g_nchrdevs = 0;
Spinlock g_chr_lock("chrdev");

// ---- random numbers ------------------------------------------------------------
u64 g_rng_state[4];
Spinlock g_rng_lock("rng");
bool g_rng_seeded = false;

inline u64 rotl(u64 x, int k) { return (x << k) | (x >> (64 - k)); }

bool rdrand64(u64* out) {
    for (int i = 0; i < 10; i++) {
        unsigned char ok;
        u64 v;
        asm volatile("rdrand %0; setc %1" : "=r"(v), "=qm"(ok));
        if (ok) {
            *out = v;
            return true;
        }
    }
    return false;
}

u64 xoshiro_next() {
    u64* s = g_rng_state;
    u64 result = rotl(s[1] * 5, 7) * 9;
    u64 t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl(s[3], 45);
    return result;
}

}  // namespace

bool g_has_rdrand = false;

void random_init() {
    u32 a, b, c, d;
    arch::cpuid(1, 0, a, b, c, d);
    g_has_rdrand = c & (1u << 30);
    u64 seed = arch::rdtsc() ^ time::realtime_ns();
    for (int i = 0; i < 4; i++) {
        u64 r = 0;
        if (g_has_rdrand) rdrand64(&r);
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        g_rng_state[i] = seed ^ r ^ arch::rdtsc();
    }
    g_rng_seeded = true;
}

void random_fill(void* buf, usize n) {
    if (!g_rng_seeded) random_init();
    u8* p = static_cast<u8*>(buf);
    while (n) {
        u64 v;
        if (!(g_has_rdrand && rdrand64(&v))) {
            bool irq = g_rng_lock.lock();
            v = xoshiro_next() ^ arch::rdtsc();
            g_rng_lock.unlock(irq);
        }
        usize k = n < 8 ? n : 8;
        for (usize i = 0; i < k; i++) p[i] = (u8)(v >> (8 * i));
        p += k;
        n -= k;
    }
}

void register_chrdev(u32 major, u32 minor_first, u32 minor_count, CharDevOpen open) {
    SpinlockGuard g(g_chr_lock);
    if (g_nchrdevs < 64) g_chrdevs[g_nchrdevs++] = {major, minor_first, minor_count, open};
}

i64 open_chrdev(Inode* ino, u32 flags, File** out) {
    u32 maj = dev_major(ino->rdev), min = dev_minor(ino->rdev);
    CharDevOpen fn = nullptr;
    {
        SpinlockGuard g(g_chr_lock);
        for (usize i = 0; i < g_nchrdevs; i++) {
            const ChrDev& d = g_chrdevs[i];
            if (d.major == maj && min >= d.minor_first && min < d.minor_first + d.minor_count) {
                fn = d.open;
                break;
            }
        }
    }
    if (!fn) return -ENXIO;
    return fn(ino, flags, out);
}

namespace {

class MemDevFile : public File {
public:
    explicit MemDevFile(u32 minor) : minor_(minor) {}
    i64 read(UBuf buf, usize n, u64* pos) override {
        switch (minor_) {
            case 3: return 0;  // null
            case 5:            // zero
            case 7:            // full
                if (!buf.zero(0, n)) return -EFAULT;
                *pos += n;
                return (i64)n;
            case 8:
            case 9: {  // random, urandom
                u8 tmp[256];
                usize done = 0;
                while (done < n) {
                    usize k = n - done < sizeof(tmp) ? n - done : sizeof(tmp);
                    random_fill(tmp, k);
                    if (!buf.write(done, tmp, k)) return done ? (i64)done : -EFAULT;
                    done += k;
                }
                return (i64)n;
            }
            case 11: {  // kmsg: the kernel log ring as text
                usize cap = n < 65536 ? n : 65536;
                char* tmp = static_cast<char*>(kmalloc(cap));
                if (!tmp) return -ENOMEM;
                usize k = log_read_ring(tmp, cap, (usize)*pos);
                i64 r = k ? (buf.write(0, tmp, k) ? (i64)k : -EFAULT) : 0;
                if (r > 0) *pos += (u64)r;
                kfree(tmp);
                return r;
            }
        }
        return -EINVAL;
    }
    i64 write(UBuf buf, usize n, u64*) override {
        if (minor_ == 7) return -ENOSPC;
        if (minor_ == 11) {
            char tmp[256];
            usize k = n < sizeof(tmp) - 1 ? n : sizeof(tmp) - 1;
            if (!buf.read(0, tmp, k)) return -EFAULT;
            tmp[k] = 0;
            kprintf("%s", tmp);
        }
        return (i64)n;
    }
    i64 seek(i64, int) override { return 0; }
    u32 poll(PollTable*) override { return POLLIN | POLLOUT | POLLRDNORM | POLLWRNORM; }
    i64 fault_page(u64, PageRef* out) override {
        if (minor_ != 5) return -ENODEV;
        // Private mappings of /dev/zero behave like anonymous memory: hand out
        // fresh zero pages (copied on write anyway).
        u64 p = pmm::alloc_page(true);
        if (!p) return -ENOMEM;
        out->phys = p;
        out->noref = false;
        return 0;
    }
    bool can_mmap() const override { return minor_ == 5; }

private:
    u32 minor_;
};

i64 memdev_open(Inode* ino, u32, File** out) {
    *out = new MemDevFile(dev_minor(ino->rdev));
    return *out ? 0 : -ENOMEM;
}

}  // namespace

void devices_init() {
    random_init();
    register_chrdev(1, 0, 16, memdev_open);
}

// Creates the standard device nodes in the (tmpfs) /dev directory.
void devfs_populate() {
    Path none;
    struct Node {
        const char* path;
        u32 mode;
        u32 major, minor;
    };
    static const Node nodes[] = {
        {"/dev/null", S_IFCHR | 0666, 1, 3},    {"/dev/zero", S_IFCHR | 0666, 1, 5},
        {"/dev/full", S_IFCHR | 0666, 1, 7},    {"/dev/random", S_IFCHR | 0666, 1, 8},
        {"/dev/urandom", S_IFCHR | 0666, 1, 9}, {"/dev/kmsg", S_IFCHR | 0644, 1, 11},
        {"/dev/tty", S_IFCHR | 0666, 5, 0},     {"/dev/console", S_IFCHR | 0600, 5, 1},
        {"/dev/ptmx", S_IFCHR | 0666, 5, 2},    {"/dev/tty0", S_IFCHR | 0620, 4, 0},
        {"/dev/tty1", S_IFCHR | 0620, 4, 1},    {"/dev/ttyS0", S_IFCHR | 0660, 4, 64},
        {"/dev/fb0", S_IFCHR | 0660, 29, 0},    {"/dev/input/event0", S_IFCHR | 0660, 13, 64},
        {"/dev/input/event1", S_IFCHR | 0660, 13, 65},
    };
    vfs::mkdir(none, "/dev/pts", 0755);
    vfs::mkdir(none, "/dev/shm", 01777);
    vfs::mkdir(none, "/dev/input", 0755);
    vfs::mkdir(none, "/dev/dri", 0755);
    for (const Node& n : nodes) vfs::mknod(none, n.path, n.mode, make_dev(n.major, n.minor));
    vfs::symlink("/proc/self/fd", none, "/dev/fd");
    vfs::symlink("/proc/self/fd/0", none, "/dev/stdin");
    vfs::symlink("/proc/self/fd/1", none, "/dev/stdout");
    vfs::symlink("/proc/self/fd/2", none, "/dev/stderr");
}
