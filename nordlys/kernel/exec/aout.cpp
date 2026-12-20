// a.out (Linux/i386 "QMAGIC"/"ZMAGIC"/"NMAGIC"/"OMAGIC") recognition.
// Loading is implemented with the i386 compatibility layer (milestone 5);
// until then exec reports ENOEXEC for these images.
#include <nstd/types.h>

i64 aout_probe(const u8* hdr, usize n) {
    if (n < 32) return 0;
    u32 info = (u32)hdr[0] | ((u32)hdr[1] << 8) | ((u32)hdr[2] << 16) | ((u32)hdr[3] << 24);
    u32 magic = info & 0xffff;
    u32 machine = (info >> 16) & 0xff;
    bool known = magic == 0407 || magic == 0410 || magic == 0413 || magic == 0314;
    if (!known) return 0;
    if (machine != 100 && machine != 0) return 0;  // M_386 (0 = old SunOS-style headers)
    return 1;
}
