#pragma once
#include <nstd/types.h>

namespace acpi {

struct NSTD_PACKED SdtHeader {
    char signature[4];
    u32 length;
    u8 revision;
    u8 checksum;
    char oem_id[6];
    char oem_table_id[8];
    u32 oem_revision;
    u32 creator_id;
    u32 creator_revision;
};

struct IoApicInfo {
    u8 id;
    u32 address;
    u32 gsi_base;
};
struct IsoInfo {
    u8 source;
    u32 gsi;
    u16 flags;
};

struct Info {
    u64 lapic_address;
    IoApicInfo ioapics[8];
    usize ioapic_count;
    IsoInfo overrides[24];
    usize override_count;
    u64 hpet_address;
    u64 mcfg_base;
    u16 mcfg_segment;
    u8 mcfg_bus_start, mcfg_bus_end;
    u32 pm1a_cnt, pm1b_cnt;
    u16 slp_typa, slp_typb;
    bool s5_valid;
    u8 reset_space;  // 0 = memory, 1 = I/O
    u64 reset_addr;
    u8 reset_value;
    bool reset_valid;
    u32 smi_cmd;
    u8 acpi_enable;
    u16 boot_arch_flags;
    u32 cpu_count_madt;
};

extern Info g_info;
void init();
SdtHeader* find_table(const char* sig, int index = 0);
[[noreturn]] void shutdown();
[[noreturn]] void reboot();
}  // namespace acpi
