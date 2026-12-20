// Process life cycle: clone/fork/vfork, thread and group exit, zombies and
// wait4/waitid, and the creation of init (pid 1).
#include <kernel/apic.h>
#include <kernel/cpu.h>
#include <kernel/futex.h>
#include <kernel/interrupts.h>
#include <kernel/lifecycle.h>
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/time.h>
#include <kernel/tty.h>
#include <kernel/vfs.h>
#include <kernel/vm.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);
extern "C" size_t strlcpy(char*, const char*, size_t);
extern "C" [[noreturn]] void enter_user_mode(TrapFrame* f);

using namespace err;

namespace proc {

namespace {

Process* g_init = nullptr;

FsContext* fs_clone(FsContext* fs) {
    auto* n = new FsContext();
    bool irq = fs->lock.lock();
    n->root = fs->root;
    n->cwd = fs->cwd;
    fs->lock.unlock(irq);
    return n;
}

void fs_put(FsContext* fs) {
    if (__atomic_sub_fetch(&fs->refs, 1, __ATOMIC_ACQ_REL) == 0) delete fs;
}

void files_put(FdTable* t) {
    if (__atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        t->close_all();
        delete t;
    }
}

// Wakes the parent's waiters after a state change of `child`. Called with
// g_tree_lock held.
void notify_parent_locked(Process* child) {
    Process* parent = child->parent;
    if (!parent) return;
    __atomic_add_fetch(&parent->child_events, 1, __ATOMIC_RELEASE);
    parent->child_wait.wake_all();
}

bool parent_ignores_children(Process* parent) {
    if (!parent->sighand) return false;
    const sig::KSigAction& a = parent->sighand->action[sig::SIGCHLD - 1];
    return a.handler == sig::SIG_IGN || (a.flags & sig::SA_NOCLDWAIT);
}

// Last thread of `p` has gone: release resources and become a zombie.
void process_exit(Process* p) {
    Thread* t = current_thread();
    // Address space: switch away before dropping it.
    {
        nstd::RefPtr<AddressSpace> mm = nstd::move(p->mm);
        vm_switch_to_kernel();
        mm = nullptr;
    }
    if (p->files) {
        FdTable* f = p->files;
        p->files = nullptr;
        files_put(f);
    }
    if (p->fs) {
        FsContext* fs = p->fs;
        p->fs = nullptr;
        fs_put(fs);
    }
    // A running interval-timer callback may re-arm once; cancel twice.
    __atomic_store_n(&p->itimer_interval_ns, 0, __ATOMIC_RELEASE);
    timers::cancel(&p->alarm_timer);
    timers::cancel(&p->alarm_timer);
    // Controlling terminal / session.
    if (p->pid == p->sid && p->ctty) tty::session_leader_exit(p);
    if (p->ctty) {
        Tty* tt = p->ctty;
        p->ctty = nullptr;
        tty::put(tt);
    }
    // vfork parent waiting for us.
    if (!p->vfork_done) {
        p->vfork_done = true;
        p->vfork_wait.wake_all();
    }

    bool autoreap = false;
    Process* notify = nullptr;
    sig::SigInfo si;
    {
        MutexGuard g(g_tree_lock);
        // Reparent children to init; zombies among them are reported there.
        bool zombie_children = false;
        while (Process* c = p->children.pop_front()) {
            Process* np = g_init && g_init != p ? g_init : nullptr;
            c->parent = np;
            if (np) {
                np->children.push_back(c);
                if (c->zombie) zombie_children = true;
            }
            c->exit_signal = sig::SIGCHLD;
        }
        if (zombie_children && g_init) notify_parent_locked(g_init);

        // Accumulate our CPU time for the parent's cutime/cstime.
        p->zombie = true;
        Process* parent = p->parent;
        if (parent) {
            int st = p->exit_status;
            si.signo = p->exit_signal;
            si.pid = p->pid;
            si.uid = p->cred.uid;
            if ((st & 0x7f) == 0) {
                si.code = sig::CLD_EXITED;
                si.status = (st >> 8) & 0xff;
            } else {
                si.code = (st & 0x80) ? sig::CLD_DUMPED : sig::CLD_KILLED;
                si.status = st & 0x7f;
            }
            si.utime = (i64)(p->utime_ns / 10000000ull);
            si.stime = (i64)(p->stime_ns / 10000000ull);
            if (p->exit_signal == sig::SIGCHLD && parent_ignores_children(parent)) autoreap = true;
            if (p->exit_signal > 0) {
                notify = parent;
                get(parent);
            }
            notify_parent_locked(p);
        } else {
            autoreap = true;
        }
    }
    if (notify) {
        sig::send_process(notify, si.signo, &si);
        put(notify);
    }
    (void)t;
    if (autoreap) reap(p);
}

[[noreturn]] void thread_die() {
    Thread* t = current_thread();
    arch::cli();
    sched::g_rq_lock.raw_lock();
    t->state = ThreadState::Dead;
    sched::g_rq_lock.raw_unlock();
    sched::schedule();
    panic("dead thread %u rescheduled", t->tid);
}

}  // namespace

Process* init_process() { return g_init; }

[[noreturn]] void exit_thread(int code) {
    Thread* t = current_thread();
    Process* p = t->process;
    arch::sti();
    // Linux clear_child_tid protocol (pthread_join).
    if (t->clear_child_tid && p->mm) {
        u32 zero = 0;
        if (copy_to_user(reinterpret_cast<void*>(t->clear_child_tid), &zero, 4))
            futex::wake(t->clear_child_tid, 1, ~0u, false);
        t->clear_child_tid = 0;
    }
    if (t->robust_list && p->mm) futex::exit_robust_list(t);
    bool last;
    {
        bool irq = p->lock.lock();
        if (t->proc_node.linked()) {
            p->threads.remove(t);
            p->thread_count--;
        }
        p->utime_ns += t->utime_ns;
        p->stime_ns += t->stime_ns;
        last = p->thread_count == 0;
        if (last && !p->exiting) {
            p->exit_status = (code & 0xff) << 8;
        } else if (last) {
            p->exit_status = p->group_exit_status;
        }
        // Discard pending thread-directed signal info.
        for (int i = 0; i < 64; i++)
            if (t->siginfo_pending[i]) {
                kfree(t->siginfo_pending[i]);
                t->siginfo_pending[i] = nullptr;
            }
        t->sigpending = 0;
        p->lock.unlock(irq);
    }
    // A thread waiting in execve for the others to go away.
    if (p->de_thread) p->stop_wq.wake_all();
    if (last) process_exit(p);
    thread_die();
}

[[noreturn]] void exit_group(int wait_status) {
    Thread* t = current_thread();
    Process* p = t->process;
    {
        bool irq = p->lock.lock();
        if (p->de_thread && p->de_thread != t) {
            // execve in another thread: only this thread goes away.
            p->lock.unlock(irq);
            exit_thread(0);
        }
        if (!p->exiting) {
            p->exiting = true;
            p->group_exit_status = wait_status;
            p->group_exit_by = t;
            p->stopped = false;
        }
        for (Thread* o : p->threads) {
            if (o == t) continue;
            o->sigpending |= sig::bit(sig::SIGKILL);
        }
        p->lock.unlock(irq);
    }
    // Kick the other threads (outside the process lock: wake takes rq lock).
    {
        nstd::Vector<Thread*> others;
        bool irq = p->lock.lock();
        for (Thread* o : p->threads)
            if (o != t) others.push_back(o);
        p->lock.unlock(irq);
        for (Thread* o : others) {
            sched::wake_interruptible(o);
            int oc = o->cpu;
            if (o->on_cpu && oc >= 0 && (u32)oc != this_cpu()->id) apic::send_ipi(g_cpus[oc].lapic_id, VEC_RESCHED);
        }
    }
    p->stop_wq.wake_all();
    exit_thread(0);
}

// ---- clone -------------------------------------------------------------------------------

i64 do_clone(TrapFrame* f, const CloneArgs& a) {
    Thread* cur = current_thread();
    Process* cp = cur->process;
    u64 flags = a.flags;
    constexpr u64 NS_FLAGS = 0x00020000 | 0x02000000 | 0x04000000 | 0x08000000 | 0x10000000 | 0x20000000 | 0x40000000;
    if (flags & NS_FLAGS) return -EINVAL;
    if ((flags & CLONE_THREAD) && !(flags & CLONE_SIGHAND)) return -EINVAL;
    if ((flags & CLONE_SIGHAND) && !(flags & CLONE_VM)) return -EINVAL;
    if (cp->exiting) return -EINTR;

    Process* p;
    Thread* t;
    if (flags & CLONE_THREAD) {
        p = cp;
        t = sched::alloc_thread(p, 0);
        if (!t) return -EAGAIN;
        get(p);
    } else {
        Process* parent = (flags & CLONE_PARENT) ? (cp->parent ? cp->parent : cp) : cp;
        p = create(parent);
        if (!p) return -EAGAIN;
        // Resources.
        if (flags & CLONE_VM) p->mm = cp->mm;
        else {
            p->mm = cp->mm->fork();
            if (!p->mm) {
                reap(p);
                return -ENOMEM;
            }
        }
        if (flags & CLONE_FILES) {
            p->files = cp->files;
            __atomic_add_fetch(&p->files->refs, 1, __ATOMIC_RELAXED);
        } else {
            p->files = cp->files->clone();
            if (!p->files) {
                p->mm = nullptr;
                reap(p);
                return -ENOMEM;
            }
        }
        if (flags & CLONE_FS) {
            p->fs = cp->fs;
            __atomic_add_fetch(&p->fs->refs, 1, __ATOMIC_RELAXED);
        } else {
            p->fs = fs_clone(cp->fs);
        }
        if (flags & CLONE_SIGHAND) {
            p->sighand = cp->sighand;
            __atomic_add_fetch(&p->sighand->refs, 1, __ATOMIC_RELAXED);
        } else {
            p->sighand = sig::handlers_clone(cp->sighand);
        }
        if (p->ctty) tty::get(p->ctty);
        p->exit_signal = (int)(a.exit_signal & 0xff);
        p->exe_path = cp->exe_path;
        p->cmdline = cp->cmdline;
        p->environ = cp->environ;
        p->auxv = cp->auxv;
        p->win32 = cp->win32;
        t = sched::alloc_thread(p, p->pid);
        if (!t) {
            process_release_unstarted(p);
            return -EAGAIN;
        }
        get(p);  // thread reference
    }

    // Thread state.
    t->personality = cur->personality;
    t->priority = cur->priority;
    t->affinity = cur->affinity;
    t->sigmask = cur->sigmask;
    memcpy(t->name, cur->name, sizeof(t->name));
    t->fs_base = cur->fs_base;
    t->gs_base = cur->gs_base;
    memcpy(t->tls_desc, cur->tls_desc, sizeof(t->tls_desc));
    // Live segment selectors and bases of the parent.
    {
        u16 fsel, gsel;
        asm volatile("mov %%fs, %0" : "=r"(fsel));
        asm volatile("mov %%gs, %0" : "=r"(gsel));
        t->fsindex = fsel;
        t->gsindex = gsel;
        if (!fsel) t->fs_base = arch::rdmsr(arch::MSR_FS_BASE);
        if (!gsel) t->gs_base = arch::rdmsr(arch::MSR_KERNEL_GS_BASE);
    }
    if (!(flags & CLONE_THREAD)) {
        t->altstack_sp = cur->altstack_sp;
        t->altstack_size = cur->altstack_size;
        t->altstack_flags = cur->altstack_flags;
    }
    sched::copy_current_fpu(t);
    auto* cf = reinterpret_cast<TrapFrame*>(t->kstack_top - sizeof(TrapFrame));
    *cf = *f;
    cf->rax = 0;
    cf->vector = 0x200;
    if (a.stack) cf->rsp = a.stack;
    if (flags & CLONE_SETTLS) {
        if (f->cs == arch::USER_CS32) {
            // i386: tls points to a struct user_desc (set_thread_area).
            i64 r = set_thread_area_for(t, a.tls);
            if (r < 0) {
                // Undo: the thread never ran.
                if (flags & CLONE_THREAD) sched::free_thread(t);
                else {
                    sched::free_thread(t);
                    process_release_unstarted(p);
                }
                return r;
            }
        } else {
            t->fs_base = a.tls;
            t->fsindex = 0;
        }
    }
    if (flags & CLONE_CHILD_SETTID) t->set_child_tid = a.child_tid;
    if (flags & CLONE_CHILD_CLEARTID) t->clear_child_tid = a.child_tid;
    i32 tid = (i32)t->tid;
    if (flags & CLONE_PARENT_SETTID) {
        if (!copy_to_user(reinterpret_cast<void*>(a.parent_tid), &tid, 4)) {
            // Linux ignores the fault here; so do we.
        }
    }
    sched::setup_user_thread(t);

    bool vfork = (flags & CLONE_VFORK) && !(flags & CLONE_THREAD);
    if (vfork) {
        p->vfork_done = false;
        get(p);
    }
    {
        bool irq = p->lock.lock();
        p->threads.push_back(t);
        p->thread_count++;
        p->lock.unlock(irq);
    }
    sched::make_runnable(t);
    if (vfork) {
        wait_event(p->vfork_wait, [&] { return p->vfork_done; }, false);
        put(p);
    }
    return tid;
}

// Frees a process whose first thread could not be created.
void process_release_unstarted(Process* p) {
    p->mm = nullptr;
    if (p->files) {
        files_put(p->files);
        p->files = nullptr;
    }
    if (p->fs) {
        fs_put(p->fs);
        p->fs = nullptr;
    }
    if (p->sighand) {
        sig::handlers_put(p->sighand);
        p->sighand = nullptr;
    }
    if (p->ctty) {
        tty::put(p->ctty);
        p->ctty = nullptr;
    }
    reap(p);
}

// ---- wait ------------------------------------------------------------------------------------
namespace {

bool matches(Process* c, Process* self, i64 pid, u32 options) {
    if (pid > 0 && c->pid != pid) return false;
    if (pid == 0 && c->pgid != self->pgid) return false;
    if (pid < -1 && c->pgid != -pid) return false;
    bool clone_child = c->exit_signal != sig::SIGCHLD;
    if (!(options & WALL)) {
        if ((options & WCLONE) && !clone_child) return false;
        if (!(options & WCLONE) && clone_child) return false;
    }
    return true;
}

}  // namespace

i64 do_wait(i64 pid, u32 options, WaitResult* res) {
    Thread* cur = current_thread();
    Process* self = cur->process;
    if (options & ~(WNOHANG | WUNTRACED | WCONTINUED | WEXITED | WNOWAIT | WALL | WCLONE | WNOTHREAD)) return -EINVAL;
    for (;;) {
        u64 gen;
        Process* found = nullptr;
        int kind = 0;  // 1 exited, 2 stopped, 3 continued
        bool any = false;
        {
            MutexGuard g(g_tree_lock);
            gen = self->child_events;
            for (Process* c : self->children) {
                if (!matches(c, self, pid, options)) continue;
                any = true;
                if (c->zombie && (options & WEXITED)) {
                    // Only when the last thread has really finished exiting.
                    found = c;
                    kind = 1;
                    break;
                }
                if (c->stopped && c->stop_report && (options & WUNTRACED)) {
                    found = c;
                    kind = 2;
                    if (!(options & WNOWAIT)) c->stop_report = false;
                    break;
                }
                if (c->continued_report && (options & WCONTINUED)) {
                    found = c;
                    kind = 3;
                    if (!(options & WNOWAIT)) c->continued_report = false;
                    break;
                }
            }
            if (found) {
                res->pid = found->pid;
                res->uid = found->cred.uid;
                if (kind == 1) {
                    res->status = found->exit_status;
                    int st = found->exit_status;
                    if ((st & 0x7f) == 0) {
                        res->code = sig::CLD_EXITED;
                        res->si_status = (st >> 8) & 0xff;
                    } else {
                        res->code = (st & 0x80) ? sig::CLD_DUMPED : sig::CLD_KILLED;
                        res->si_status = st & 0x7f;
                    }
                    res->utime_ns = found->utime_ns + found->cutime_ns;
                    res->stime_ns = found->stime_ns + found->cstime_ns;
                    if (!(options & WNOWAIT)) {
                        self->cutime_ns += res->utime_ns;
                        self->cstime_ns += res->stime_ns;
                    }
                } else if (kind == 2) {
                    res->status = (found->stop_signal << 8) | 0x7f;
                    res->code = sig::CLD_STOPPED;
                    res->si_status = found->stop_signal;
                } else {
                    res->status = 0xffff;
                    res->code = sig::CLD_CONTINUED;
                    res->si_status = sig::SIGCONT;
                }
                if (kind == 1 && !(options & WNOWAIT)) get(found);
            }
        }
        if (found) {
            if (kind == 1 && !(options & WNOWAIT)) {
                reap(found);
                put(found);
            }
            return res->pid;
        }
        if (!any) return -ECHILD;
        if (options & WNOHANG) return 0;
        int r = wait_event(self->child_wait, [&] { return __atomic_load_n(&self->child_events, __ATOMIC_ACQUIRE) != gen; });
        if (r == WAIT_INTR) return -ERESTARTSYS;
    }
}

// Reports a stop/continue of `p` to its parent (called by the signal code).
void report_job_change(Process* p) {
    MutexGuard g(g_tree_lock);
    notify_parent_locked(p);
}

// ---- init ------------------------------------------------------------------------------------
namespace {

const char* g_init_path = nullptr;

i64 init_main(void*) {
    Thread* t = current_thread();
    TrapFrame* f = t->user_frame;
    memset(f, 0, sizeof(*f));
    const char* candidates[] = {g_init_path, "/sbin/init", "/etc/init", "/bin/init", "/bin/sh"};
    i64 r = -ENOENT;
    for (const char* path : candidates) {
        if (!path) continue;
        const char* argv[] = {path, nullptr};
        const char* envp[] = {"HOME=/root", "TERM=linux", "PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin", nullptr};
        r = exec::execve_kernel(f, path, argv, envp);
        if (r == 0) break;
        LOGW("init", "cannot run %s: error %lld", path, (long long)-r);
    }
    if (r < 0) panic("no working init found");
    enter_user_mode(f);
}

}  // namespace

void start_init(const char* path) {
    g_init_path = path;
    Process* p = create(nullptr, 1);
    KASSERT(p && p->pid == 1);
    g_init = p;
    p->fs = new FsContext();
    p->fs->root = vfs::root_path();
    p->fs->cwd = p->fs->root;
    p->files = new FdTable();
    p->sighand = sig::handlers_alloc();
    p->mm = AddressSpace::create();
    strlcpy(p->comm, "init", sizeof(p->comm));
    // stdin/stdout/stderr on the console.
    nstd::RefPtr<File> con;
    Path none;
    if (vfs::open(none, "/dev/console", O_RDWR | O_NOCTTY, 0, &con) == 0) {
        p->files->alloc(con, false);
        p->files->alloc(con, false);
        p->files->alloc(con, false);
    } else {
        LOGW("init", "cannot open /dev/console");
    }
    Thread* t = sched::alloc_thread(p, 1);
    KASSERT(t);
    get(p);
    strlcpy(t->name, "init", sizeof(t->name));
    sched::prepare_thread_fpu(t);
    {
        bool irq = p->lock.lock();
        p->threads.push_back(t);
        p->thread_count = 1;
        p->lock.unlock(irq);
    }
    sched::setup_process_kernel_entry(t, init_main, nullptr);
    sched::make_runnable(t);
}

}  // namespace proc

// First return of a new user thread to user mode (from user_thread_trampoline).
extern "C" void user_thread_entry(TrapFrame* f) {
    Thread* t = current_thread();
    if (t->set_child_tid) {
        arch::sti();
        i32 tid = (i32)t->tid;
        copy_to_user(reinterpret_cast<void*>(t->set_child_tid), &tid, 4);
        t->set_child_tid = 0;
        arch::cli();
    }
    user_return_prepare(f);
}
