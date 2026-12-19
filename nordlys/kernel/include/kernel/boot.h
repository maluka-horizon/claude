#pragma once
#include <nstd/types.h>

enum class MemType : u32 {
    Usable = 0,
    Reserved = 1,
    AcpiReclaimable = 2,
    AcpiNvs = 3,
    Bad = 4,
    BootloaderReclaimable = 5,
    KernelAndModules = 6,
    Framebuffer = 7,
    ReservedMapped = 8,
};

struct MemRegion {
    u64 base;
    u64 length;
    MemType type;
};

struct BootModule {
    u64 phys;
    void* virt;
    u64 size;
    char path[128];
    char string[64];
};

struct BootFramebuffer {
    u64 phys;
    u8* virt;
    u32 width, height, pitch, bpp;
    u8 red_shift, green_shift, blue_shift;
    u8 red_size, green_size, blue_size;
};

struct BootCpu {
    u32 processor_id;
    u32 lapic_id;
    void* limine_info;  // struct limine_mp_info*
};

constexpr usize MAX_MEM_REGIONS = 256;
constexpr usize MAX_BOOT_MODULES = 8;
constexpr usize MAX_CPUS = 64;

struct BootInfo {
    u64 hhdm_offset;
    u64 kernel_phys_base;
    u64 kernel_virt_base;
    MemRegion regions[MAX_MEM_REGIONS];
    usize region_count;
    BootFramebuffer fb;
    bool has_fb;
    BootModule modules[MAX_BOOT_MODULES];
    usize module_count;
    void* rsdp;  // virtual (HHDM) address or nullptr
    char cmdline[512];
    i64 boot_unix_time;
    u64 tsc_freq_hz;  // 0 if unknown
    bool uefi;
    BootCpu cpus[MAX_CPUS];
    usize cpu_count;
    u32 bsp_lapic_id;
    u64 loaded_base_revision;
    char bootloader[64];
};

extern BootInfo g_boot;

inline u64 hhdm() { return g_boot.hhdm_offset; }
template <class T = void> inline T* phys_to_virt(u64 p) { return reinterpret_cast<T*>(p + g_boot.hhdm_offset); }
inline u64 virt_to_phys_hhdm(const void* v) { return reinterpret_cast<u64>(v) - g_boot.hhdm_offset; }

// Returns true if the boot command line contains `key` (as `key` or `key=...`);
// copies the value (if any) into `out`.
bool cmdline_get(const char* key, char* out = nullptr, usize cap = 0);
bool cmdline_has(const char* key);
