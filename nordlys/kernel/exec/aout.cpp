// Linux/i386 a.out executables, as loaded by Linux' binfmt_aout:
//
//   OMAGIC 0407  impure: text+data in one writable region at 0, file offset 32
//   NMAGIC 0410  pure: text at 0, data at the next 1 KiB segment, offset 32
//   ZMAGIC 0413  demand paged: text at 0, data at the next segment, offset 1024
//   QMAGIC 0314  compact demand paged: header is part of the text at 0x1000
//
// The program runs with the i386 personality (int 0x80 system calls). The
// segments are copied into anonymous memory, so file offsets need not be
// page aligned; text pages that hold no data are then made read-only.
// Programs that are linked against a.out shared libraries (uselib(2)) are
// not supported, only statically linked ones.
#include "aout.h"

#include <kernel/log.h>
#include <kernel/mm.h>

extern "C" void* memcpy(void*, const void*, size_t);

using namespace err;

namespace exec {

namespace {

constexpr u32 OMAGIC = 0407, NMAGIC = 0410, ZMAGIC = 0413, QMAGIC = 0314;
constexpr u32 M_386 = 100;
constexpr u64 SEGMENT_SIZE = 1024;      // <a.out.h> of Linux/i386
constexpr u64 IMAGE_LIMIT = 0xc0000000;  // keep room for mmap and the stack

// Copies file bytes [off, off + n) to user address `addr`.
i64 copy_file_to_user(File* f, u64 off, u64 addr, u64 n) {
    constexpr usize CHUNK = 64 * 1024;
    u8* buf = static_cast<u8*>(kmalloc(CHUNK));
    if (!buf) return -ENOMEM;
    i64 r = 0;
    while (n) {
        usize k = n < CHUNK ? (usize)n : CHUNK;
        i64 got = f->inode->read(off, UBuf::kernel(buf), k);
        if (got != (i64)k) {
            r = got < 0 ? got : -EIO;
            break;
        }
        if (!copy_to_user(reinterpret_cast<void*>(addr), buf, k)) {
            r = -EFAULT;
            break;
        }
        off += k;
        addr += k;
        n -= k;
    }
    kfree(buf);
    return r;
}

}  // namespace

i64 aout_parse(const u8* hdr, usize n, u64 file_size, AoutImage* img) {
    if (n < 32) return -ENOEXEC;
    u32 w[8];
    memcpy(w, hdr, sizeof(w));
    u32 magic = w[0] & 0xffff, machine = (w[0] >> 16) & 0xff;
    if (magic != OMAGIC && magic != NMAGIC && magic != ZMAGIC && magic != QMAGIC) return -ENOEXEC;
    if (machine != M_386 && machine != 0) return -ENOEXEC;
    u32 text = w[1], data = w[2], bss = w[3], syms = w[4], entry = w[5], trsize = w[6], drsize = w[7];
    if (trsize || drsize) return -ENOEXEC;  // relocations: an object file, not an executable
    AoutImage im;
    im.magic = magic;
    im.text = text;
    im.data = data;
    im.bss = bss;
    im.entry = entry;
    im.text_off = magic == ZMAGIC ? 1024 : magic == QMAGIC ? 0 : 32;
    if (im.text_off + (u64)text + data + syms > file_size) return -ENOEXEC;
    im.text_addr = magic == QMAGIC ? 4096 : 0;
    u64 text_end = im.text_addr + text;
    im.data_addr = magic == OMAGIC ? text_end : nstd::align_up(text_end, SEGMENT_SIZE);
    im.bss_addr = im.data_addr + data;
    im.end = im.bss_addr + bss;
    if (im.end > IMAGE_LIMIT || text == 0) return -ENOEXEC;
    if (entry < im.text_addr || entry >= text_end) return -ENOEXEC;
    *img = im;
    return 0;
}

i64 aout_load(AddressSpace* mm, File* f, const AoutImage& im) {
    u64 lo = im.text_addr & ~4095ull;
    u64 hi = nstd::align_up(im.end, 4096ull);
    constexpr u32 RWX = PROT_READ | PROT_WRITE | PROT_EXEC;
    i64 r = mm->map(lo, hi - lo, RWX, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, nullptr, 0, VmaKind::Image);
    if (r < 0) return r;
    if (im.magic == OMAGIC) {
        r = copy_file_to_user(f, im.text_off, im.text_addr, (u64)im.text + im.data);
        if (r < 0) return r;
    } else {
        r = copy_file_to_user(f, im.text_off, im.text_addr, im.text);
        if (r >= 0 && im.data) r = copy_file_to_user(f, im.text_off + im.text, im.data_addr, im.data);
        if (r < 0) return r;
        // Pure text is read-only; data and bss stay readable, writable and
        // executable like under Linux.
        u64 data_page = im.data_addr & ~4095ull;
        if (data_page > lo) mm->protect(lo, data_page - lo, PROT_READ | PROT_EXEC);
    }
    mm->brk_start = mm->brk_end = hi;
    return 0;
}

}  // namespace exec
