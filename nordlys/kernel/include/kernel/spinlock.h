#pragma once
#include <kernel/arch.h>
#include <nstd/types.h>

// Ticket spinlock. Holding a spinlock always keeps local interrupts disabled
// (the kernel is non-preemptible, so this is all that is needed to make the
// critical section atomic with respect to interrupt handlers on this CPU).
class Spinlock {
public:
    constexpr Spinlock() = default;
    constexpr explicit Spinlock(const char* name) : name_(name) {}

    // Returns previous interrupt state, to be passed to unlock().
    bool lock() {
        bool irq = arch::irq_save();
        raw_lock();
        return irq;
    }
    void unlock(bool irq) {
        raw_unlock();
        arch::irq_restore(irq);
    }
    void raw_lock();
    void raw_unlock() {
        owner_cpu_ = -1;
        __atomic_add_fetch(&serving_, 1, __ATOMIC_RELEASE);
    }
    bool try_lock_raw() {
        u32 s = __atomic_load_n(&serving_, __ATOMIC_RELAXED);
        u32 expected = s;
        return __atomic_compare_exchange_n(&next_, &expected, s + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
    }
    bool is_locked() const { return __atomic_load_n(&next_, __ATOMIC_RELAXED) != __atomic_load_n(&serving_, __ATOMIC_RELAXED); }
    const char* name() const { return name_; }

private:
    u32 next_ = 0;
    u32 serving_ = 0;
    int owner_cpu_ = -1;
    const char* name_ = "spinlock";
};

class SpinlockGuard {
public:
    explicit SpinlockGuard(Spinlock& l) : l_(l), irq_(l.lock()) {}
    ~SpinlockGuard() { l_.unlock(irq_); }
    SpinlockGuard(const SpinlockGuard&) = delete;

private:
    Spinlock& l_;
    bool irq_;
};
