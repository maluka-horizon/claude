// Pseudo terminals: /dev/ptmx (master multiplexer) and devpts (/dev/pts/N).
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/tty.h>
#include <kernel/vm.h>
#include <nstd/format.h>

extern "C" void* memcpy(void*, const void*, size_t);

using namespace err;
using nstd::String;
using nstd::StringView;

namespace tty {

namespace {

constexpr u32 PTY_MAX = 256;
constexpr usize PTY_RING = 16384;
constexpr u32 PTS_MAJOR = 136;

struct PtyPair {
    u32 index;
    Tty* slave;
    // Output of the slave (read by the master side).
    Spinlock ring_lock{"pty"};
    u8* ring;
    usize head = 0, count = 0;
    WaitQueue master_rd_wq;
    bool locked = true;  // TIOCSPTLCK
    volatile bool master_open = true;
    bool slave_opened = false;
    u32 uid = 0, gid = 5;
};

// Lifetime: the pair is owned by its slave tty (Tty::priv) and freed with it.
// g_ptys holds the pairs whose master is open.
PtyPair* g_ptys[PTY_MAX];
Spinlock g_pty_lock("ptys");
SuperBlock* g_devpts_sb = nullptr;

// Returns the pair with a reference on its slave tty (release with tty::put).
PtyPair* pair_get(u32 index) {
    if (index >= PTY_MAX) return nullptr;
    bool irq = g_pty_lock.lock();
    PtyPair* p = g_ptys[index];
    if (p) tty::get(p->slave);
    g_pty_lock.unlock(irq);
    return p;
}

struct SlaveDriver : TtyDriver {
    void write(Tty* t, const u8* data, usize n) override {
        auto* p = static_cast<PtyPair*>(t->priv);
        if (!p->master_open) return;
        bool irq = p->ring_lock.lock();
        for (usize i = 0; i < n && p->count < PTY_RING; i++) {
            p->ring[(p->head + p->count) % PTY_RING] = data[i];
            p->count++;
        }
        p->ring_lock.unlock(irq);
        p->master_rd_wq.wake_all();
    }
    usize write_room(Tty* t) override {
        auto* p = static_cast<PtyPair*>(t->priv);
        if (!p->master_open) return PTY_RING;  // output is discarded
        return PTY_RING - __atomic_load_n(&p->count, __ATOMIC_RELAXED);
    }
    void last_close(Tty* t) override { static_cast<PtyPair*>(t->priv)->master_rd_wq.wake_all(); }
    void destroy(Tty* t) override {
        auto* p = static_cast<PtyPair*>(t->priv);
        kfree(p->ring);
        delete p;
        t->priv = nullptr;
    }
};
SlaveDriver g_slave_driver;

class MasterFile : public File {
public:
    explicit MasterFile(PtyPair* p) : p_(p) {}
    ~MasterFile() override {
        Tty* t = p_->slave;
        {
            bool irq = g_pty_lock.lock();
            g_ptys[p_->index] = nullptr;
            g_pty_lock.unlock(irq);
        }
        p_->master_open = false;
        tty::hangup(t);
        tty::put(t);  // the master's reference (may free the pair)
    }
    bool is_stream() const override { return true; }
    bool can_mmap() const override { return false; }

    bool slave_gone() const { return p_->slave_opened && __atomic_load_n(&p_->slave->opens, __ATOMIC_ACQUIRE) == 0; }

    i64 read(UBuf buf, usize n, u64*) override {
        if (!n) return 0;
        for (;;) {
            u8 tmp[512];
            usize k = 0;
            {
                bool irq = p_->ring_lock.lock();
                while (k < sizeof(tmp) && k < n && p_->count) {
                    tmp[k++] = p_->ring[p_->head];
                    p_->head = (p_->head + 1) % PTY_RING;
                    p_->count--;
                }
                p_->ring_lock.unlock(irq);
            }
            if (k) {
                p_->slave->write_wq.wake_all();
                if (!buf.write(0, tmp, k)) return -EFAULT;
                return (i64)k;
            }
            if (slave_gone()) return -EIO;
            if (flags & O_NONBLOCK) return -EAGAIN;
            int r = wait_event(p_->master_rd_wq, [&] { return p_->count > 0 || slave_gone(); });
            if (r == WAIT_INTR) return -ERESTARTSYS;
        }
    }

    i64 write(UBuf buf, usize n, u64*) override { return tty::input_from(p_->slave, buf, n, flags & O_NONBLOCK); }

    u32 poll(PollTable* pt) override {
        if (pt) {
            pt->add(p_->master_rd_wq);
            pt->add(p_->slave->write_wq);
        }
        u32 m = 0;
        if (__atomic_load_n(&p_->count, __ATOMIC_RELAXED)) m |= POLLIN | POLLRDNORM;
        if (slave_gone()) m |= POLLHUP;
        if (input_room(p_->slave)) m |= POLLOUT | POLLWRNORM;
        return m;
    }

    i64 ioctl(u32 cmd, u64 arg) override {
        void* uarg = reinterpret_cast<void*>(arg);
        switch (cmd) {
            case 0x80045430: {  // TIOCGPTN
                u32 v = p_->index;
                return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
            }
            case 0x40045431: {  // TIOCSPTLCK
                int v;
                if (!copy_from_user(&v, uarg, 4)) return -EFAULT;
                p_->locked = v != 0;
                return 0;
            }
            case 0x80045439: {  // TIOCGPTLCK
                int v = p_->locked;
                return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
            }
            case 0x541B: {  // FIONREAD
                int v = (int)__atomic_load_n(&p_->count, __ATOMIC_RELAXED);
                return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
            }
            case 0x5414: {  // TIOCSWINSZ (on the master: resize the terminal)
                Winsize w;
                if (!copy_from_user(&w, uarg, sizeof(w))) return -EFAULT;
                Tty* t = p_->slave;
                bool changed = w.rows != t->ws.rows || w.cols != t->ws.cols;
                t->ws = w;
                if (changed && t->pgrp > 0) sig::send_group(t->pgrp, sig::SIGWINCH, nullptr);
                return 0;
            }
            case 0x540E:  // TIOCSCTTY on a master is not supported
                return -EINVAL;
        }
        // termios and the rest act on the slave.
        return tty::ioctl(p_->slave, this, cmd, arg);
    }

    PtyPair* p_;
};

// ---- devpts ---------------------------------------------------------------------
class PtsInode : public Inode {
public:
    PtsInode(SuperBlock* sb, u32 index, u32 uid_, u32 gid_)
        : Inode(sb, 3 + index, S_IFCHR | 0620) {
        rdev = make_dev(PTS_MAJOR, index);
        uid = uid_;
        gid = gid_;
    }
};

class PtmxInode : public Inode {
public:
    explicit PtmxInode(SuperBlock* sb) : Inode(sb, 2, S_IFCHR | 0666) { rdev = make_dev(5, 2); }
};

class PtsRoot : public Inode {
public:
    explicit PtsRoot(SuperBlock* sb) : Inode(sb, 1, S_IFDIR | 0755) { nlink = 2; }

    i64 lookup(StringView name, Inode** out) override {
        if (name == StringView("ptmx")) {
            *out = new PtmxInode(sb);
            return 0;
        }
        u32 idx = 0;
        if (name.empty() || name.size() > 4) return -ENOENT;
        for (char c : name) {
            if (c < '0' || c > '9') return -ENOENT;
            idx = idx * 10 + (u32)(c - '0');
        }
        if (name.size() > 1 && name[0] == '0') return -ENOENT;
        PtyPair* p = pair_get(idx);
        if (!p) return -ENOENT;
        u32 u = p->uid, g = p->gid;
        tty::put(p->slave);
        *out = new PtsInode(sb, idx, u, g);
        return 0;
    }

    i64 readdir(u64* pos, DirEmit emit, void* ctx) override {
        i64 count = 0;
        while (*pos < 3) {
            bool ok;
            if (*pos == 0) ok = emit(ctx, ".", ino, DT_DIR);
            else if (*pos == 1) ok = emit(ctx, "..", ino, DT_DIR);
            else ok = emit(ctx, "ptmx", 2, DT_CHR);
            if (!ok) return count;
            (*pos)++;
            count++;
        }
        while (*pos - 3 < PTY_MAX) {
            u32 idx = (u32)(*pos - 3);
            bool live;
            {
                bool irq = g_pty_lock.lock();
                live = g_ptys[idx] != nullptr;
                g_pty_lock.unlock(irq);
            }
            if (live) {
                char nb[12];
                usize n = nstd::snformat(nb, sizeof(nb), "%u", idx);
                if (!emit(ctx, StringView(nb, n), 3 + idx, DT_CHR)) return count;
                count++;
            }
            (*pos)++;
        }
        return count;
    }
};

struct DevptsSuper : SuperBlock {
    DevptsSuper() {
        fstype = "devpts";
        dev = 0x2000;
    }
    i64 statfs(void* out) override {
        SuperBlock::statfs(out);
        static_cast<u64*>(out)[0] = 0x1cd1;  // DEVPTS_SUPER_MAGIC
        return 0;
    }
};

i64 devpts_mount(const char*, u32, const char*, SuperBlock** out) {
    if (!g_devpts_sb) {
        auto* sb = new DevptsSuper();
        sb->root = new PtsRoot(sb);
        g_devpts_sb = sb;
    }
    // A single instance is shared by every mount.
    *out = g_devpts_sb;
    return 0;
}

const FileSystemType g_devpts_type = {"devpts", devpts_mount, true};

i64 ptmx_open(Inode*, u32 flags, File** out) {
    auto* p = new PtyPair();
    p->ring = static_cast<u8*>(kmalloc(PTY_RING));
    if (!p->ring) {
        delete p;
        return -ENOMEM;
    }
    Thread* th = current_thread();
    if (!th->kernel_thread) p->uid = th->process->cred.euid;
    // The slave tty owns the pair; its creation reference belongs to the master.
    Tty* t = alloc("pts", &g_slave_driver, false);
    t->priv = p;
    p->slave = t;
    {
        bool irq = g_pty_lock.lock();
        u32 idx = PTY_MAX;
        for (u32 i = 0; i < PTY_MAX; i++)
            if (!g_ptys[i]) {
                idx = i;
                break;
            }
        if (idx < PTY_MAX) {
            p->index = idx;
            g_ptys[idx] = p;
        }
        g_pty_lock.unlock(irq);
        if (idx == PTY_MAX) {
            p->master_open = false;
            tty::put(t);
            return -ENOSPC;
        }
    }
    char name[16];
    nstd::snformat(name, sizeof(name), "pts/%u", p->index);
    t->name = String(name);
    t->index = p->index;
    auto* f = new MasterFile(p);
    f->flags = flags;
    *out = f;
    return 0;
}

i64 pts_open(Inode* ino, u32 flags, File** out) {
    u32 idx = dev_minor(ino->rdev);
    PtyPair* p = pair_get(idx);
    if (!p) return -EIO;
    Tty* t = p->slave;
    if (p->locked || !p->master_open) {
        tty::put(t);
        return -EIO;
    }
    p->slave_opened = true;
    *out = open_file(t, flags);  // holds its own tty reference
    maybe_set_ctty(t, flags);
    tty::put(t);
    return 0;
}

}  // namespace

void pty_init() {
    register_filesystem(&g_devpts_type);
    register_chrdev(5, 2, 1, ptmx_open);
    register_chrdev(PTS_MAJOR, 0, 256, pts_open);
}

}  // namespace tty
