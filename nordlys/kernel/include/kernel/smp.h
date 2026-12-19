#pragma once
#include <nstd/types.h>

namespace smp {
// Starts all application processors reported by the bootloader and waits
// until they run their idle threads. Returns the number of online CPUs.
u32 start_aps();
u32 online_count();
// Runs fn(arg) on every other online CPU and waits for completion.
void call_on_others(void (*fn)(void*), void* arg);
}  // namespace smp

// Halts all other CPUs (used by panic()).
void smp_panic_stop_others();
