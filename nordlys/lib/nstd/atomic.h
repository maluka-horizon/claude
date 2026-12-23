#pragma once
#include "types.h"

namespace nstd {

enum class MemoryOrder : int {
    relaxed = __ATOMIC_RELAXED,
    acquire = __ATOMIC_ACQUIRE,
    release = __ATOMIC_RELEASE,
    acq_rel = __ATOMIC_ACQ_REL,
    seq_cst = __ATOMIC_SEQ_CST,
};

template <class T> class Atomic {
public:
    constexpr Atomic() : v_() {}
    constexpr Atomic(T v) : v_(v) {}
    Atomic(const Atomic&) = delete;
    Atomic& operator=(const Atomic&) = delete;

    T load(MemoryOrder o = MemoryOrder::seq_cst) const { return __atomic_load_n(&v_, (int)o); }
    void store(T v, MemoryOrder o = MemoryOrder::seq_cst) { __atomic_store_n(&v_, v, (int)o); }
    T exchange(T v, MemoryOrder o = MemoryOrder::seq_cst) { return __atomic_exchange_n(&v_, v, (int)o); }
    bool compare_exchange(T& expected, T desired, MemoryOrder o = MemoryOrder::seq_cst) {
        return __atomic_compare_exchange_n(&v_, &expected, desired, false, (int)o, __ATOMIC_RELAXED);
    }
    T fetch_add(T d, MemoryOrder o = MemoryOrder::seq_cst) { return __atomic_fetch_add(&v_, d, (int)o); }
    T fetch_sub(T d, MemoryOrder o = MemoryOrder::seq_cst) { return __atomic_fetch_sub(&v_, d, (int)o); }
    T fetch_or(T d, MemoryOrder o = MemoryOrder::seq_cst) { return __atomic_fetch_or(&v_, d, (int)o); }
    T fetch_and(T d, MemoryOrder o = MemoryOrder::seq_cst) { return __atomic_fetch_and(&v_, d, (int)o); }
    T add_fetch(T d, MemoryOrder o = MemoryOrder::seq_cst) { return __atomic_add_fetch(&v_, d, (int)o); }
    T sub_fetch(T d, MemoryOrder o = MemoryOrder::seq_cst) { return __atomic_sub_fetch(&v_, d, (int)o); }
    operator T() const { return load(); }
    T operator=(T v) {
        store(v);
        return v;
    }
    T* ptr() { return &v_; }

private:
    T v_;
};

}  // namespace nstd
