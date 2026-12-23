// execve(): ELF64/ELF32 loading (static and dynamic via PT_INTERP), Linux/i386
// a.out (aout.cpp), "#!" scripts and hand-off of PE executables to the Win32
// loader.
#include <kernel/cpu.h>
#include <kernel/gdt.h>
#include <kernel/interrupts.h>
#include <kernel/lifecycle.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>
#include <nstd/format.h>

#include "aout.h"

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);
extern "C" int memcmp(const void*, const void*, size_t);
extern "C" size_t strlen(const char*);
void random_fill(void* buf, usize n);

using namespace err;
using nstd::RefPtr;
using nstd::String;
using nstd::StringView;

namespace exec {

namespace {

constexpr usize MAX_ARG_STRLEN = 128 * 1024;
constexpr usize MAX_ARG_TOTAL = 2 * 1024 * 1024;
constexpr u64 ELF_ET_DYN_BASE64 = 0x555555554000ull;
constexpr u64 ELF_ET_DYN_BASE32 = 0x56555000ull;
constexpr u64 STACK_TOP64 = 0x00007ffffffff000ull;
constexpr u64 STACK_TOP32 = 0xffffe000ull;
constexpr const char* WIN32_LOADER = "/usr/lib/nordlys/winload";
constexpr const char* WIN32_LOADER32 = "/usr/lib/nordlys/winload32";

// Argument strings (each NUL-terminated) packed into one buffer.
struct ArgList {
    nstd::Vector<char> data;
    nstd::Vector<u32> offs;
    i64 add(StringView s) {
        if (data.size() + s.size() + 1 > MAX_ARG_TOTAL) return -E2BIG;
        if (!offs.push_back((u32)data.size())) return -ENOMEM;
        for (char c : s) data.push_back(c);
        data.push_back(0);
        return 0;
    }
    usize count() const { return offs.size(); }
    StringView at(usize i) const {
        const char* p = data.data() + offs[i];
        return StringView(p, strlen(p));
    }
    // Replaces element 0 by several strings (script interpreters).
    i64 replace_front(const StringView* items, usize n) {
        ArgList nl;
        for (usize i = 0; i < n; i++) {
            i64 r = nl.add(items[i]);
            if (r < 0) return r;
        }
        for (usize i = 1; i < count(); i++) {
            i64 r = nl.add(at(i));
            if (r < 0) return r;
        }
        *this = nstd::move(nl);
        return 0;
    }
    usize bytes() const { return data.size(); }
};

i64 copy_strings(ArgList& out, u64 uarr, bool compat) {
    if (!uarr) return 0;
    char* tmp = static_cast<char*>(kmalloc(MAX_ARG_STRLEN));
    if (!tmp) return -ENOMEM;
    i64 r = 0;
    for (usize i = 0;; i++) {
        u64 ptr = 0;
        if (compat) {
            u32 p32;
            if (!copy_from_user(&p32, reinterpret_cast<void*>(uarr + i * 4), 4)) {
                r = -EFAULT;
                break;
            }
            ptr = p32;
        } else if (!copy_from_user(&ptr, reinterpret_cast<void*>(uarr + i * 8), 8)) {
            r = -EFAULT;
            break;
        }
        if (!ptr) break;
        if (i > 0x7fffff) {
            r = -E2BIG;
            break;
        }
        i64 n = strncpy_from_user(tmp, reinterpret_cast<const char*>(ptr), MAX_ARG_STRLEN);
        if (n == -ENAMETOOLONG) {
            r = -E2BIG;
            break;
        }
        if (n < 0) {
            r = n;
            break;
        }
        r = out.add(StringView(tmp, (usize)n));
        if (r < 0) break;
    }
    kfree(tmp);
    return r;
}

// ---- ELF ---------------------------------------------------------------------------------
constexpr u32 PT_LOAD = 1, PT_INTERP = 3, PT_NOTE = 4, PT_PHDR = 6, PT_GNU_STACK = 0x6474e551;
constexpr u32 PF_X = 1, PF_W = 2, PF_R = 4;

struct Phdr {
    u32 type, flags;
    u64 offset, vaddr, filesz, memsz, align;
};

struct ElfImage {
    RefPtr<File> file;
    bool is64 = true;
    u16 type = 0;  // ET_EXEC 2 / ET_DYN 3
    u64 entry = 0;
    u64 phoff = 0;
    u16 phnum = 0, phentsize = 0;
    nstd::Vector<Phdr> ph;
    String interp;
    bool native_note = false;
    // Filled by load_elf():
    u64 bias = 0;
    u64 max_end = 0;
    u64 phdr_addr = 0;
};

i64 read_at(File* f, u64 off, void* buf, usize n) {
    Inode* ino = f->inode;
    i64 r = ino->read(off, UBuf::kernel(buf), n);
    if (r < 0) return r;
    return r;
}

i64 parse_elf(ElfImage& img, const u8* hdr, usize hn) {
    if (hn < 52 || memcmp(hdr, "\x7f" "ELF", 4) != 0) return -ENOEXEC;
    u8 cls = hdr[4], data = hdr[5];
    if (data != 1) return -ENOEXEC;  // little endian only
    if (cls == 2) {
        if (hn < 64) return -ENOEXEC;
        img.is64 = true;
        u16 machine;
        memcpy(&img.type, hdr + 16, 2);
        memcpy(&machine, hdr + 18, 2);
        if (machine != 62) return -ENOEXEC;  // EM_X86_64
        memcpy(&img.entry, hdr + 24, 8);
        memcpy(&img.phoff, hdr + 32, 8);
        memcpy(&img.phentsize, hdr + 54, 2);
        memcpy(&img.phnum, hdr + 56, 2);
        if (img.phentsize != 56) return -ENOEXEC;
    } else if (cls == 1) {
        img.is64 = false;
        u16 machine;
        u32 e32, ph32;
        memcpy(&img.type, hdr + 16, 2);
        memcpy(&machine, hdr + 18, 2);
        if (machine != 3) return -ENOEXEC;  // EM_386
        memcpy(&e32, hdr + 24, 4);
        memcpy(&ph32, hdr + 28, 4);
        img.entry = e32;
        img.phoff = ph32;
        memcpy(&img.phentsize, hdr + 42, 2);
        memcpy(&img.phnum, hdr + 44, 2);
        if (img.phentsize != 32) return -ENOEXEC;
    } else {
        return -ENOEXEC;
    }
    if (img.type != 2 && img.type != 3) return -ENOEXEC;
    if (img.phnum == 0 || img.phnum > 128) return -ENOEXEC;
    usize sz = (usize)img.phnum * img.phentsize;
    u8* buf = static_cast<u8*>(kmalloc(sz));
    if (!buf) return -ENOMEM;
    i64 r = read_at(img.file.get(), img.phoff, buf, sz);
    if (r != (i64)sz) {
        kfree(buf);
        return r < 0 ? r : -ENOEXEC;
    }
    for (u16 i = 0; i < img.phnum; i++) {
        const u8* e = buf + (usize)i * img.phentsize;
        Phdr p{};
        if (img.is64) {
            memcpy(&p.type, e, 4);
            memcpy(&p.flags, e + 4, 4);
            memcpy(&p.offset, e + 8, 8);
            memcpy(&p.vaddr, e + 16, 8);
            memcpy(&p.filesz, e + 32, 8);
            memcpy(&p.memsz, e + 40, 8);
            memcpy(&p.align, e + 48, 8);
        } else {
            u32 v[8];
            memcpy(v, e, 32);
            p.type = v[0];
            p.offset = v[1];
            p.vaddr = v[2];
            p.filesz = v[4];
            p.memsz = v[5];
            p.flags = v[6];
            p.align = v[7];
        }
        img.ph.push_back(p);
    }
    kfree(buf);
    // Validate loadable segments and pick up PT_INTERP / notes.
    u64 limit = img.is64 ? STACK_TOP64 : STACK_TOP32;
    bool any_load = false;
    for (const Phdr& p : img.ph) {
        if (p.type == PT_LOAD) {
            any_load = true;
            if (p.filesz > p.memsz) return -ENOEXEC;
            if ((p.vaddr & 4095) != (p.offset & 4095)) return -ENOEXEC;
            if (p.vaddr + p.memsz < p.vaddr || p.vaddr + p.memsz > limit) return -ENOEXEC;
            if (p.offset + p.filesz > img.file->inode->size) return -ENOEXEC;
        } else if (p.type == PT_INTERP) {
            if (p.filesz < 2 || p.filesz > 4096) return -ENOEXEC;
            char path[4096];
            r = read_at(img.file.get(), p.offset, path, p.filesz);
            if (r != (i64)p.filesz || path[p.filesz - 1] != 0) return -ENOEXEC;
            img.interp = String(path, p.filesz - 1);
        } else if (p.type == PT_NOTE && p.filesz >= 20 && p.filesz <= 4096) {
            u8 note[4096];
            if (read_at(img.file.get(), p.offset, note, p.filesz) == (i64)p.filesz) {
                usize off = 0;
                while (off + 12 <= p.filesz) {
                    u32 namesz, descsz, ntype;
                    memcpy(&namesz, note + off, 4);
                    memcpy(&descsz, note + off + 4, 4);
                    memcpy(&ntype, note + off + 8, 4);
                    usize name_off = off + 12;
                    if (namesz == 8 && name_off + 8 <= p.filesz && memcmp(note + name_off, "Nordlys", 8) == 0)
                        img.native_note = true;
                    off = name_off + ((namesz + 3) & ~3u) + ((descsz + 3) & ~3u);
                }
            }
        }
    }
    if (!any_load) return -ENOEXEC;
    return 0;
}

u32 prot_of(u32 pflags) {
    u32 prot = 0;
    if (pflags & PF_R) prot |= PROT_READ;
    if (pflags & PF_W) prot |= PROT_WRITE;
    if (pflags & PF_X) prot |= PROT_EXEC;
    return prot;
}

// Maps the image into the (active) address space `mm`.
i64 load_elf(AddressSpace* mm, ElfImage& img, bool is_interp) {
    u64 lo = ~0ull, hi = 0;
    for (const Phdr& p : img.ph) {
        if (p.type != PT_LOAD) continue;
        lo = nstd::min(lo, p.vaddr & ~4095ull);
        hi = nstd::max(hi, p.vaddr + p.memsz);
    }
    u64 span = nstd::align_up(hi, 4096ull) - lo;
    u64 bias = 0;
    if (img.type == 3) {
        if (!is_interp) {
            bias = (img.is64 ? ELF_ET_DYN_BASE64 : ELF_ET_DYN_BASE32) - lo;
        } else {
            u64 limit = img.is64 ? mm->mmap_top : 0xf7ff0000ull;
            u64 at = mm->find_free(span, 0, true, limit);
            if (!at) return -ENOMEM;
            bias = at - lo;
        }
    }
    img.bias = bias;
    // Like Linux, ELF segments may not cover the low pages that the
    // MMAP_MIN_ADDR rule keeps unmapped (only a.out images are let in there).
    if (lo + bias < MMAP_MIN_ADDR) return -EPERM;
    for (const Phdr& p : img.ph) {
        if (p.type != PT_LOAD || p.memsz == 0) continue;
        u64 start = bias + p.vaddr;
        u64 page_start = start & ~4095ull;
        u64 page_off = start - page_start;
        u32 prot = prot_of(p.flags);
        u64 file_end = start + p.filesz;
        u64 mapped_end = page_start;
        if (p.filesz) {
            mapped_end = nstd::align_up(file_end, 4096ull);
            i64 r = mm->map(page_start, mapped_end - page_start, prot | (p.memsz > p.filesz ? PROT_WRITE : 0),
                            MAP_PRIVATE | MAP_FIXED, img.file.get(), p.offset - page_off, VmaKind::Image);
            if (r < 0) return r;
            if (p.memsz > p.filesz && (file_end & 4095)) {
                // Zero the tail of the last file page (start of .bss).
                if (!clear_user(reinterpret_cast<void*>(file_end), 4096 - (file_end & 4095))) return -EFAULT;
            }
            if (p.memsz > p.filesz && !(prot & PROT_WRITE)) mm->protect(page_start, mapped_end - page_start, prot);
        }
        u64 mem_end = nstd::align_up(start + p.memsz, 4096ull);
        if (mem_end > mapped_end) {
            i64 r = mm->map(mapped_end, mem_end - mapped_end, prot, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, nullptr,
                            0, VmaKind::Image);
            if (r < 0) return r;
        }
        img.max_end = nstd::max(img.max_end, start + p.memsz);
        if (p.offset == 0 && img.phdr_addr == 0) img.phdr_addr = start - page_off + img.phoff;
    }
    for (const Phdr& p : img.ph)
        if (p.type == PT_PHDR) img.phdr_addr = bias + p.vaddr;
    return 0;
}

// ---- stack ---------------------------------------------------------------------------------
enum : u64 {
    AT_NULL = 0, AT_PHDR = 3, AT_PHENT = 4, AT_PHNUM = 5, AT_PAGESZ = 6, AT_BASE = 7, AT_FLAGS = 8, AT_ENTRY = 9,
    AT_UID = 11, AT_EUID = 12, AT_GID = 13, AT_EGID = 14, AT_PLATFORM = 15, AT_HWCAP = 16, AT_CLKTCK = 17,
    AT_SECURE = 23, AT_RANDOM = 25, AT_HWCAP2 = 26, AT_EXECFN = 31, AT_MINSIGSTKSZ = 51
};

struct StackResult {
    u64 sp;
    u64 arg_start, arg_end, env_start, env_end;
};

i64 setup_stack(AddressSpace* mm, bool is64, const ArgList& argv, const ArgList& envp, StringView execfn,
                const nstd::Vector<u64>& auxv_in, nstd::Vector<u64>* auxv_out, StackResult* res) {
    u64 top = is64 ? STACK_TOP64 : STACK_TOP32;
    usize psz = is64 ? 8 : 4;
    const char* platform = is64 ? "x86_64" : "i686";
    usize plen = strlen(platform) + 1;
    usize strings = argv.bytes() + envp.bytes() + execfn.size() + 1 + plen + 16;
    usize nwords = 1 + (argv.count() + 1) + (envp.count() + 1) + auxv_in.size() + 2 * 3 /*RANDOM, EXECFN, PLATFORM*/ + 2;
    usize total = nstd::align_up(strings + 8 + 32, (usize)16) + nwords * psz + 32;
    if (total > MAX_ARG_TOTAL + 65536) return -E2BIG;
    usize stack_size = nstd::align_up(total + 128 * 1024, (usize)4096);
    i64 r = mm->map(top - stack_size, stack_size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_GROWSDOWN, nullptr, 0, VmaKind::Stack);
    if (r < 0) return r;
    mm->stack_top = top;

    // Build the block [sp, top) in kernel memory, then copy it out.
    u64 p = top - 8;  // 8 zero bytes at the very top
    p -= execfn.size() + 1;
    u64 execfn_addr = p;
    p -= envp.bytes();
    u64 env_strings = p;
    p -= argv.bytes();
    u64 arg_strings = p;
    p -= plen;
    u64 platform_addr = p;
    p &= ~15ull;
    p -= 16;
    u64 random_addr = p;
    u64 strings_low = p;

    nstd::Vector<u64> aux = auxv_in;
    aux.push_back(AT_RANDOM);
    aux.push_back(random_addr);
    aux.push_back(AT_EXECFN);
    aux.push_back(execfn_addr);
    aux.push_back(AT_PLATFORM);
    aux.push_back(platform_addr);
    aux.push_back(AT_NULL);
    aux.push_back(0);
    usize words = 1 + argv.count() + 1 + envp.count() + 1 + aux.size();
    u64 sp = (strings_low - words * psz) & ~15ull;
    usize block = top - sp;
    u8* buf = static_cast<u8*>(kzalloc(block));
    if (!buf) return -ENOMEM;
    auto at = [&](u64 addr) { return buf + (addr - sp); };
    memcpy(at(execfn_addr), execfn.data(), execfn.size());
    if (envp.bytes()) memcpy(at(env_strings), envp.data.data(), envp.bytes());
    if (argv.bytes()) memcpy(at(arg_strings), argv.data.data(), argv.bytes());
    memcpy(at(platform_addr), platform, plen);
    random_fill(at(random_addr), 16);
    u64 w = sp;
    auto put = [&](u64 v) {
        if (psz == 8) memcpy(at(w), &v, 8);
        else {
            u32 v32 = (u32)v;
            memcpy(at(w), &v32, 4);
        }
        w += psz;
    };
    put(argv.count());
    for (usize i = 0; i < argv.count(); i++) put(arg_strings + argv.offs[i]);
    put(0);
    for (usize i = 0; i < envp.count(); i++) put(env_strings + envp.offs[i]);
    put(0);
    for (u64 v : aux) put(v);
    bool ok = copy_to_user(reinterpret_cast<void*>(sp), buf, block);
    kfree(buf);
    if (!ok) return -EFAULT;
    *auxv_out = nstd::move(aux);
    res->sp = sp;
    res->arg_start = arg_strings;
    res->arg_end = arg_strings + argv.bytes();
    res->env_start = env_strings;
    res->env_end = env_strings + envp.bytes();
    return 0;
}

// Initial stack of an a.out program (Linux create_aout_tables(), i386):
// argc, argv, envp, argv[0..argc], NULL, envp[0..envc], NULL, strings. There
// is no auxiliary vector.
i64 setup_stack_aout(AddressSpace* mm, const ArgList& argv, const ArgList& envp, StackResult* res) {
    u64 top = STACK_TOP32;
    usize strings = argv.bytes() + envp.bytes();
    usize words = 3 + argv.count() + 1 + envp.count() + 1;
    usize total = nstd::align_up(strings + 8, (usize)16) + words * 4 + 16;
    if (total > MAX_ARG_TOTAL + 65536) return -E2BIG;
    usize stack_size = nstd::align_up(total + 128 * 1024, (usize)4096);
    i64 r = mm->map(top - stack_size, stack_size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_GROWSDOWN, nullptr, 0, VmaKind::Stack);
    if (r < 0) return r;
    mm->stack_top = top;
    u64 p = top - 8;
    p -= envp.bytes();
    u64 env_strings = p;
    p -= argv.bytes();
    u64 arg_strings = p;
    u64 sp = ((p & ~3ull) - words * 4) & ~15ull;
    usize block = top - sp;
    u8* buf = static_cast<u8*>(kzalloc(block));
    if (!buf) return -ENOMEM;
    auto at = [&](u64 addr) { return buf + (addr - sp); };
    if (envp.bytes()) memcpy(at(env_strings), envp.data.data(), envp.bytes());
    if (argv.bytes()) memcpy(at(arg_strings), argv.data.data(), argv.bytes());
    u64 w = sp;
    auto put = [&](u64 v) {
        u32 v32 = (u32)v;
        memcpy(at(w), &v32, 4);
        w += 4;
    };
    u64 argv_arr = sp + 12, envp_arr = argv_arr + (argv.count() + 1) * 4;
    put(argv.count());
    put(argv_arr);
    put(envp_arr);
    for (usize i = 0; i < argv.count(); i++) put(arg_strings + argv.offs[i]);
    put(0);
    for (usize i = 0; i < envp.count(); i++) put(env_strings + envp.offs[i]);
    put(0);
    bool ok = copy_to_user(reinterpret_cast<void*>(sp), buf, block);
    kfree(buf);
    if (!ok) return -EFAULT;
    res->sp = sp;
    res->arg_start = arg_strings;
    res->arg_end = arg_strings + argv.bytes();
    res->env_start = env_strings;
    res->env_end = env_strings + envp.bytes();
    return 0;
}

// ---- helpers -----------------------------------------------------------------------------------
i64 open_exec(StringView path, RefPtr<File>* out) {
    Path none;
    i64 r = vfs::open(none, path, O_RDONLY, 0, out);
    if (r < 0) return r;
    Inode* ino = (*out)->inode;
    if (!S_ISREG(ino->mode)) return -EACCES;
    r = vfs::check_access(ino, 1);
    if (r < 0) return r;
    return 0;
}

// Waits until the current thread is the only one left in its process.
i64 de_thread(Thread* t, Process* p) {
    {
        bool irq = p->lock.lock();
        if (p->thread_count <= 1) {
            p->lock.unlock(irq);
            goto leader;
        }
        if (p->exiting || p->de_thread) {
            p->lock.unlock(irq);
            return -EAGAIN;
        }
        p->de_thread = t;
        for (Thread* o : p->threads)
            if (o != t) o->sigpending |= sig::bit(sig::SIGKILL);
        p->lock.unlock(irq);
    }
    {
        nstd::Vector<Thread*> others;
        bool irq = p->lock.lock();
        for (Thread* o : p->threads)
            if (o != t) others.push_back(o);
        p->lock.unlock(irq);
        for (Thread* o : others) sched::wake_interruptible(o);
    }
    wait_event(p->stop_wq, [&] { return __atomic_load_n(&p->thread_count, __ATOMIC_ACQUIRE) == 1; }, false);
    {
        bool irq = p->lock.lock();
        p->de_thread = nullptr;
        p->lock.unlock(irq);
    }
leader:
    if ((i32)t->tid != p->pid) {
        proc::release_pid((i32)t->tid);
        t->tid = (u32)p->pid;
    }
    return 0;
}

StringView basename(StringView path) {
    isize slash = path.rfind('/');
    return slash >= 0 ? path.substr((usize)slash + 1) : path;
}

i64 do_execve(TrapFrame* f, String path, ArgList& argv, ArgList& envp) {
    Thread* t = current_thread();
    Process* p = t->process;
    String orig_path = path;
    RefPtr<File> file;
    u8 hdr[256];
    i64 hn = 0;
    // Resolve interpreters ("#!", PE loader) up to a small depth.
    for (int depth = 0;; depth++) {
        if (depth > 4) return -ELOOP;
        i64 r = open_exec(path.view(), &file);
        if (r < 0) return r;
        memset(hdr, 0, sizeof(hdr));
        hn = read_at(file.get(), 0, hdr, sizeof(hdr));
        if (hn < 0) return hn;
        if (hn >= 2 && hdr[0] == '#' && hdr[1] == '!') {
            usize i = 2, n = (usize)hn;
            while (i < n && (hdr[i] == ' ' || hdr[i] == '\t')) i++;
            usize s = i;
            while (i < n && hdr[i] != ' ' && hdr[i] != '\t' && hdr[i] != '\n') i++;
            if (i == s) return -ENOEXEC;
            String interp(reinterpret_cast<char*>(hdr + s), i - s);
            while (i < n && (hdr[i] == ' ' || hdr[i] == '\t')) i++;
            usize as = i;
            while (i < n && hdr[i] != '\n') i++;
            if (i >= n && n == sizeof(hdr)) return -ENOEXEC;  // line too long
            usize ae = i;
            while (ae > as && (hdr[ae - 1] == ' ' || hdr[ae - 1] == '\t' || hdr[ae - 1] == '\r')) ae--;
            StringView items[3];
            usize k = 0;
            items[k++] = interp.view();
            if (ae > as) items[k++] = StringView(reinterpret_cast<char*>(hdr + as), ae - as);
            items[k++] = path.view();
            String keep_path = path;  // items[] views must stay valid
            items[k - 1] = keep_path.view();
            r = argv.replace_front(items, k);
            if (r < 0) return r;
            path = interp;
            continue;
        }
        if (hn >= 64 && hdr[0] == 'M' && hdr[1] == 'Z') {
            // PE image: run it through the Win32 loader (Win64 or Win32).
            u32 lfanew;
            memcpy(&lfanew, hdr + 60, 4);
            u8 pe[26];
            if (lfanew > (1u << 20) || read_at(file.get(), lfanew, pe, sizeof(pe)) != (i64)sizeof(pe) ||
                memcmp(pe, "PE\0\0", 4) != 0)
                return -ENOEXEC;
            u16 magic;
            memcpy(&magic, pe + 24, 2);
            const char* loader = magic == 0x20b ? WIN32_LOADER : WIN32_LOADER32;
            String keep_path = path;
            StringView items[2] = {StringView(loader), keep_path.view()};
            r = argv.replace_front(items, 2);
            if (r < 0) return r;
            path = String(loader);
            continue;
        }
        break;
    }
    ElfImage img;
    img.file = file;
    AoutImage aimg;
    bool aout = false;
    i64 r = parse_elf(img, hdr, (usize)hn);
    if (r == -ENOEXEC && aout_parse(hdr, (usize)hn, file->inode->size, &aimg) == 0) {
        aout = true;
        img.is64 = false;
        r = 0;
    }
    if (r < 0) return r;
    ElfImage interp;
    if (!aout && !img.interp.empty()) {
        RefPtr<File> ifile;
        r = open_exec(img.interp.view(), &ifile);
        if (r < 0) return r == -EACCES ? -EACCES : -ENOENT;
        u8 ihdr[256];
        i64 ihn = read_at(ifile.get(), 0, ihdr, sizeof(ihdr));
        if (ihn < 0) return ihn;
        interp.file = ifile;
        r = parse_elf(interp, ihdr, (usize)ihn);
        if (r < 0) return -ELIBBAD;
        if (interp.is64 != img.is64 || !interp.interp.empty()) return -ELIBBAD;
    }

    // ---- point of no return ----
    r = de_thread(t, p);
    if (r < 0) return r;
    RefPtr<AddressSpace> mm = AddressSpace::create();
    if (!mm) return -ENOMEM;
    if (!img.is64) {
        mm->user_limit = STACK_TOP32;
        mm->mmap_top = 0xf7ff0000ull;
    }
    {
        RefPtr<AddressSpace> old = p->mm;
        p->mm = mm;
        mm->activate();
        old = nullptr;
    }
    nstd::Vector<u64> auxv;
    StackResult sr{};
    if (aout) {
        r = aout_load(mm.get(), file.get(), aimg);
        if (r >= 0) r = setup_stack_aout(mm.get(), argv, envp, &sr);
    } else {
        r = load_elf(mm.get(), img, false);
        if (r >= 0 && !img.interp.empty()) r = load_elf(mm.get(), interp, true);
    }
    if (r >= 0 && !aout) {
        mm->brk_start = mm->brk_end = nstd::align_up(img.max_end, 4096ull);
        const Credentials& c = p->cred;
        Credentials nc = c;
        bool secure = false;
        Inode* ino = file->inode;
        if (ino->mode & S_ISUID) {
            nc.euid = nc.suid = nc.fsuid = ino->uid;
            secure = nc.euid != c.uid;
        }
        if ((ino->mode & S_ISGID) && (ino->mode & 0010)) {
            nc.egid = nc.sgid = nc.fsgid = ino->gid;
            secure = secure || nc.egid != c.gid;
        }
        p->cred = nc;
        u32 eax, ebx, ecx, edx;
        asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
        u64 aux[] = {AT_HWCAP,  edx,
                     AT_PAGESZ, 4096,
                     AT_CLKTCK, 100,
                     AT_PHDR,   img.phdr_addr,
                     AT_PHENT,  img.is64 ? 56u : 32u,
                     AT_PHNUM,  img.phnum,
                     AT_BASE,   img.interp.empty() ? 0 : interp.bias,
                     AT_FLAGS,  0,
                     AT_ENTRY,  img.bias + img.entry,
                     AT_UID,    c.uid,
                     AT_EUID,   nc.euid,
                     AT_GID,    c.gid,
                     AT_EGID,   nc.egid,
                     AT_SECURE, secure ? 1u : 0u,
                     AT_HWCAP2, 0,
                     AT_MINSIGSTKSZ, 440 + (u64)g_cpu_features.xsave_size + 64};
        nstd::Vector<u64> base;
        for (u64 v : aux) base.push_back(v);
        r = setup_stack(mm.get(), img.is64, argv, envp, orig_path.view(), base, &auxv, &sr);
    }
    if (r < 0) {
        LOGW("exec", "pid %d: loading %s failed after commit (error %lld)", p->pid, path.c_str(), (long long)-r);
        proc::exit_group(sig::SIGSEGV);
    }
    mm->arg_start = sr.arg_start;
    mm->arg_end = sr.arg_end;
    mm->env_start = sr.env_start;
    mm->env_end = sr.env_end;

    // ---- process state ----
    {
        StringView bn = basename(orig_path.view());
        usize n = bn.size() < 15 ? bn.size() : 15;
        memcpy(p->comm, bn.data(), n);
        p->comm[n] = 0;
        memcpy(t->name, p->comm, 16);
    }
    {
        Path root = p->fs ? p->fs->root : vfs::root_path();
        String exe;
        if (vfs::path_of(file->path, root, &exe) >= 0) p->exe_path = exe;
        else p->exe_path = path;
    }
    p->cmdline = String(argv.data.data(), argv.bytes());
    p->environ = String(envp.data.data(), envp.bytes());
    p->auxv = nstd::move(auxv);
    p->did_exec = true;
    if (img.is64) p->personality = img.native_note ? Personality::Native : Personality::Linux64;
    else p->personality = Personality::Linux32;
    t->personality = p->personality;
    if (p->files && p->files->refs > 1) {
        FdTable* nf = p->files->clone();
        if (nf) {
            FdTable* old = p->files;
            p->files = nf;
            if (__atomic_sub_fetch(&old->refs, 1, __ATOMIC_ACQ_REL) == 0) {
                old->close_all();
                delete old;
            }
        }
    }
    if (p->files) p->files->close_on_exec();
    if (p->sighand && p->sighand->refs > 1) {
        sig::SignalHandlers* nh = sig::handlers_clone(p->sighand);
        sig::handlers_put(p->sighand);
        p->sighand = nh;
    }
    if (p->sighand) sig::handlers_reset_on_exec(p->sighand);
    t->altstack_sp = t->altstack_size = 0;
    t->altstack_flags = sig::SS_DISABLE;
    t->clear_child_tid = t->set_child_tid = 0;
    t->robust_list = t->robust_len = 0;
    if (!p->vfork_done) {
        p->vfork_done = true;
        p->vfork_wait.wake_all();
    }

    // ---- registers ----
    t->fs_base = t->gs_base = 0;
    t->fsindex = t->gsindex = 0;
    memset(t->tls_desc, 0, sizeof(t->tls_desc));
    {
        u16 zero = 0;
        asm volatile("mov %0, %%fs" : : "r"(zero));
        arch::wrmsr(arch::MSR_FS_BASE, 0);
        bool irq = arch::irq_save();  // no interrupt between the SWAPGS pair
        asm volatile("swapgs; mov %0, %%gs; swapgs" : : "r"(zero) : "memory");
        arch::wrmsr(arch::MSR_KERNEL_GS_BASE, 0);
        arch::irq_restore(irq);
        gdt::load_tls_descriptors(t->tls_desc);
    }
    sched::prepare_thread_fpu(t);
    sig::fpu_reset_current();
    memset(f, 0, sizeof(*f));
    if (aout) f->rip = aimg.entry;
    else f->rip = img.interp.empty() ? img.bias + img.entry : interp.bias + interp.entry;
    f->rsp = sr.sp;
    f->cs = img.is64 ? arch::USER_CS64 : arch::USER_CS32;
    f->ss = arch::USER_DS;
    f->rflags = 0x202;
    f->vector = 0x200;
    return 0;
}

}  // namespace

i64 execve_path(TrapFrame* f, String path, u64 uargv, u64 uenvp, bool compat_ptrs) {
    if (path.empty()) return -ENOENT;
    ArgList argv, envp;
    i64 r = copy_strings(argv, uargv, compat_ptrs);
    if (r < 0) return r;
    r = copy_strings(envp, uenvp, compat_ptrs);
    if (r < 0) return r;
    if (argv.count() == 0) {
        // Linux adds an empty argv[0] for robustness.
        r = argv.add("");
        if (r < 0) return r;
    }
    return do_execve(f, nstd::move(path), argv, envp);
}

i64 execve(TrapFrame* f, const char* upath, u64 uargv, u64 uenvp, bool compat_ptrs) {
    char* path = static_cast<char*>(kmalloc(4096));
    if (!path) return -ENOMEM;
    i64 n = strncpy_from_user(path, upath, 4096);
    if (n < 0) {
        kfree(path);
        return n;
    }
    String spath(path, (usize)n);
    kfree(path);
    return execve_path(f, nstd::move(spath), uargv, uenvp, compat_ptrs);
}

i64 execve_kernel(TrapFrame* f, const char* path, const char* const* argv, const char* const* envp) {
    ArgList a, e;
    for (usize i = 0; argv && argv[i]; i++) a.add(argv[i]);
    for (usize i = 0; envp && envp[i]; i++) e.add(envp[i]);
    return do_execve(f, String(path), a, e);
}

}  // namespace exec
