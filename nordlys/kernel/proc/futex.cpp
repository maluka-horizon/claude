// Linux futex(2): wait/wake queues keyed by address space and user address
// (or by physical page for shared mappings).
#include <kernel/futex.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/time.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>

extern "C" i64 __get_user_u32(const void* uaddr, u32* out);
extern "C" i64 __atomic_op_user_u32(void* uaddr, int op, u32 arg, u32* old);
extern "C" i64 __cmpxchg_user_u32(void* uaddr, u32* expected, u32 desired);

using namespace err;

namespace futex {

namespace {

struct Key {
    u64 a = 0, b = 0;  // (mm, address) or (0, physical address)
    bool operator==(const Key& o) const { return a == o.a && b == o.b; }
};

struct Waiter {
    Key key;
    u32 bitset;
    volatile bool woken = false;
    WaitQueue wq;
    nstd::ListNode node;
};

struct Bucket {
    Mutex lock;
    nstd::IntrusiveList<Waiter, &Waiter::node> waiters;
};

constexpr u32 NBUCKETS = 256;
Bucket g_buckets[NBUCKETS];

u32 bucket_of(const Key& k) {
    u64 h = k.a * 0x9E3779B97F4A7C15ull ^ (k.b >> 2) * 0xC2B2AE3D27D4EB4Full;
    return (u32)(h >> 56) % NBUCKETS;
}

i64 make_key(u64 uaddr, bool priv, Key* out) {
    if (uaddr & 3) return -EINVAL;
    if (!user_range_ok(uaddr, 4)) return -EFAULT;
    Process* p = current_process();
    AddressSpace* mm = p->mm.get();
    if (!priv && mm) {
        bool shared = false;
        {
            MutexGuard g(mm->lock);
            Vma* v = mm->find_vma(uaddr);
            if (!v || uaddr < v->start) return -EFAULT;
            shared = v->flags & VMA_SHARED;
        }
        if (shared) {
            if (!mm->populate(uaddr & ~0xFFFull, 4096, false)) return -EFAULT;
            u64 phys = paging::translate(mm->pml4, uaddr);
            if (!phys) return -EFAULT;
            out->a = 0;
            out->b = phys;
            return 0;
        }
    }
    out->a = reinterpret_cast<u64>(mm);
    out->b = uaddr;
    return 0;
}

i64 read_u32(u64 uaddr, u32* v) { return copy_from_user(v, reinterpret_cast<void*>(uaddr), 4) ? 0 : -EFAULT; }

}  // namespace

i64 wait(u64 uaddr, u32 val, u64 deadline_ns, u32 bitset, bool priv) {
    if (!bitset) return -EINVAL;
    Key k;
    i64 r = make_key(uaddr, priv, &k);
    if (r < 0) return r;
    Bucket& b = g_buckets[bucket_of(k)];
    Waiter w;
    w.key = k;
    w.bitset = bitset;
    {
        MutexGuard g(b.lock);
        u32 cur;
        r = read_u32(uaddr, &cur);
        if (r < 0) return r;
        if (cur != val) return -EAGAIN;
        b.waiters.push_back(&w);
    }
    int wr = wait_event(w.wq, [&] { return w.woken; }, true, deadline_ns);
    // Synchronize with the waker (it holds the bucket lock while touching
    // `w`) before `w` goes out of scope. A requeue may have moved us to
    // another bucket, so lock the bucket of the current key.
    bool woken;
    for (;;) {
        Key cur = w.key;
        Bucket& bb = g_buckets[bucket_of(cur)];
        bb.lock.lock();
        if (w.key == cur) {
            if (w.node.linked()) bb.waiters.remove(&w);
            woken = w.woken;
            bb.lock.unlock();
            break;
        }
        bb.lock.unlock();
    }
    if (woken) return 0;
    if (wr == WAIT_TIMEOUT) return -ETIMEDOUT;
    return deadline_ns ? -EINTR : -ERESTARTSYS;
}

i64 wake(u64 uaddr, i32 n, u32 bitset, bool priv) {
    if (!bitset) return -EINVAL;
    Key k;
    i64 r = make_key(uaddr, priv, &k);
    if (r < 0) return r;
    Bucket& b = g_buckets[bucket_of(k)];
    i32 woken = 0;
    MutexGuard g(b.lock);
    for (Waiter* w = b.waiters.front(); w && woken < n;) {
        Waiter* next = b.waiters.next(w);
        if (w->key == k && (w->bitset & bitset)) {
            b.waiters.remove(w);
            w->woken = true;
            w->wq.wake_all();
            woken++;
        }
        w = next;
    }
    return woken;
}

i64 requeue(u64 uaddr, i32 nwake, i32 nrequeue, u64 uaddr2, bool cmp, u32 cmpval, bool priv) {
    Key k1, k2;
    i64 r = make_key(uaddr, priv, &k1);
    if (r < 0) return r;
    r = make_key(uaddr2, priv, &k2);
    if (r < 0) return r;
    u32 i1 = bucket_of(k1), i2 = bucket_of(k2);
    Bucket& b1 = g_buckets[i1];
    Bucket& b2 = g_buckets[i2];
    // Lock in index order.
    if (i1 <= i2) {
        b1.lock.lock();
        if (i2 != i1) b2.lock.lock();
    } else {
        b2.lock.lock();
        b1.lock.lock();
    }
    i64 result = 0;
    if (cmp) {
        u32 cur;
        r = read_u32(uaddr, &cur);
        if (r < 0) result = r;
        else if (cur != cmpval) result = -EAGAIN;
    }
    if (result == 0) {
        i32 woken = 0, moved = 0;
        for (Waiter* w = b1.waiters.front(); w;) {
            Waiter* next = b1.waiters.next(w);
            if (w->key == k1) {
                if (woken < nwake) {
                    b1.waiters.remove(w);
                    w->woken = true;
                    w->wq.wake_all();
                    woken++;
                } else if (moved < nrequeue) {
                    b1.waiters.remove(w);
                    w->key = k2;
                    b2.waiters.push_back(w);
                    moved++;
                } else {
                    break;
                }
            }
            w = next;
        }
        result = woken + moved;
    }
    if (i2 != i1) b2.lock.unlock();
    b1.lock.unlock();
    return result;
}

i64 wake_op(u64 uaddr, i32 nwake, i32 nwake2, u64 uaddr2, u32 op, bool priv) {
    // op: [31:28] operation (bit 31 = shift arg), [27:24] cmp, [23:12] oparg, [11:0] cmparg
    u32 encoded_op = (op >> 28) & 7;
    bool shift = (op >> 31) & 1;
    u32 cmp = (op >> 24) & 15;
    u32 oparg = (op >> 12) & 0xfff;
    u32 cmparg = op & 0xfff;
    if (oparg & 0x800) oparg |= 0xfffff000;  // sign extend 12 bits
    if (cmparg & 0x800) cmparg |= 0xfffff000;
    if (shift) oparg = 1u << (oparg & 31);
    int kop;
    switch (encoded_op) {
        case 0: kop = 0; break;  // SET
        case 1: kop = 1; break;  // ADD
        case 2: kop = 2; break;  // OR
        case 3: kop = 3; break;  // ANDN
        case 4: kop = 4; break;  // XOR
        default: return -ENOSYS;
    }
    if (!user_range_ok(uaddr2, 4) || (uaddr2 & 3)) return -EFAULT;
    Process* p = current_process();
    if (p->mm && !p->mm->populate(uaddr2 & ~0xFFFull, 4096, true)) return -EFAULT;
    u32 old = 0;
    if (__atomic_op_user_u32(reinterpret_cast<void*>(uaddr2), kop, oparg, &old) != 0) return -EFAULT;
    i64 woken = wake(uaddr, nwake, ~0u, priv);
    if (woken < 0) return woken;
    bool c;
    i32 so = (i32)old, sa = (i32)cmparg;
    switch (cmp) {
        case 0: c = old == cmparg; break;
        case 1: c = old != cmparg; break;
        case 2: c = so < sa; break;
        case 3: c = so <= sa; break;
        case 4: c = so > sa; break;
        case 5: c = so >= sa; break;
        default: return -ENOSYS;
    }
    if (c) {
        i64 w2 = wake(uaddr2, nwake2, ~0u, priv);
        if (w2 > 0) woken += w2;
    }
    return woken;
}

// Robust futex list walking at thread exit (FUTEX_OWNER_DIED handling).
// struct robust_list_head { void* list; long futex_offset; void* list_op_pending; }
// is 24 bytes on x86-64 and 12 bytes (32-bit pointers) for i386 programs.
void exit_robust_list(Thread* t) {
    u64 head = t->robust_list;
    bool compat = t->robust_len == 12;
    if (!head || (t->robust_len != 24 && !compat)) return;
    u64 list, pending;
    i64 off;
    if (compat) {
        u32 h[3];
        if (!copy_from_user(h, reinterpret_cast<void*>(head), sizeof(h))) return;
        list = h[0];
        off = (i32)h[1];
        pending = h[2];
    } else {
        u64 h[3];
        if (!copy_from_user(h, reinterpret_cast<void*>(head), sizeof(h))) return;
        list = h[0];
        off = (i64)h[1];
        pending = h[2];
    }
    u32 tid = t->tid;
    auto handle = [&](u64 e) {
        // Bit 0 of an entry marks a PI futex; the address arithmetic wraps at 4 GiB for i386.
        e &= ~1ull;
        u64 fa = compat ? (u64)(u32)((u32)e + (u32)off) : e + (u64)off;
        if (fa & 3) return;
        for (int tries = 0; tries < 8; tries++) {
            u32 v;
            if (read_u32(fa, &v) < 0) return;
            if ((v & 0x3fffffff) != tid) return;
            u32 nv = (v & 0x80000000u) | 0x40000000u;  // keep WAITERS, set OWNER_DIED
            u32 expect = v;
            if (__cmpxchg_user_u32(reinterpret_cast<void*>(fa), &expect, nv) != 0) return;
            if (expect != v) continue;
            if (v & 0x80000000u) wake(fa, 1, ~0u, false);
            return;
        }
    };
    u64 entry = list & ~1ull;
    for (int n = 0; entry && entry != head && n < 2048; n++) {
        u64 next = 0;
        bool ok;
        if (compat) {
            u32 n32;
            ok = copy_from_user(&n32, reinterpret_cast<void*>(entry), 4);
            next = n32;
        } else {
            ok = copy_from_user(&next, reinterpret_cast<void*>(entry), 8);
        }
        if (entry != (pending & ~1ull)) handle(entry);
        if (!ok) break;
        entry = next & ~1ull;
    }
    if (pending) handle(pending);
}

}  // namespace futex
