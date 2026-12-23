// nstd: minimal freestanding support library shared by the Nordlys kernel and
// native userland. No dependency on any hosted C or C++ library.
#pragma once

#include <stddef.h>
#include <stdint.h>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = unsigned long long;
using i8 = int8_t;
using i16 = int16_t;
using i32 = int32_t;
using i64 = long long;
using usize = size_t;
using isize = ptrdiff_t;
using uptr = uintptr_t;

#define NSTD_PACKED __attribute__((packed))
#define NSTD_ALIGNED(n) __attribute__((aligned(n)))
#define NSTD_NOINLINE __attribute__((noinline))
#define NSTD_ALWAYS_INLINE inline __attribute__((always_inline))
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

// Placement new without <new>.
inline void* operator new(size_t, void* p) noexcept { return p; }
inline void* operator new[](size_t, void* p) noexcept { return p; }
inline void operator delete(void*, void*) noexcept {}
inline void operator delete[](void*, void*) noexcept {}

namespace nstd {

constexpr u64 align_up(u64 v, u64 a) { return (v + a - 1) & ~(a - 1); }
constexpr u64 align_down(u64 v, u64 a) { return v & ~(a - 1); }
constexpr bool is_pow2(u64 v) { return v && !(v & (v - 1)); }
constexpr u32 log2_floor(u64 v) { return 63 - __builtin_clzll(v); }
constexpr u32 log2_ceil(u64 v) { return v <= 1 ? 0 : 64 - __builtin_clzll(v - 1); }

}  // namespace nstd
