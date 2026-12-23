// CPU feature detection and per-CPU control register setup.
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/log.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);

Cpu g_cpus[MAX_CPUS];
u32 g_cpu_count = 1;
bool g_percpu_ready = false;
CpuFeatures g_cpu_features;

void percpu_init_bsp() {
    Cpu* c = &g_cpus[0];
    c->self = c;
    c->id = 0;
    c->online = true;
    arch::wrmsr(arch::MSR_GS_BASE, reinterpret_cast<u64>(c));
    arch::wrmsr(arch::MSR_KERNEL_GS_BASE, 0);
    g_percpu_ready = true;
}

void cpu_detect_features() {
    auto& f = g_cpu_features;
    u32 a, b, c, d;
    arch::cpuid(0, 0, a, b, c, d);
    u32 max_leaf = a;
    memcpy(f.vendor, &b, 4);
    memcpy(f.vendor + 4, &d, 4);
    memcpy(f.vendor + 8, &c, 4);
    f.vendor[12] = 0;
    arch::cpuid(1, 0, a, b, c, d);
    f.stepping = a & 0xF;
    f.model = ((a >> 4) & 0xF) | (((a >> 16) & 0xF) << 4);
    f.family = ((a >> 8) & 0xF) + ((a >> 20) & 0xFF);
    f.xsave = c & (1u << 26);
    f.avx = c & (1u << 28);
    f.x2apic = c & (1u << 21);
    f.rdrand = c & (1u << 30);
    f.pcid = c & (1u << 17);
    f.pat = d & (1u << 16);
    f.pge = d & (1u << 13);
    if (max_leaf >= 7) {
        arch::cpuid(7, 0, a, b, c, d);
        f.fsgsbase = b & 1;
        f.smep = b & (1u << 7);
        f.smap = b & (1u << 20);
        f.avx512 = b & (1u << 16);
    }
    arch::cpuid(0x80000000, 0, a, b, c, d);
    u32 max_ext = a;
    if (max_ext >= 0x80000001) {
        arch::cpuid(0x80000001, 0, a, b, c, d);
        f.nx = d & (1u << 20);
    }
    if (max_ext >= 0x80000004) {
        u32* br = reinterpret_cast<u32*>(f.brand);
        for (u32 i = 0; i < 3; i++) arch::cpuid(0x80000002 + i, 0, br[i * 4], br[i * 4 + 1], br[i * 4 + 2], br[i * 4 + 3]);
        f.brand[48] = 0;
    }
    if (max_ext >= 0x80000007) {
        arch::cpuid(0x80000007, 0, a, b, c, d);
        f.invariant_tsc = d & (1u << 8);
    }
    f.xsave_size = 512;
    f.xcr0 = 3;
    if (f.xsave) {
        arch::cpuid(0xD, 0, a, b, c, d);
        u64 supported = ((u64)d << 32) | a;
        // x87, SSE, AVX, and AVX-512 state components if present.
        f.xcr0 = supported & (0x1 | 0x2 | 0x4 | 0x20 | 0x40 | 0x80);
    }
}

void cpu_enable_features() {
    auto& f = g_cpu_features;
    u64 cr0 = arch::read_cr0();
    cr0 |= (1u << 1) | (1u << 5) | (1u << 16);  // MP, NE, WP
    cr0 &= ~((1ull << 2) | (1ull << 3));        // clear EM, TS
    arch::write_cr0(cr0);
    u64 cr4 = arch::read_cr4();
    cr4 |= (1u << 9) | (1u << 10);  // OSFXSR, OSXMMEXCPT
    if (f.xsave) cr4 |= (1u << 18);  // OSXSAVE
    if (f.smep) cr4 |= (1u << 20);
    arch::write_cr4(cr4);
    if (f.xsave) {
        arch::xsetbv(0, f.xcr0);
        u32 a, b, c, d;
        arch::cpuid(0xD, 0, a, b, c, d);
        f.xsave_size = b;
        f.osxsave = true;
    }
    if (f.pat) {
        // PAT0=WB PAT1=WT PAT2=UC- PAT3=UC PAT4=WP PAT5=WC PAT6=UC- PAT7=UC
        u64 pat = 0x06ull | (0x04ull << 8) | (0x07ull << 16) | (0x00ull << 24) | (0x05ull << 32) | (0x01ull << 40) |
                  (0x07ull << 48) | (0x00ull << 56);
        arch::wrmsr(arch::MSR_PAT, pat);
    }
    asm volatile("fninit");
    u32 mxcsr = 0x1F80;
    asm volatile("ldmxcsr %0" : : "m"(mxcsr));
}
