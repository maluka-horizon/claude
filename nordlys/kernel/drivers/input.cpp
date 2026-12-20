// evdev: per-client event queues for input devices.
#include <kernel/input.h>
#include <kernel/log.h>
#include <kernel/sched.h>
#include <kernel/time.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);

using namespace err;

namespace input {

namespace {

struct Event {
    i64 sec, usec;
    u16 type, code;
    i32 value;
};
static_assert(sizeof(Event) == 24);

constexpr usize RING = 512;
constexpr u32 MAX_DEVICES = 32;

struct Client {
    Device* dev;
    Event ring[RING];
    usize head = 0, count = 0;
    bool dropped = false;
    nstd::ListNode node;
};

}  // namespace

struct Device {
    DeviceInfo info;
    Spinlock lock{"input"};
    nstd::IntrusiveList<Client, &Client::node> clients;
    WaitQueue wq;
    Client* grab = nullptr;
    Event pending[32];
    usize npending = 0;
    u64 keys[(KEY_MAX + 1) / 64];  // pressed keys
};

namespace {

Device* g_devices[MAX_DEVICES];

void push(Client* c, const Event& e) {
    if (c->count == RING) {
        // Overflow: drop everything and report SYN_DROPPED (Linux semantics).
        c->head = 0;
        c->count = 0;
        c->dropped = true;
    }
    if (c->dropped) {
        Event d = e;
        d.type = EV_SYN;
        d.code = SYN_DROPPED;
        d.value = 0;
        c->ring[(c->head + c->count) % RING] = d;
        c->count++;
        c->dropped = false;
    }
    c->ring[(c->head + c->count) % RING] = e;
    c->count++;
}

class EvdevFile : public File {
public:
    explicit EvdevFile(Device* d) {
        c_.dev = d;
        bool irq = d->lock.lock();
        d->clients.push_back(&c_);
        d->lock.unlock(irq);
    }
    ~EvdevFile() override {
        Device* d = c_.dev;
        bool irq = d->lock.lock();
        d->clients.remove(&c_);
        if (d->grab == &c_) d->grab = nullptr;
        d->lock.unlock(irq);
    }
    bool is_stream() const override { return true; }
    bool can_mmap() const override { return false; }

    i64 read(UBuf buf, usize n, u64*) override {
        Device* d = c_.dev;
        if (n < sizeof(Event)) return -EINVAL;
        for (;;) {
            Event tmp[16];
            usize k = 0;
            {
                bool irq = d->lock.lock();
                while (k < 16 && c_.count && (k + 1) * sizeof(Event) <= n) {
                    tmp[k++] = c_.ring[c_.head];
                    c_.head = (c_.head + 1) % RING;
                    c_.count--;
                }
                d->lock.unlock(irq);
            }
            if (k) {
                if (!buf.write(0, tmp, k * sizeof(Event))) return -EFAULT;
                return (i64)(k * sizeof(Event));
            }
            if (flags & O_NONBLOCK) return -EAGAIN;
            int r = wait_event(d->wq, [&] { return c_.count > 0; });
            if (r == WAIT_INTR) return -ERESTARTSYS;
        }
    }

    i64 write(UBuf, usize n, u64*) override { return (i64)n; }  // LED/rep requests ignored

    u32 poll(PollTable* pt) override {
        if (pt) pt->add(c_.dev->wq);
        return (__atomic_load_n(&c_.count, __ATOMIC_RELAXED) ? (POLLIN | POLLRDNORM) : 0);
    }

    i64 ioctl(u32 cmd, u64 arg) override {
        Device* d = c_.dev;
        void* uarg = reinterpret_cast<void*>(arg);
        u32 dir = cmd >> 30, size = (cmd >> 16) & 0x3fff, type = (cmd >> 8) & 0xff, nr = cmd & 0xff;
        if (type != 'E') return -ENOTTY;
        auto put_bytes = [&](const void* src, usize len) -> i64 {
            usize k = len < size ? len : size;
            u8 zero[256];
            if (!copy_to_user(uarg, src, k)) return -EFAULT;
            if (size > k) {
                memset(zero, 0, sizeof(zero));
                usize left = size - k, off = k;
                while (left) {
                    usize c = left < sizeof(zero) ? left : sizeof(zero);
                    if (!copy_to_user(static_cast<u8*>(uarg) + off, zero, c)) return -EFAULT;
                    left -= c;
                    off += c;
                }
            }
            return (i64)k;
        };
        if (dir == 2) {  // _IOC_READ
            switch (nr) {
                case 0x01: {  // EVIOCGVERSION
                    int v = 0x010001;
                    return copy_to_user(uarg, &v, 4) ? 0 : -EFAULT;
                }
                case 0x02: {  // EVIOCGID
                    u16 id[4] = {d->info.bustype, d->info.vendor, d->info.product, d->info.version};
                    return copy_to_user(uarg, id, 8) ? 0 : -EFAULT;
                }
                case 0x03: {  // EVIOCGREP
                    u32 rep[2] = {250, 33};
                    return copy_to_user(uarg, rep, 8) ? 0 : -EFAULT;
                }
                case 0x06: {  // EVIOCGNAME
                    usize l = 0;
                    while (d->info.name[l]) l++;
                    return put_bytes(d->info.name, l + 1);
                }
                case 0x07:  // EVIOCGPHYS
                case 0x08:  // EVIOCGUNIQ
                    return put_bytes("", 1);
                case 0x09: {  // EVIOCGPROP
                    u32 props = 0;
                    return put_bytes(&props, 4);
                }
                case 0x18: {  // EVIOCGKEY
                    u64 k[(KEY_MAX + 1) / 64];
                    bool irq = d->lock.lock();
                    memcpy(k, d->keys, sizeof(k));
                    d->lock.unlock(irq);
                    return put_bytes(k, sizeof(k));
                }
                case 0x19:  // EVIOCGLED
                case 0x1a:  // EVIOCGSND
                case 0x1b: {  // EVIOCGSW
                    u64 z = 0;
                    return put_bytes(&z, 8);
                }
            }
            if (nr >= 0x20 && nr < 0x40) {  // EVIOCGBIT(ev, len)
                u32 ev = nr - 0x20;
                u64 bits[(KEY_MAX + 1) / 64];
                memset(bits, 0, sizeof(bits));
                if (ev == 0) bits[0] = d->info.evbits;
                else if (ev == EV_KEY) {
                    if (d->info.all_keys)
                        for (u32 k = 1; k < 256; k++) bits[k / 64] |= 1ull << (k % 64);
                    if (d->info.mouse_buttons)
                        for (u32 k = BTN_LEFT; k <= BTN_EXTRA; k++) bits[k / 64] |= 1ull << (k % 64);
                } else if (ev == EV_REL) bits[0] = d->info.relbits;
                else if (ev == EV_ABS) bits[0] = d->info.absbits;
                return put_bytes(bits, ev == EV_KEY ? sizeof(bits) : 8);
            }
            if (nr >= 0x40 && nr < 0x80) {  // EVIOCGABS(abs)
                u32 abs = nr - 0x40;
                i32 ai[6] = {0, 0, 0, 0, 0, 0};  // value, min, max, fuzz, flat, resolution
                if (abs == ABS_X) ai[2] = d->info.abs_max_x;
                else if (abs == ABS_Y) ai[2] = d->info.abs_max_y;
                return copy_to_user(uarg, ai, size < 24 ? size : 24) ? 0 : -EFAULT;
            }
            return -EINVAL;
        }
        if (dir == 1) {  // _IOC_WRITE
            switch (nr) {
                case 0x90: {  // EVIOCGRAB
                    bool irq = d->lock.lock();
                    i64 r = 0;
                    if (arg) {
                        if (d->grab && d->grab != &c_) r = -EBUSY;
                        else d->grab = &c_;
                    } else {
                        if (d->grab != &c_) r = -EINVAL;
                        else d->grab = nullptr;
                    }
                    d->lock.unlock(irq);
                    return r;
                }
                case 0xa0:  // EVIOCSCLOCKID
                case 0x03:  // EVIOCSREP
                case 0x91:  // EVIOCREVOKE
                    return 0;
            }
            return -EINVAL;
        }
        return -EINVAL;
    }

    Client c_;
};

i64 evdev_open(Inode* ino, u32 flags, File** out) {
    u32 minor = dev_minor(ino->rdev);
    if (minor < 64 || minor - 64 >= MAX_DEVICES) return -ENODEV;
    Device* d = g_devices[minor - 64];
    if (!d) return -ENODEV;
    auto* f = new EvdevFile(d);
    f->flags = flags;
    *out = f;
    return 0;
}

}  // namespace

void init() { register_chrdev(13, 64, MAX_DEVICES, evdev_open); }

Device* register_device(const DeviceInfo& info) {
    if (info.minor < 64 || info.minor - 64 >= MAX_DEVICES) return nullptr;
    auto* d = new Device();
    d->info = info;
    memset(d->keys, 0, sizeof(d->keys));
    g_devices[info.minor - 64] = d;
    return d;
}

void report(Device* d, u16 type, u16 code, i32 value) {
    bool irq = d->lock.lock();
    if (type == EV_KEY && code <= KEY_MAX) {
        if (value) d->keys[code / 64] |= 1ull << (code % 64);
        else d->keys[code / 64] &= ~(1ull << (code % 64));
    }
    if (d->npending < 31) {
        Event& e = d->pending[d->npending++];
        e.type = type;
        e.code = code;
        e.value = value;
    }
    d->lock.unlock(irq);
}

void sync(Device* d) {
    u64 now = time::realtime_ns();
    i64 sec = (i64)(now / 1000000000ull), usec = (i64)((now % 1000000000ull) / 1000);
    bool irq = d->lock.lock();
    if (d->npending) {
        Event& s = d->pending[d->npending++];
        s.type = EV_SYN;
        s.code = SYN_REPORT;
        s.value = 0;
        for (usize i = 0; i < d->npending; i++) {
            d->pending[i].sec = sec;
            d->pending[i].usec = usec;
        }
        if (d->grab) {
            for (usize i = 0; i < d->npending; i++) push(d->grab, d->pending[i]);
        } else {
            for (Client* c : d->clients)
                for (usize i = 0; i < d->npending; i++) push(c, d->pending[i]);
        }
        d->npending = 0;
    }
    d->lock.unlock(irq);
    d->wq.wake_all();
}

bool grabbed(Device* d) { return __atomic_load_n(&d->grab, __ATOMIC_RELAXED) != nullptr; }

}  // namespace input
