// ACPI static table parsing (MADT, HPET, FADT, MCFG, DSDT \_S5) and
// power-off / reset.
#include <kernel/acpi.h>
#include <kernel/arch.h>
#include <kernel/boot.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/time.h>

extern "C" int memcmp(const void*, const void*, size_t);

namespace acpi {

Info g_info;

namespace {

struct NSTD_PACKED Rsdp {
    char signature[8];
    u8 checksum;
    char oem_id[6];
    u8 revision;
    u32 rsdt_address;
    u32 length;
    u64 xsdt_address;
    u8 ext_checksum;
    u8 reserved[3];
};

SdtHeader* g_root = nullptr;
bool g_xsdt = false;

template <class T = void> T* map_phys(u64 phys, u64 len) {
    paging::map_mmio(phys, len, paging::CACHE_WB);
    return phys_to_virt<T>(phys);
}

SdtHeader* map_table(u64 phys) {
    auto* h = map_phys<SdtHeader>(phys, sizeof(SdtHeader));
    return map_phys<SdtHeader>(phys, h->length);
}

template <class T> T rd(const u8* p, usize off) {
    T v;
    __builtin_memcpy(&v, p + off, sizeof(T));
    return v;
}

void parse_madt(SdtHeader* h) {
    const u8* p = reinterpret_cast<const u8*>(h);
    g_info.lapic_address = rd<u32>(p, 36);
    usize off = 44;
    while (off + 2 <= h->length) {
        u8 type = p[off], len = p[off + 1];
        if (len < 2) break;
        switch (type) {
            case 0:
                if (rd<u32>(p, off + 4) & 1) g_info.cpu_count_madt++;
                break;
            case 1:
                if (g_info.ioapic_count < 8)
                    g_info.ioapics[g_info.ioapic_count++] = {p[off + 2], rd<u32>(p, off + 4), rd<u32>(p, off + 8)};
                break;
            case 2:
                if (g_info.override_count < 24)
                    g_info.overrides[g_info.override_count++] = {p[off + 3], rd<u32>(p, off + 4), rd<u16>(p, off + 8)};
                break;
            case 5:
                g_info.lapic_address = rd<u64>(p, off + 4);
                break;
            case 9:
                if (rd<u32>(p, off + 8) & 1) g_info.cpu_count_madt++;
                break;
            default:
                break;
        }
        off += len;
    }
}

u32 aml_pkglen(const u8*& p) {
    u8 lead = *p++;
    u32 follow = lead >> 6;
    if (follow == 0) return lead & 0x3F;
    u32 len = lead & 0x0F;
    for (u32 i = 0; i < follow; i++) len |= (u32)(*p++) << (4 + 8 * i);
    return len;
}

bool aml_int(const u8*& p, u16& out) {
    u8 op = *p++;
    switch (op) {
        case 0x00: out = 0; return true;
        case 0x01: out = 1; return true;
        case 0xFF: out = 0xFFFF; return true;
        case 0x0A: out = *p++; return true;
        case 0x0B: out = (u16)(p[0] | (p[1] << 8)); p += 2; return true;
        default: return false;
    }
}

void parse_s5(SdtHeader* dsdt) {
    const u8* b = reinterpret_cast<const u8*>(dsdt) + sizeof(SdtHeader);
    usize n = dsdt->length - sizeof(SdtHeader);
    for (usize i = 1; i + 8 < n; i++) {
        if (memcmp(b + i, "_S5_", 4) != 0) continue;
        if (!(b[i - 1] == 0x08 || (i >= 2 && b[i - 2] == 0x08 && b[i - 1] == '\\'))) continue;
        const u8* p = b + i + 4;
        if (*p++ != 0x12) continue;
        aml_pkglen(p);
        p++;  // NumElements
        u16 a, c;
        if (!aml_int(p, a)) continue;
        if (!aml_int(p, c)) c = 0;
        g_info.slp_typa = a;
        g_info.slp_typb = c;
        g_info.s5_valid = true;
        return;
    }
}

void parse_fadt(SdtHeader* h) {
    const u8* p = reinterpret_cast<const u8*>(h);
    g_info.smi_cmd = rd<u32>(p, 48);
    g_info.acpi_enable = p[52];
    g_info.pm1a_cnt = rd<u32>(p, 64);
    g_info.pm1b_cnt = rd<u32>(p, 68);
    if (h->length >= 111) g_info.boot_arch_flags = rd<u16>(p, 109);
    if (h->length >= 129) {
        u32 flags = rd<u32>(p, 112);
        if (flags & (1u << 10)) {
            g_info.reset_space = p[116];
            g_info.reset_addr = rd<u64>(p, 120);
            g_info.reset_value = p[128];
            g_info.reset_valid = g_info.reset_space <= 1;
        }
    }
    u64 dsdt = rd<u32>(p, 40);
    if (h->length >= 148) {
        u64 x = rd<u64>(p, 140);
        if (x) dsdt = x;
    }
    if (dsdt) parse_s5(map_table(dsdt));
}

}  // namespace

SdtHeader* find_table(const char* sig, int index) {
    if (!g_root) return nullptr;
    usize entries = (g_root->length - sizeof(SdtHeader)) / (g_xsdt ? 8 : 4);
    const u8* base = reinterpret_cast<const u8*>(g_root) + sizeof(SdtHeader);
    for (usize i = 0; i < entries; i++) {
        u64 phys = g_xsdt ? rd<u64>(base, i * 8) : rd<u32>(base, i * 4);
        if (!phys) continue;
        SdtHeader* h = map_table(phys);
        if (memcmp(h->signature, sig, 4) == 0 && index-- == 0) return h;
    }
    return nullptr;
}

void init() {
    if (!g_boot.rsdp) {
        LOGW("acpi", "no RSDP; assuming legacy defaults");
        g_info.lapic_address = 0xFEE00000;
        return;
    }
    auto* r = static_cast<Rsdp*>(g_boot.rsdp);
    if (r->revision >= 2 && r->xsdt_address) {
        g_root = map_table(r->xsdt_address);
        g_xsdt = true;
    } else {
        g_root = map_table(r->rsdt_address);
    }
    if (auto* madt = find_table("APIC")) parse_madt(madt);
    if (!g_info.lapic_address) g_info.lapic_address = 0xFEE00000;
    if (auto* hpet = find_table("HPET")) g_info.hpet_address = rd<u64>(reinterpret_cast<const u8*>(hpet), 44);
    if (auto* fadt = find_table("FACP")) parse_fadt(fadt);
    if (auto* mcfg = find_table("MCFG"); mcfg && mcfg->length >= 60) {
        const u8* p = reinterpret_cast<const u8*>(mcfg);
        g_info.mcfg_base = rd<u64>(p, 44);
        g_info.mcfg_segment = rd<u16>(p, 52);
        g_info.mcfg_bus_start = p[54];
        g_info.mcfg_bus_end = p[55];
    }
    LOGI("acpi", "rev %u %s: %u CPUs, %zu IOAPIC(s), HPET %s, ECAM %s, S5 %s", r->revision, g_xsdt ? "XSDT" : "RSDT",
         g_info.cpu_count_madt, g_info.ioapic_count, g_info.hpet_address ? "yes" : "no",
         g_info.mcfg_base ? "yes" : "no", g_info.s5_valid ? "yes" : "no");
}

[[noreturn]] void shutdown() {
    arch::cli();
    // Test runs boot QEMU with an isa-debug-exit device; exit status 1 = clean shutdown.
    if (cmdline_has("qemu_debug_exit")) arch::outb(0xf4, 0x00);
    if (g_info.s5_valid && g_info.pm1a_cnt) {
        if (g_info.smi_cmd && g_info.acpi_enable && !(arch::inw((u16)g_info.pm1a_cnt) & 1)) {
            arch::outb((u16)g_info.smi_cmd, g_info.acpi_enable);
            for (int i = 0; i < 300 && !(arch::inw((u16)g_info.pm1a_cnt) & 1); i++) time::busy_wait_us(1000);
        }
        arch::outw((u16)g_info.pm1a_cnt, (u16)((g_info.slp_typa << 10) | (1 << 13)));
        if (g_info.pm1b_cnt) arch::outw((u16)g_info.pm1b_cnt, (u16)((g_info.slp_typb << 10) | (1 << 13)));
    }
    // QEMU/Bochs fallbacks
    arch::outw(0x604, 0x2000);
    arch::outw(0xB004, 0x2000);
    arch::halt_forever();
}

[[noreturn]] void reboot() {
    arch::cli();
    if (g_info.reset_valid) {
        if (g_info.reset_space == 1) arch::outb((u16)g_info.reset_addr, g_info.reset_value);
        else *map_phys<volatile u8>(g_info.reset_addr, 1) = g_info.reset_value;
    }
    for (int i = 0; i < 1000 && (arch::inb(0x64) & 2); i++) time::busy_wait_us(10);
    arch::outb(0x64, 0xFE);
    arch::outb(0xCF9, 0x06);
    // Triple fault as last resort.
    struct NSTD_PACKED {
        u16 l;
        u64 b;
    } idt{0, 0};
    asm volatile("lidt %0; int3" : : "m"(idt));
    arch::halt_forever();
}

}  // namespace acpi
