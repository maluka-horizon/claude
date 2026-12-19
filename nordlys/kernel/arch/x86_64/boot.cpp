// Limine boot protocol requests and translation into the kernel's BootInfo.
#include <limine.h>
#include <kernel/arch.h>
#include <kernel/boot.h>
#include <kernel/log.h>
#include <nstd/containers.h>

extern "C" char* strncpy(char*, const char*, size_t);
extern "C" size_t strlcpy(char*, const char*, size_t);
extern "C" char* strstr(const char*, const char*);

BootInfo g_boot;

namespace {

#define LREQ __attribute__((used, section(".limine_requests"))) volatile

__attribute__((used, section(".limine_requests_start"))) volatile u64 req_start[] = LIMINE_REQUESTS_START_MARKER;
LREQ u64 base_revision[] = LIMINE_BASE_REVISION(6);
LREQ limine_hhdm_request hhdm_req = {.id = LIMINE_HHDM_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_memmap_request memmap_req = {.id = LIMINE_MEMMAP_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_framebuffer_request fb_req = {.id = LIMINE_FRAMEBUFFER_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_module_request module_req = {
    .id = LIMINE_MODULE_REQUEST_ID, .revision = 0, .response = nullptr, .internal_module_count = 0, .internal_modules = nullptr};
LREQ limine_rsdp_request rsdp_req = {.id = LIMINE_RSDP_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_executable_cmdline_request cmdline_req = {.id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_executable_address_request kaddr_req = {.id = LIMINE_EXECUTABLE_ADDRESS_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_date_at_boot_request date_req = {.id = LIMINE_DATE_AT_BOOT_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_mp_request mp_req = {.id = LIMINE_MP_REQUEST_ID, .revision = 0, .response = nullptr, .flags = 0};
LREQ limine_firmware_type_request fw_req = {.id = LIMINE_FIRMWARE_TYPE_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_stack_size_request stack_req = {.id = LIMINE_STACK_SIZE_REQUEST_ID, .revision = 0, .response = nullptr, .stack_size = 128 * 1024};
LREQ limine_bootloader_info_request bl_req = {.id = LIMINE_BOOTLOADER_INFO_REQUEST_ID, .revision = 0, .response = nullptr};
LREQ limine_tsc_frequency_request tsc_req = {.id = LIMINE_TSC_FREQUENCY_REQUEST_ID, .revision = 0, .response = nullptr};
__attribute__((used, section(".limine_requests_end"))) volatile u64 req_end[] = LIMINE_REQUESTS_END_MARKER;

// QEMU fw_cfg: lets the test harness append kernel command line options
// (-fw_cfg name=opt/nordlys/cmdline,string=...) without rebuilding the image.
bool fwcfg_read_file(const char* name, char* out, usize cap) {
    using namespace arch;
    outw(0x510, 0x0000);
    char sig[4];
    for (int i = 0; i < 4; i++) sig[i] = (char)inb(0x511);
    if (sig[0] != 'Q' || sig[1] != 'E' || sig[2] != 'M' || sig[3] != 'U') return false;
    outw(0x510, 0x0019);
    u32 count = 0;
    for (int i = 0; i < 4; i++) count = (count << 8) | inb(0x511);
    if (count > 4096) return false;
    for (u32 n = 0; n < count; n++) {
        u32 size = 0;
        u16 sel = 0;
        char fname[56];
        for (int i = 0; i < 4; i++) size = (size << 8) | inb(0x511);
        for (int i = 0; i < 2; i++) sel = (u16)((sel << 8) | inb(0x511));
        inb(0x511);
        inb(0x511);
        for (int i = 0; i < 56; i++) fname[i] = (char)inb(0x511);
        fname[55] = 0;
        if (nstd::StringView(fname) == nstd::StringView(name)) {
            outw(0x510, sel);
            usize n2 = size < cap - 1 ? size : cap - 1;
            for (usize i = 0; i < size; i++) {
                char c = (char)inb(0x511);
                if (i < n2) out[i] = c;
            }
            out[n2] = 0;
            return true;
        }
    }
    return false;
}

}  // namespace

// Called first thing on the BSP; copies everything we need out of
// bootloader-reclaimable memory.
void boot_parse_limine() {
    auto& b = g_boot;
    b.loaded_base_revision = LIMINE_LOADED_BASE_REVISION_VALID(base_revision) ? LIMINE_LOADED_BASE_REVISION(base_revision) : 0;
    if (!hhdm_req.response || !memmap_req.response || !kaddr_req.response) arch::halt_forever();
    b.hhdm_offset = hhdm_req.response->offset;
    b.kernel_phys_base = kaddr_req.response->physical_base;
    b.kernel_virt_base = kaddr_req.response->virtual_base;

    auto* mm = memmap_req.response;
    b.region_count = 0;
    for (u64 i = 0; i < mm->entry_count && b.region_count < MAX_MEM_REGIONS; i++) {
        auto* e = mm->entries[i];
        b.regions[b.region_count++] = {e->base, e->length, (MemType)e->type};
    }

    if (fb_req.response && fb_req.response->framebuffer_count > 0) {
        auto* f = fb_req.response->framebuffers[0];
        b.has_fb = true;
        b.fb.virt = static_cast<u8*>(f->address);
        b.fb.phys = reinterpret_cast<u64>(f->address) - b.hhdm_offset;
        b.fb.width = (u32)f->width;
        b.fb.height = (u32)f->height;
        b.fb.pitch = (u32)f->pitch;
        b.fb.bpp = f->bpp;
        b.fb.red_shift = f->red_mask_shift;
        b.fb.green_shift = f->green_mask_shift;
        b.fb.blue_shift = f->blue_mask_shift;
        b.fb.red_size = f->red_mask_size;
        b.fb.green_size = f->green_mask_size;
        b.fb.blue_size = f->blue_mask_size;
    }

    if (module_req.response) {
        auto* r = module_req.response;
        for (u64 i = 0; i < r->module_count && b.module_count < MAX_BOOT_MODULES; i++) {
            auto* f = r->modules[i];
            BootModule& m = b.modules[b.module_count++];
            m.virt = f->address;
            m.phys = reinterpret_cast<u64>(f->address) - b.hhdm_offset;
            m.size = f->size;
            strlcpy(m.path, f->path ? f->path : "", sizeof(m.path));
            strlcpy(m.string, f->string ? f->string : "", sizeof(m.string));
        }
    }

    b.rsdp = rsdp_req.response ? rsdp_req.response->address : nullptr;
    // Base revision 3 returned a physical RSDP address; later revisions use HHDM.
    if (b.rsdp && b.loaded_base_revision == 3) b.rsdp = phys_to_virt(reinterpret_cast<u64>(b.rsdp));

    if (cmdline_req.response && cmdline_req.response->cmdline)
        strlcpy(b.cmdline, cmdline_req.response->cmdline, sizeof(b.cmdline));
    char extra[256];
    if (fwcfg_read_file("opt/nordlys/cmdline", extra, sizeof(extra))) {
        usize len = 0;
        while (b.cmdline[len]) len++;
        if (len && len + 1 < sizeof(b.cmdline)) b.cmdline[len++] = ' ';
        strlcpy(b.cmdline + len, extra, sizeof(b.cmdline) - len);
    }

    b.boot_unix_time = date_req.response ? date_req.response->timestamp : 0;
    b.tsc_freq_hz = tsc_req.response ? tsc_req.response->frequency : 0;
    b.uefi = fw_req.response && fw_req.response->firmware_type != LIMINE_FIRMWARE_TYPE_X86BIOS;
    if (bl_req.response) {
        usize n = strlcpy(b.bootloader, bl_req.response->name, sizeof(b.bootloader));
        if (n + 2 < sizeof(b.bootloader)) {
            b.bootloader[n] = ' ';
            strlcpy(b.bootloader + n + 1, bl_req.response->version, sizeof(b.bootloader) - n - 1);
        }
    }

    if (mp_req.response) {
        auto* r = mp_req.response;
        b.bsp_lapic_id = r->bsp_lapic_id;
        for (u64 i = 0; i < r->cpu_count && b.cpu_count < MAX_CPUS; i++) {
            auto* c = r->cpus[i];
            b.cpus[b.cpu_count++] = {c->processor_id, c->lapic_id, c};
        }
    } else {
        b.cpu_count = 1;
        b.cpus[0] = {0, 0, nullptr};
    }
}

bool cmdline_get(const char* key, char* out, usize cap) {
    nstd::StringView cl(g_boot.cmdline);
    nstd::StringView k(key);
    usize i = 0;
    while (i < cl.size()) {
        while (i < cl.size() && cl[i] == ' ') i++;
        usize s = i;
        while (i < cl.size() && cl[i] != ' ') i++;
        nstd::StringView tok = cl.substr(s, i - s);
        if (tok.empty()) continue;
        isize eq = tok.find('=');
        nstd::StringView name = eq < 0 ? tok : tok.substr(0, (usize)eq);
        if (name == k) {
            if (out && cap) {
                nstd::StringView v = eq < 0 ? nstd::StringView("") : tok.substr((usize)eq + 1);
                usize n = v.size() < cap - 1 ? v.size() : cap - 1;
                for (usize j = 0; j < n; j++) out[j] = v[j];
                out[n] = 0;
            }
            return true;
        }
    }
    return false;
}

bool cmdline_has(const char* key) { return cmdline_get(key); }
