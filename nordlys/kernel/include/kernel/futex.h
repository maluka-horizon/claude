#pragma once
#include <nstd/types.h>

struct Thread;

namespace futex {
// deadline_ns: absolute monotonic time, 0 = none.
i64 wait(u64 uaddr, u32 val, u64 deadline_ns, u32 bitset, bool priv);
i64 wake(u64 uaddr, i32 n, u32 bitset, bool priv);
i64 requeue(u64 uaddr, i32 nwake, i32 nrequeue, u64 uaddr2, bool cmp, u32 cmpval, bool priv);
i64 wake_op(u64 uaddr, i32 nwake, i32 nwake2, u64 uaddr2, u32 op, bool priv);
void exit_robust_list(Thread* t);
}  // namespace futex
