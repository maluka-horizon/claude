#pragma once
#include <nstd/types.h>

struct Cpu;

struct NSTD_PACKED Tss {
    u32 reserved0;
    u64 rsp0, rsp1, rsp2;
    u64 reserved1;
    u64 ist[7];
    u64 reserved2;
    u16 reserved3;
    u16 iomap_base;
};

namespace gdt {
void init_cpu(Cpu* cpu);
void set_kernel_stack(u64 rsp0);
// Installs the three per-thread TLS descriptors (or clears them when null).
void load_tls_descriptors(const u64* desc);
u64 make_user_tls_descriptor(u32 base, u32 limit, bool limit_in_pages, bool seg_32bit, bool present, bool contents_code);
}  // namespace gdt
