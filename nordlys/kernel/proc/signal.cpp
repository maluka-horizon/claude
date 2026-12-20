// Signal generation, delivery (x86-64 Linux rt_sigframe layout) and
// rt_sigreturn. 32-bit frames live in compat32.cpp.
#include <kernel/apic.h>
#include <kernel/arch.h>
#include <kernel/cpu.h>
#include <kernel/interrupts.h>
#include <kernel/lifecycle.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);

namespace sig {

namespace {

constexpr u64 UC_FP_XSTATE = 1, UC_SIGCONTEXT_SS = 2, UC_STRICT_RESTORE_SS = 4;
constexpr u32 FP_XSTATE_MAGIC1 = 0x46505853, FP_XSTATE_MAGIC2 = 0x46505845;
constexpr u64 FIX_EFLAGS = 0x40DD5 | 0x100 | 0x10000;  // AC OF DF TF SF ZF AF PF CF, RF
constexpr u64 SYNC_SIGNALS = (1ull << (SIGSEGV - 1)) | (1ull << (SIGBUS - 1)) | (1ull << (SIGILL - 1)) |
                             (1ull << (SIGTRAP - 1)) | (1ull << (SIGFPE - 1)) | (1ull << (SIGSYS - 1));

struct LinuxSigcontext64 {
    u64 r8, r9, r10, r11, r12, r13, r14, r15, rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    u16 cs, gs, fs, ss;
    u64 err, trapno, oldmask, cr2;
    u64 fpstate;
    u64 reserved1[8];
};
static_assert(sizeof(LinuxSigcontext64) == 256);

struct LinuxStack64 {
    u64 ss_sp;
    i32 ss_flags;
    i32 pad;
    u64 ss_size;
};

struct LinuxUcontext64 {
    u64 uc_flags;
    u64 uc_link;
    LinuxStack64 uc_stack;
    LinuxSigcontext64 mc;
    u64 sigmask;
};
static_assert(sizeof(LinuxUcontext64) == 304);

struct RtSigframe64 {
    u64 pretcode;
    LinuxUcontext64 uc;
    u8 info[128];
};
static_assert(sizeof(RtSigframe64) == 440);

bool is_syscall_frame(const TrapFrame* f) { return f->vector == VEC_SYSCALL_MARK || f->vector == VEC_INT80; }

u8 g_fpu_init_area[4096] NSTD_ALIGNED(64);
bool g_fpu_init_ready = false;

void fpu_init_area() {
    if (g_fpu_init_ready) return;
    memset(g_fpu_init_area, 0, sizeof(g_fpu_init_area));
    *reinterpret_cast<u16*>(g_fpu_init_area) = 0x37F;
    *reinterpret_cast<u32*>(g_fpu_init_area + 24) = 0x1F80;
    g_fpu_init_ready = true;
}

void fpu_save_live(u8* area) {
    if (g_cpu_features.osxsave)
        asm volatile("xsave64 (%0)" : : "r"(area), "a"(0xFFFFFFFFu), "d"(0xFFFFFFFFu) : "memory");
    else
        asm volatile("fxsave64 (%0)" : : "r"(area) : "memory");
}

void fpu_restore_live(const u8* area, u64 mask) {
    if (g_cpu_features.osxsave)
        asm volatile("xrstor64 (%0)" : : "r"(area), "a"((u32)mask), "d"((u32)(mask >> 32)) : "memory");
    else
        asm volatile("fxrstor64 (%0)" : : "r"(area) : "memory");
}

void fpu_reset_live() {
    fpu_init_area();
    fpu_restore_live(g_fpu_init_area, ~0ull);
}

int pick_signal(u64 set) {
    if (!set) return 0;
    if (set & bit(SIGKILL)) return SIGKILL;
    if (set & bit(SIGSTOP)) return SIGSTOP;
    if (set & SYNC_SIGNALS) return __builtin_ctzll(set & SYNC_SIGNALS) + 1;
    return __builtin_ctzll(set) + 1;
}

// Caller holds p->lock.
void queue_info(void** slot, u64* pending, int s, const SigInfo* info) {
    if (*pending & bit(s)) return;  // standard semantics: coalesce
    *pending |= bit(s);
    auto* si = static_cast<SigInfo*>(kmalloc(sizeof(SigInfo)));
    if (si) {
        if (info) *si = *info;
        else {
            *si = SigInfo{};
            si->signo = s;
            si->code = SI_KERNEL;
        }
        si->signo = s;
    }
    *slot = si;
}

// Caller holds p->lock. Generation side effects of stop/continue signals.
void prepare_signal(Process* p, int s) {
    if (s == SIGCONT) {
        u64 stops = bit(SIGSTOP) | bit(SIGTSTP) | bit(SIGTTIN) | bit(SIGTTOU);
        p->shared_sigpending &= ~stops;
        for (Thread* t : p->threads) t->sigpending &= ~stops;
        if (p->stopped) {
            p->stopped = false;
            p->continued_report = true;
            p->stop_wq.wake_all();
            // The parent's wait4 sleeps until child_events changes (it is
            // normally bumped under g_tree_lock, which cannot be taken here).
            if (Process* parent = __atomic_load_n(&p->parent, __ATOMIC_ACQUIRE)) {
                __atomic_add_fetch(&parent->child_events, 1, __ATOMIC_RELEASE);
                parent->child_wait.wake_all();
            }
        }
    } else if (is_stop_signal(s)) {
        p->shared_sigpending &= ~bit(SIGCONT);
        for (Thread* t : p->threads) t->sigpending &= ~bit(SIGCONT);
    }
}

bool ignored(Process* p, int s) {
    const KSigAction& a = p->sighand->action[s - 1];
    if (s == SIGKILL || s == SIGSTOP) return false;
    if (a.handler == SIG_IGN) return true;
    return a.handler == SIG_DFL && default_ignored(s);
}

void kick(Thread* t) {
    signal_wake(t);
    if (t->on_cpu && t->cpu >= 0 && (u32)t->cpu != this_cpu()->id)
        apic::send_ipi(g_cpus[t->cpu].lapic_id, VEC_RESCHED);
}

void to_linux_siginfo(const SigInfo& si, u8* out) {
    memset(out, 0, 128);
    auto w32 = [&](int off, i32 v) { memcpy(out + off, &v, 4); };
    auto w64 = [&](int off, u64 v) { memcpy(out + off, &v, 8); };
    w32(0, si.signo);
    w32(4, si.errno_);
    w32(8, si.code);
    switch (si.signo) {
        case SIGSEGV:
        case SIGBUS:
        case SIGILL:
        case SIGFPE:
        case SIGTRAP:
            if (si.code > 0) {
                w64(16, si.addr);
                break;
            }
            [[fallthrough]];
        default:
            if (si.signo == SIGCHLD && si.code > 0) {
                w32(16, si.pid);
                w32(20, (i32)si.uid);
                w32(24, si.status);
                w64(32, (u64)si.utime);
                w64(40, (u64)si.stime);
            } else if (si.code == SI_TIMER) {
                w32(16, si.timerid);
                w32(20, si.overrun);
                w64(24, si.value);
            } else if (si.signo == SIGIO && si.code > 0) {
                w64(16, (u64)si.band);
                w32(24, si.fd);
            } else {
                w32(16, si.pid);
                w32(20, (i32)si.uid);
                w64(24, si.value);
            }
    }
}

bool on_altstack(Thread* t, u64 sp) {
    return t->altstack_size && sp > t->altstack_sp && sp - t->altstack_sp <= t->altstack_size;
}

bool setup_rt_frame64(TrapFrame* f, int signo, const SigInfo* info, const KSigAction* ka, u64 oldmask) {
    Thread* t = current_thread();
    if (!(ka->flags & SA_RESTORER) || !ka->restorer) return false;
    u64 sp = f->rsp;
    bool was_on_alt = on_altstack(t, sp);
    if ((ka->flags & SA_ONSTACK) && t->altstack_size && !(t->altstack_flags & SS_DISABLE) && !was_on_alt)
        sp = t->altstack_sp + t->altstack_size;
    else
        sp -= 128;  // red zone
    u32 xs = g_cpu_features.xsave_size;
    sp -= xs + 4;
    sp &= ~63ull;
    u64 fp = sp;
    sp -= sizeof(RtSigframe64);
    sp = ((sp + 8) & ~15ull) - 8;
    u64 frame = sp;

    sched::prepare_thread_fpu(t);
    fpu_save_live(t->fpu);
    if (g_cpu_features.osxsave) {
        u32* sw = reinterpret_cast<u32*>(t->fpu + 464);
        sw[0] = FP_XSTATE_MAGIC1;
        sw[1] = xs + 4;
        memcpy(&sw[2], &g_cpu_features.xcr0, 8);
        sw[4] = xs;
        for (int i = 5; i < 12; i++) sw[i] = 0;
    }
    if (!copy_to_user(reinterpret_cast<void*>(fp), t->fpu, xs)) return false;
    u32 magic2 = FP_XSTATE_MAGIC2;
    if (g_cpu_features.osxsave && !copy_to_user(reinterpret_cast<void*>(fp + xs), &magic2, 4)) return false;

    RtSigframe64 fr;
    memset(&fr, 0, sizeof(fr));
    fr.pretcode = ka->restorer;
    fr.uc.uc_flags = (g_cpu_features.osxsave ? UC_FP_XSTATE : 0) | UC_SIGCONTEXT_SS | UC_STRICT_RESTORE_SS;
    fr.uc.uc_stack.ss_sp = t->altstack_sp;
    fr.uc.uc_stack.ss_size = t->altstack_size;
    fr.uc.uc_stack.ss_flags = (i32)(t->altstack_size ? (was_on_alt ? SS_ONSTACK : 0) : SS_DISABLE);
    auto& mc = fr.uc.mc;
    mc.r8 = f->r8;
    mc.r9 = f->r9;
    mc.r10 = f->r10;
    mc.r11 = f->r11;
    mc.r12 = f->r12;
    mc.r13 = f->r13;
    mc.r14 = f->r14;
    mc.r15 = f->r15;
    mc.rdi = f->rdi;
    mc.rsi = f->rsi;
    mc.rbp = f->rbp;
    mc.rbx = f->rbx;
    mc.rdx = f->rdx;
    mc.rax = f->rax;
    mc.rcx = f->rcx;
    mc.rsp = f->rsp;
    mc.rip = f->rip;
    mc.eflags = f->rflags;
    mc.cs = (u16)f->cs;
    mc.ss = (u16)f->ss;
    mc.err = f->vector < 32 ? f->error : 0;
    mc.trapno = f->vector < 32 ? f->vector : 0;
    mc.oldmask = oldmask;
    mc.cr2 = info ? info->addr : 0;
    mc.fpstate = fp;
    fr.uc.sigmask = oldmask;
    SigInfo dflt;
    dflt.signo = signo;
    dflt.code = SI_KERNEL;
    to_linux_siginfo(info ? *info : dflt, fr.info);
    if (!copy_to_user(reinterpret_cast<void*>(frame), &fr, sizeof(fr))) return false;

    f->rdi = (u64)signo;
    f->rsi = frame + __builtin_offsetof(RtSigframe64, info);
    f->rdx = frame + __builtin_offsetof(RtSigframe64, uc);
    f->rax = 0;
    f->rip = ka->handler;
    f->rsp = frame;
    f->rflags &= ~(0x400ull | 0x100ull | 0x10000ull);  // DF, TF, RF
    f->cs = arch::USER_CS64;
    f->ss = arch::USER_DS;
    f->vector = 0x200;  // return with IRET
    fpu_reset_live();
    return true;
}

// Applies the system call restart rules once per system call.
void handle_restart(TrapFrame* f, const KSigAction* ka) {
    if (!is_syscall_frame(f)) return;
    bool compat = f->vector == VEC_INT80;
    i64 r = compat ? (i64)(i32)(u32)f->rax : (i64)f->rax;
    bool restart;
    switch (-r) {
        case err::ERESTARTNOHAND:
        case err::ERESTART_RESTARTBLOCK: restart = !ka; break;
        case err::ERESTARTSYS: restart = !ka || (ka->flags & SA_RESTART); break;
        case err::ERESTARTNOINTR: restart = true; break;
        default: return;
    }
    if (restart) {
        // RESTARTBLOCK continues through restart_syscall (x86-64: 219, i386: 0).
        if (-r == err::ERESTART_RESTARTBLOCK) f->rax = compat ? 0 : 219;
        else f->rax = f->error;  // original syscall number
        f->rip -= 2;
    } else {
        f->rax = compat ? (u64)(u32)-err::EINTR : (u64)-err::EINTR;
    }
    f->vector = 0x200;
}

// ---- i386 signal frames (Linux ia32 layout) ----------------------------------------------
struct Sigcontext32 {
    u16 gs, gsh, fs, fsh, es, esh, ds, dsh;
    u32 di, si, bp, sp, bx, dx, cx, ax, trapno, err, ip;
    u16 cs, csh;
    u32 flags, sp_at_signal;
    u16 ss, ssh;
    u32 fpstate, oldmask, cr2;
};
static_assert(sizeof(Sigcontext32) == 88);

struct Ucontext32 {
    u32 uc_flags, uc_link;
    u32 ss_sp;
    i32 ss_flags;
    u32 ss_size;
    Sigcontext32 mc;
    u32 sigmask[2];
};
static_assert(sizeof(Ucontext32) == 116);

struct RtSigframe32 {
    u32 pretcode;
    i32 sig;
    u32 pinfo, puc;
    u8 info[128];
    Ucontext32 uc;
    u8 retcode[8];
};
static_assert(sizeof(RtSigframe32) == 268);

struct Sigframe32 {
    u32 pretcode;
    i32 sig;
    Sigcontext32 sc;
    u8 fpstate_unused[624];
    u32 extramask;
    u8 retcode[8];
};
static_assert(sizeof(Sigframe32) == 732);

constexpr u32 FSAVE_HDR = 112;  // struct fregs_state preceding the FXSAVE image
constexpr u32 NR32_SIGRETURN = 119, NR32_RT_SIGRETURN = 173;

void to_compat_siginfo(const SigInfo& si, u8* out) {
    memset(out, 0, 128);
    auto w32 = [&](int off, i32 v) { memcpy(out + off, &v, 4); };
    w32(0, si.signo);
    w32(4, si.errno_);
    w32(8, si.code);
    switch (si.signo) {
        case SIGSEGV:
        case SIGBUS:
        case SIGILL:
        case SIGFPE:
        case SIGTRAP:
            if (si.code > 0) {
                w32(12, (i32)(u32)si.addr);
                break;
            }
            [[fallthrough]];
        default:
            if (si.signo == SIGCHLD && si.code > 0) {
                w32(12, si.pid);
                w32(16, (i32)si.uid);
                w32(20, si.status);
                w32(24, (i32)si.utime);
                w32(28, (i32)si.stime);
            } else if (si.code == SI_TIMER) {
                w32(12, si.timerid);
                w32(16, si.overrun);
                w32(20, (i32)si.value);
            } else if (si.signo == SIGIO && si.code > 0) {
                w32(12, (i32)si.band);
                w32(16, si.fd);
            } else {
                w32(12, si.pid);
                w32(16, (i32)si.uid);
                w32(20, (i32)si.value);
            }
    }
}

u16 read_seg(int which) {
    u16 v = 0;
    switch (which) {
        case 0: asm volatile("mov %%gs, %0" : "=r"(v)); break;
        case 1: asm volatile("mov %%fs, %0" : "=r"(v)); break;
        case 2: asm volatile("mov %%es, %0" : "=r"(v)); break;
        default: asm volatile("mov %%ds, %0" : "=r"(v)); break;
    }
    return v;
}

// Selector a 32-bit program may load: null, flat user data/code or a present TLS slot.
u16 valid_user_sel(u16 sel, const Thread* t) {
    if ((sel & ~3) == 0) return 0;
    if ((sel & 7) != 3) return 0;
    u16 idx = sel >> 3;
    if (idx == 3 || idx == 4 || idx == 5) return sel;
    if (idx >= arch::GDT_TLS_FIRST && idx < arch::GDT_TLS_FIRST + arch::GDT_TLS_COUNT &&
        (t->tls_desc[idx - arch::GDT_TLS_FIRST] & (1ull << 47)))
        return sel;
    return 0;
}

void fill_sigcontext32(const TrapFrame* f, Sigcontext32* sc, u64 oldmask, u64 fpstate, const SigInfo* info) {
    memset(sc, 0, sizeof(*sc));
    sc->gs = read_seg(0);
    sc->fs = read_seg(1);
    sc->es = read_seg(2);
    sc->ds = read_seg(3);
    sc->di = (u32)f->rdi;
    sc->si = (u32)f->rsi;
    sc->bp = (u32)f->rbp;
    sc->sp = (u32)f->rsp;
    sc->bx = (u32)f->rbx;
    sc->dx = (u32)f->rdx;
    sc->cx = (u32)f->rcx;
    sc->ax = (u32)f->rax;
    sc->trapno = f->vector < 32 ? (u32)f->vector : 0;
    sc->err = f->vector < 32 ? (u32)f->error : 0;
    sc->ip = (u32)f->rip;
    sc->cs = (u16)f->cs;
    sc->flags = (u32)f->rflags;
    sc->sp_at_signal = (u32)f->rsp;
    sc->ss = (u16)f->ss;
    sc->fpstate = (u32)fpstate;
    sc->oldmask = (u32)oldmask;
    sc->cr2 = info ? (u32)info->addr : 0;
}

// Saves the FPU state as an ia32 fpstate (fsave header + FXSAVE/XSAVE image) at `fpstate`.
bool save_fpu32(Thread* t, u64 fpstate) {
    u32 xs = g_cpu_features.xsave_size;
    sched::prepare_thread_fpu(t);
    fpu_save_live(t->fpu);
    const u8* fx = t->fpu;
    if (g_cpu_features.osxsave) {
        u32* sw = reinterpret_cast<u32*>(t->fpu + 464);
        sw[0] = FP_XSTATE_MAGIC1;
        sw[1] = xs + 4 + FSAVE_HDR;
        memcpy(&sw[2], &g_cpu_features.xcr0, 8);
        sw[4] = xs;
        for (int i = 5; i < 12; i++) sw[i] = 0;
    }
    // Legacy fsave header, converted from the FXSAVE image.
    u8 hdr[FSAVE_HDR];
    memset(hdr, 0, sizeof(hdr));
    u16 fcw, fsw, fop, fcs, fds;
    u32 fip, fdp;
    memcpy(&fcw, fx + 0, 2);
    memcpy(&fsw, fx + 2, 2);
    u8 ftw = fx[4];
    memcpy(&fop, fx + 6, 2);
    memcpy(&fip, fx + 8, 4);
    memcpy(&fcs, fx + 12, 2);
    memcpy(&fdp, fx + 16, 4);
    memcpy(&fds, fx + 20, 2);
    u32 v;
    v = 0xffff0000u | fcw;
    memcpy(hdr + 0, &v, 4);
    v = 0xffff0000u | fsw;
    memcpy(hdr + 4, &v, 4);
    v = 0xffff0000u;
    for (int i = 0; i < 8; i++)
        if (!(ftw & (1u << i))) v |= 3u << (2 * i);  // empty; non-empty registers reported as valid
    memcpy(hdr + 8, &v, 4);
    memcpy(hdr + 12, &fip, 4);
    v = fcs | ((u32)(fop & 0x7ff) << 16);
    memcpy(hdr + 16, &v, 4);
    memcpy(hdr + 20, &fdp, 4);
    v = 0xffff0000u | fds;
    memcpy(hdr + 24, &v, 4);
    for (int i = 0; i < 8; i++) memcpy(hdr + 28 + 10 * i, fx + 32 + 16 * i, 10);
    memcpy(hdr + 108, &fsw, 2);  // status
    u16 magic = 0;               // X86_FXSR_MAGIC: FXSR data follows
    memcpy(hdr + 110, &magic, 2);
    if (!copy_to_user(reinterpret_cast<void*>(fpstate), hdr, sizeof(hdr))) return false;
    if (!copy_to_user(reinterpret_cast<void*>(fpstate + FSAVE_HDR), t->fpu, xs)) return false;
    u32 magic2 = FP_XSTATE_MAGIC2;
    if (g_cpu_features.osxsave && !copy_to_user(reinterpret_cast<void*>(fpstate + FSAVE_HDR + xs), &magic2, 4))
        return false;
    return true;
}

bool restore_fpu32(Thread* t, u32 fpstate) {
    sched::prepare_thread_fpu(t);
    if (!fpstate) {
        fpu_reset_live();
        return true;
    }
    u32 xs = g_cpu_features.xsave_size;
    if (!copy_from_user(t->fpu, reinterpret_cast<void*>((u64)fpstate + FSAVE_HDR), xs)) return false;
    u32* mxcsr = reinterpret_cast<u32*>(t->fpu + 24);
    *mxcsr &= 0xFFFF;
    if (g_cpu_features.osxsave) {
        u32* sw = reinterpret_cast<u32*>(t->fpu + 464);
        u64* hdr = reinterpret_cast<u64*>(t->fpu + 512);
        if (sw[0] == FP_XSTATE_MAGIC1) hdr[0] &= g_cpu_features.xcr0;
        else hdr[0] = 3;
        for (int i = 1; i < 8; i++) hdr[i] = 0;
    }
    fpu_restore_live(t->fpu, ~0ull);
    return true;
}

void load_seg32(int which, u16 sel) {
    switch (which) {
        case 0: {
            bool irq = arch::irq_save();
            asm volatile("swapgs; mov %0, %%gs; swapgs" : : "r"(sel) : "memory");
            arch::irq_restore(irq);
            break;
        }
        case 1: asm volatile("mov %0, %%fs" : : "r"(sel)); break;
        case 2: asm volatile("mov %0, %%es" : : "r"(sel)); break;
        default: asm volatile("mov %0, %%ds" : : "r"(sel)); break;
    }
}

bool restore_sigcontext32(TrapFrame* f, const Sigcontext32& sc) {
    Thread* t = current_thread();
    f->rdi = sc.di;
    f->rsi = sc.si;
    f->rbp = sc.bp;
    f->rsp = sc.sp;
    f->rbx = sc.bx;
    f->rdx = sc.dx;
    f->rcx = sc.cx;
    f->rax = sc.ax;
    f->rip = sc.ip;
    f->rflags = (f->rflags & ~FIX_EFLAGS) | (sc.flags & FIX_EFLAGS) | 0x200;
    f->cs = arch::USER_CS32;
    f->ss = arch::USER_DS;
    f->vector = 0x200;
    u16 gs = valid_user_sel(sc.gs, t), fs = valid_user_sel(sc.fs, t);
    u16 es = valid_user_sel(sc.es, t), ds = valid_user_sel(sc.ds, t);
    load_seg32(0, gs);
    load_seg32(1, fs);
    load_seg32(2, es ? es : arch::USER_DS);
    load_seg32(3, ds ? ds : arch::USER_DS);
    t->gsindex = gs;
    t->fsindex = fs;
    return restore_fpu32(t, sc.fpstate);
}

bool setup_frame32_impl(TrapFrame* f, int signo, const SigInfo* info, const KSigAction* ka, u64 oldmask) {
    Thread* t = current_thread();
    bool rt = ka->flags & SA_SIGINFO;
    u64 sp = (u32)f->rsp;
    bool was_on_alt = on_altstack(t, sp);
    if ((ka->flags & SA_ONSTACK) && t->altstack_size && !(t->altstack_flags & SS_DISABLE) && !was_on_alt)
        sp = t->altstack_sp + t->altstack_size;
    u32 xs = g_cpu_features.xsave_size;
    u64 buf_fx = (sp - (xs + 4)) & ~63ull;
    u64 fpstate = buf_fx - FSAVE_HDR;
    sp = fpstate;
    sp -= rt ? sizeof(RtSigframe32) : sizeof(Sigframe32);
    sp = ((sp + 4) & ~15ull) - 4;
    u64 frame = sp;
    if (frame < 4096 || fpstate + FSAVE_HDR + xs + 4 > 0x100000000ull) return false;
    if (!save_fpu32(t, fpstate)) return false;

    u32 restorer = (ka->flags & SA_RESTORER) ? (u32)ka->restorer : 0;
    if (rt) {
        RtSigframe32 fr;
        memset(&fr, 0, sizeof(fr));
        fr.pretcode = restorer ? restorer : (u32)(frame + __builtin_offsetof(RtSigframe32, retcode));
        fr.sig = signo;
        fr.pinfo = (u32)(frame + __builtin_offsetof(RtSigframe32, info));
        fr.puc = (u32)(frame + __builtin_offsetof(RtSigframe32, uc));
        SigInfo dflt;
        dflt.signo = signo;
        dflt.code = SI_KERNEL;
        to_compat_siginfo(info ? *info : dflt, fr.info);
        fr.uc.uc_flags = g_cpu_features.osxsave ? UC_FP_XSTATE : 0;
        fr.uc.ss_sp = (u32)t->altstack_sp;
        fr.uc.ss_size = (u32)t->altstack_size;
        fr.uc.ss_flags = (i32)(t->altstack_size ? (was_on_alt ? SS_ONSTACK : 0) : SS_DISABLE);
        fill_sigcontext32(f, &fr.uc.mc, oldmask, fpstate, info);
        fr.uc.sigmask[0] = (u32)oldmask;
        fr.uc.sigmask[1] = (u32)(oldmask >> 32);
        // movl $__NR_rt_sigreturn, %eax; int $0x80
        fr.retcode[0] = 0xb8;
        memcpy(&fr.retcode[1], &NR32_RT_SIGRETURN, 4);
        fr.retcode[5] = 0xcd;
        fr.retcode[6] = 0x80;
        if (!copy_to_user(reinterpret_cast<void*>(frame), &fr, sizeof(fr))) return false;
        f->rax = (u32)signo;
        f->rdx = fr.pinfo;
        f->rcx = fr.puc;
    } else {
        Sigframe32 fr;
        memset(&fr, 0, sizeof(fr));
        fr.pretcode = restorer ? restorer : (u32)(frame + __builtin_offsetof(Sigframe32, retcode));
        fr.sig = signo;
        fill_sigcontext32(f, &fr.sc, oldmask, fpstate, info);
        fr.extramask = (u32)(oldmask >> 32);
        // popl %eax; movl $__NR_sigreturn, %eax; int $0x80
        fr.retcode[0] = 0x58;
        fr.retcode[1] = 0xb8;
        memcpy(&fr.retcode[2], &NR32_SIGRETURN, 4);
        fr.retcode[6] = 0xcd;
        fr.retcode[7] = 0x80;
        if (!copy_to_user(reinterpret_cast<void*>(frame), &fr, sizeof(fr))) return false;
        f->rax = (u32)signo;
        f->rdx = 0;
        f->rcx = 0;
    }
    f->rip = (u32)ka->handler;
    f->rsp = frame;
    f->rflags &= ~(0x400ull | 0x100ull | 0x10000ull);
    f->cs = arch::USER_CS32;
    f->ss = arch::USER_DS;
    f->vector = 0x200;
    load_seg32(2, arch::USER_DS);
    load_seg32(3, arch::USER_DS);
    fpu_reset_live();
    return true;
}

}  // namespace

void fpu_reset_current() { fpu_reset_live(); }

void siginfo_to_user64(const SigInfo& si, u8* out) { to_linux_siginfo(si, out); }
void siginfo_to_user32(const SigInfo& si, u8* out) { to_compat_siginfo(si, out); }

bool setup_frame32(TrapFrame* f, int signo, const SigInfo* info, const KSigAction* ka, u64 oldmask) {
    return setup_frame32_impl(f, signo, info, ka, oldmask);
}

i64 sigreturn32(TrapFrame* f, bool rt) {
    Thread* t = current_thread();
    Process* p = t->process;
    u64 sp = (u32)f->rsp;
    if (rt) {
        u64 frame = sp - 4;
        RtSigframe32 fr;
        if (!copy_from_user(&fr, reinterpret_cast<void*>(frame), sizeof(fr))) {
            force_fault(SIGSEGV, SI_KERNEL, frame);
            return (i64)f->rax;
        }
        u64 mask = fr.uc.sigmask[0] | ((u64)fr.uc.sigmask[1] << 32);
        bool irq = p->lock.lock();
        t->sigmask = mask & ~UNBLOCKABLE;
        p->lock.unlock(irq);
        if (!restore_sigcontext32(f, fr.uc.mc)) {
            force_fault(SIGSEGV, SI_KERNEL, fr.uc.mc.fpstate);
            return (i64)f->rax;
        }
        if (!(fr.uc.ss_flags & SS_DISABLE) && fr.uc.ss_size >= 2048 && !on_altstack(t, f->rsp)) {
            t->altstack_sp = fr.uc.ss_sp;
            t->altstack_size = fr.uc.ss_size;
            t->altstack_flags = 0;
        }
    } else {
        u64 frame = sp - 8;
        Sigframe32 fr;
        if (!copy_from_user(&fr, reinterpret_cast<void*>(frame), sizeof(fr))) {
            force_fault(SIGSEGV, SI_KERNEL, frame);
            return (i64)f->rax;
        }
        u64 mask = fr.sc.oldmask | ((u64)fr.extramask << 32);
        bool irq = p->lock.lock();
        t->sigmask = mask & ~UNBLOCKABLE;
        p->lock.unlock(irq);
        if (!restore_sigcontext32(f, fr.sc)) {
            force_fault(SIGSEGV, SI_KERNEL, fr.sc.fpstate);
            return (i64)f->rax;
        }
    }
    return (i64)(u32)f->rax;
}

int send_tid(Process* p, u32 tid, int s, const SigInfo* info) {
    if (s < 0 || s > NSIG) return -(int)err::EINVAL;
    if (!p || p->is_kernel) return -(int)err::ESRCH;
    bool irq = p->lock.lock();
    Thread* target = nullptr;
    for (Thread* t : p->threads)
        if (t->tid == tid && t->state != ThreadState::Dead) {
            target = t;
            break;
        }
    if (!target || p->zombie) {
        p->lock.unlock(irq);
        return -(int)err::ESRCH;
    }
    if (s == 0) {
        p->lock.unlock(irq);
        return 0;
    }
    prepare_signal(p, s);
    if (s == SIGKILL) {
        // SIGKILL always kills the whole thread group.
        p->exiting = true;
        p->group_exit_status = SIGKILL;
        p->stopped = false;
        for (Thread* t : p->threads) {
            t->sigpending |= bit(SIGKILL);
            kick(t);
        }
        p->stop_wq.wake_all();
    } else if (!ignored(p, s) || ((target->sigmask | target->real_blocked) & bit(s))) {
        queue_info(&target->siginfo_pending[s - 1], &target->sigpending, s, info);
        p->signalfd_wq.wake_all();
        kick(target);
    }
    p->lock.unlock(irq);
    return 0;
}

void discard_pending(Process* p, int s) {
    bool irq = p->lock.lock();
    if (p->shared_sigpending & bit(s)) {
        p->shared_sigpending &= ~bit(s);
        kfree(p->shared_siginfo[s - 1]);
        p->shared_siginfo[s - 1] = nullptr;
    }
    for (Thread* t : p->threads) {
        if (t->sigpending & bit(s)) {
            t->sigpending &= ~bit(s);
            kfree(t->siginfo_pending[s - 1]);
            t->siginfo_pending[s - 1] = nullptr;
        }
    }
    p->lock.unlock(irq);
}

bool default_ignored(int s) { return s == SIGCHLD || s == SIGURG || s == SIGWINCH || s == SIGCONT; }
bool is_stop_signal(int s) { return s == SIGSTOP || s == SIGTSTP || s == SIGTTIN || s == SIGTTOU; }

static bool default_core(int s) {
    return s == SIGQUIT || s == SIGILL || s == SIGTRAP || s == SIGABRT || s == SIGBUS || s == SIGFPE ||
           s == SIGSEGV || s == SIGXCPU || s == SIGXFSZ || s == SIGSYS;
}

SignalHandlers* handlers_alloc() { return new SignalHandlers(); }

SignalHandlers* handlers_clone(SignalHandlers* h) {
    auto* n = new SignalHandlers();
    if (!n) return nullptr;
    bool irq = h->lock.lock();
    for (int i = 0; i < NSIG; i++) n->action[i] = h->action[i];
    h->lock.unlock(irq);
    return n;
}

void handlers_put(SignalHandlers* h) {
    if (h && __atomic_sub_fetch(&h->refs, 1, __ATOMIC_ACQ_REL) == 0) delete h;
}

void handlers_reset_on_exec(SignalHandlers* h) {
    bool irq = h->lock.lock();
    for (auto& a : h->action) {
        if (a.handler != SIG_IGN) a.handler = SIG_DFL;
        a.flags = 0;
        a.mask = 0;
        a.restorer = 0;
    }
    h->lock.unlock(irq);
}

void signal_wake(Thread* t) { sched::wake_interruptible(t); }

int send_thread(Thread* t, int s, const SigInfo* info) {
    if (s < 1 || s > NSIG) return -(int)err::EINVAL;
    Process* p = t->process;
    if (!p || p->is_kernel) return -(int)err::EPERM;
    bool irq = p->lock.lock();
    if (t->state == ThreadState::Dead || p->zombie) {
        p->lock.unlock(irq);
        return 0;
    }
    prepare_signal(p, s);
    if (!ignored(p, s) || ((t->sigmask | t->real_blocked) & bit(s))) {
        queue_info(&t->siginfo_pending[s - 1], &t->sigpending, s, info);
        p->signalfd_wq.wake_all();
        if (s == SIGKILL) {
            p->stop_wq.wake_all();
        }
        kick(t);
    }
    p->lock.unlock(irq);
    return 0;
}

int send_process(Process* p, int s, const SigInfo* info) {
    if (s < 0 || s > NSIG) return -(int)err::EINVAL;
    if (!p || p->is_kernel) return -(int)err::EPERM;
    if (s == 0) return 0;
    bool irq = p->lock.lock();
    if (p->zombie || p->exiting) {
        p->lock.unlock(irq);
        return 0;
    }
    prepare_signal(p, s);
    if (ignored(p, s)) {
        bool blocked_everywhere = true;
        for (Thread* t : p->threads)
            if (!((t->sigmask | t->real_blocked) & bit(s))) blocked_everywhere = false;
        if (!blocked_everywhere) {
            p->lock.unlock(irq);
            return 0;
        }
    }
    if (s == SIGKILL) {
        p->exiting = true;
        p->group_exit_status = SIGKILL;
        p->stopped = false;
        for (Thread* t : p->threads) {
            t->sigpending |= bit(SIGKILL);
            kick(t);
        }
        p->stop_wq.wake_all();
        p->lock.unlock(irq);
        return 0;
    }
    queue_info(&p->shared_siginfo[s - 1], &p->shared_sigpending, s, info);
    p->signalfd_wq.wake_all();
    // Wake one thread that can take the signal.
    for (Thread* t : p->threads) {
        if (!(t->sigmask & bit(s))) {
            kick(t);
            break;
        }
    }
    p->lock.unlock(irq);
    return 0;
}

int send_group(i32 pgid, int s, const SigInfo* info) {
    int found = 0;
    nstd::Vector<Process*> targets;
    {
        MutexGuard g(proc::g_tree_lock);
        for (Process* p : proc::g_all) {
            if (p->pgid == pgid && !p->is_kernel && !p->zombie) {
                proc::get(p);
                targets.push_back(p);
            }
        }
    }
    for (Process* p : targets) {
        send_process(p, s, info);
        found++;
        proc::put(p);
    }
    return found ? 0 : -(int)err::ESRCH;
}

void force_fault(int s, int code, u64 addr) {
    Thread* t = current_thread();
    Process* p = t->process;
    SigInfo si;
    si.signo = s;
    si.code = code;
    si.addr = addr;
    {
        bool irq = p->lock.lock();
        bool irq2 = p->sighand->lock.lock();
        KSigAction& a = p->sighand->action[s - 1];
        if (a.handler == SIG_IGN || (t->sigmask & bit(s))) {
            a.handler = SIG_DFL;
            t->sigmask &= ~bit(s);
        }
        p->sighand->lock.raw_unlock();
        arch::irq_restore(irq2);
        // A synchronous fault replaces an older pending instance.
        if (t->sigpending & bit(s)) {
            kfree(t->siginfo_pending[s - 1]);
            t->siginfo_pending[s - 1] = nullptr;
            t->sigpending &= ~bit(s);
        }
        queue_info(&t->siginfo_pending[s - 1], &t->sigpending, s, &si);
        p->lock.unlock(irq);
    }
}

int dequeue_from(u64 set, SigInfo* out) {
    Thread* t = current_thread();
    Process* p = t->process;
    bool irq = p->lock.lock();
    int s = pick_signal(t->sigpending & set);
    void** slot;
    u64* pend;
    if (s) {
        slot = &t->siginfo_pending[s - 1];
        pend = &t->sigpending;
    } else {
        s = pick_signal(p->shared_sigpending & set);
        slot = &p->shared_siginfo[s ? s - 1 : 0];
        pend = &p->shared_sigpending;
    }
    if (s) {
        *pend &= ~bit(s);
        auto* si = static_cast<SigInfo*>(*slot);
        *slot = nullptr;
        if (si) {
            *out = *si;
            kfree(si);
        } else {
            *out = SigInfo{};
            out->signo = s;
        }
    }
    p->lock.unlock(irq);
    return s;
}

bool pending_for_current() {
    Thread* t = current_thread();
    if (t->kernel_thread) return false;
    Process* p = t->process;
    if (p->exiting) return true;
    u64 pend = __atomic_load_n(&t->sigpending, __ATOMIC_RELAXED) |
               __atomic_load_n(&p->shared_sigpending, __ATOMIC_RELAXED);
    return (pend & ~t->sigmask) != 0;
}

void do_group_stop(int signo) {
    Thread* t = current_thread();
    Process* p = t->process;
    bool notify = false;
    bool irq = p->lock.lock();
    if (!p->stopped && !p->exiting) {
        p->stopped = true;
        p->stop_signal = signo;
        p->stop_report = true;
        notify = true;
        for (Thread* o : p->threads)
            if (o != t) kick(o);
    }
    p->lock.unlock(irq);
    if (notify && p->parent) {
        Process* parent = p->parent;
        bool nocldstop = parent->sighand && (parent->sighand->action[SIGCHLD - 1].flags & SA_NOCLDSTOP);
        if (!nocldstop) {
            SigInfo si;
            si.signo = SIGCHLD;
            si.code = CLD_STOPPED;
            si.pid = p->pid;
            si.status = signo;
            send_process(parent, SIGCHLD, &si);
        }
        proc::report_job_change(p);
    }
}

void deliver_pending(TrapFrame* f) {
    Thread* t = current_thread();
    Process* p = t->process;
    if (p->exiting) proc::exit_group(p->group_exit_status);
    if (p->stopped) {
        wait_event(
            p->stop_wq, [&] { return !p->stopped || p->exiting || (t->sigpending & bit(SIGKILL)); }, false);
        return;
    }
    SigInfo info;
    int s = dequeue_from(~t->sigmask, &info);
    if (!s) {
        handle_restart(f, nullptr);
        if (t->restore_sigmask) {
            t->sigmask = t->saved_sigmask;
            t->restore_sigmask = false;
        }
        return;
    }
    KSigAction ka;
    {
        bool irq = p->sighand->lock.lock();
        ka = p->sighand->action[s - 1];
        if (ka.handler > SIG_IGN && (ka.flags & SA_RESETHAND)) p->sighand->action[s - 1] = KSigAction{};
        p->sighand->lock.unlock(irq);
    }
    if (s == SIGKILL) proc::exit_group(SIGKILL);
    if (ka.handler == SIG_IGN) return;
    if (ka.handler == SIG_DFL) {
        if (default_ignored(s)) return;
        if (is_stop_signal(s)) {
            do_group_stop(s);
            return;
        }
        proc::exit_group(s | (default_core(s) ? 0x80 : 0));
    }
    handle_restart(f, &ka);
    u64 oldmask = t->restore_sigmask ? t->saved_sigmask : t->sigmask;
    t->restore_sigmask = false;
    bool ok;
    if (f->cs == arch::USER_CS32) ok = setup_frame32(f, s, &info, &ka, oldmask);
    else ok = setup_rt_frame64(f, s, &info, &ka, oldmask);
    if (!ok) {
        LOGD("signal", "pid %d: cannot set up frame for signal %d", p->pid, s);
        proc::exit_group(SIGSEGV | 0x80);
    }
    bool irq = p->lock.lock();
    t->sigmask = oldmask | ka.mask;
    if (!(ka.flags & SA_NODEFER)) t->sigmask |= bit(s);
    t->sigmask &= ~UNBLOCKABLE;
    p->lock.unlock(irq);
}

i64 rt_sigreturn(TrapFrame* f) {
    Thread* t = current_thread();
    u64 frame = f->rsp - 8;
    RtSigframe64 fr;
    if (!copy_from_user(&fr, reinterpret_cast<void*>(frame), sizeof(fr))) {
        force_fault(SIGSEGV, SI_KERNEL, frame);
        return (i64)f->rax;
    }
    const auto& mc = fr.uc.mc;
    f->r8 = mc.r8;
    f->r9 = mc.r9;
    f->r10 = mc.r10;
    f->r11 = mc.r11;
    f->r12 = mc.r12;
    f->r13 = mc.r13;
    f->r14 = mc.r14;
    f->r15 = mc.r15;
    f->rdi = mc.rdi;
    f->rsi = mc.rsi;
    f->rbp = mc.rbp;
    f->rbx = mc.rbx;
    f->rdx = mc.rdx;
    f->rax = mc.rax;
    f->rcx = mc.rcx;
    f->rsp = mc.rsp;
    f->rip = mc.rip;
    f->rflags = (f->rflags & ~FIX_EFLAGS) | (mc.eflags & FIX_EFLAGS) | 0x200;
    f->cs = (mc.cs == arch::USER_CS32) ? arch::USER_CS32 : arch::USER_CS64;
    f->ss = arch::USER_DS;
    f->vector = 0x200;
    // Signal mask and alternate stack.
    {
        Process* p = t->process;
        bool irq = p->lock.lock();
        t->sigmask = fr.uc.sigmask & ~UNBLOCKABLE;
        p->lock.unlock(irq);
        const auto& st = fr.uc.uc_stack;
        if (!(st.ss_flags & SS_DISABLE) && st.ss_size >= 2048) {
            if (!on_altstack(t, f->rsp)) {
                t->altstack_sp = st.ss_sp;
                t->altstack_size = st.ss_size;
                t->altstack_flags = 0;
            }
        }
    }
    // FPU state.
    sched::prepare_thread_fpu(t);
    if (mc.fpstate) {
        u32 xs = g_cpu_features.xsave_size;
        if (!copy_from_user(t->fpu, reinterpret_cast<void*>(mc.fpstate), xs)) {
            force_fault(SIGSEGV, SI_KERNEL, mc.fpstate);
            return (i64)f->rax;
        }
        u32* mxcsr = reinterpret_cast<u32*>(t->fpu + 24);
        *mxcsr &= 0xFFFF;
        if (g_cpu_features.osxsave) {
            u32* sw = reinterpret_cast<u32*>(t->fpu + 464);
            u64* hdr = reinterpret_cast<u64*>(t->fpu + 512);
            bool xstate = (fr.uc.uc_flags & UC_FP_XSTATE) && sw[0] == FP_XSTATE_MAGIC1;
            if (xstate) {
                hdr[0] &= g_cpu_features.xcr0;  // XSTATE_BV
                for (int i = 1; i < 8; i++) hdr[i] = 0;
            } else {
                hdr[0] = 3;  // legacy fxsave image: x87 + SSE only
                for (int i = 1; i < 8; i++) hdr[i] = 0;
            }
        }
        fpu_restore_live(t->fpu, ~0ull);
    } else {
        fpu_reset_live();
    }
    return (i64)f->rax;
}

}  // namespace sig

bool current_signal_pending() { return sig::pending_for_current(); }

extern "C" void user_return_prepare(TrapFrame* f) {
    for (;;) {
        if (this_cpu()->need_resched) {
            sched::schedule();
            continue;
        }
        Thread* t = current_thread();
        if (t->kernel_thread) return;
        Process* p = t->process;
        bool restart = (f->vector == VEC_SYSCALL_MARK || f->vector == VEC_INT80) &&
                       ((i64)f->rax >= -516 && (i64)f->rax <= -512);
        if (f->vector == VEC_INT80) {
            i32 r = (i32)(u32)f->rax;
            restart = r >= -516 && r <= -512;
        }
        if (!(p->exiting || p->stopped || restart || t->restore_sigmask || sig::pending_for_current())) return;
        arch::sti();
        sig::deliver_pending(f);
        arch::cli();
    }
}
