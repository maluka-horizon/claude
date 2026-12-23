#pragma once
#include <nstd/types.h>

namespace time {
// Nanoseconds since boot (TSC based once calibrated, 0 before).
u64 monotonic_ns();
// Wall clock (Unix epoch) in nanoseconds.
u64 realtime_ns();
void set_realtime_ns(u64 ns);
void init_early();       // TSC calibration (BSP)
u64 tsc_hz();
void busy_wait_us(u64 us);
constexpr u64 NS_PER_SEC = 1000000000ull;
}  // namespace time
