// Linux/i386 a.out executables (OMAGIC, NMAGIC, ZMAGIC, QMAGIC).
#pragma once
#include <kernel/vfs.h>
#include <kernel/vm.h>

namespace exec {

struct AoutImage {
    u32 magic = 0;
    u32 text = 0, data = 0, bss = 0, entry = 0;
    u64 text_off = 0;  // file offset of the text segment
    u64 text_addr = 0, data_addr = 0, bss_addr = 0, end = 0;
};

// Fills `img` from an a.out header; -ENOEXEC if `hdr` is not a loadable
// Linux/i386 a.out executable.
i64 aout_parse(const u8* hdr, usize n, u64 file_size, AoutImage* img);

// Maps text, data and bss into `mm`, which must be the active address space.
i64 aout_load(AddressSpace* mm, File* f, const AoutImage& img);

}  // namespace exec
