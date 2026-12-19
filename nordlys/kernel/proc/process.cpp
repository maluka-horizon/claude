// Process objects, PID allocation and the process table.
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/time.h>

extern "C" void* memset(void*, int, size_t);
extern "C" void* memcpy(void*, const void*, size_t);
extern "C" size_t strlcpy(char*, const char*, size_t);

namespace proc {

Mutex g_tree_lock;
nstd::IntrusiveList<Process, &Process::all_node> g_all;

namespace {

constexpr i32 PID_MAX = 1 << 17;  // 131072 ids shared by processes and threads
Process* g_kernel = nullptr;
Spinlock g_pid_lock("pid");
u64* g_pid_bitmap = nullptr;
i32 g_last_pid = 0;
nstd::HashMap<i32, Process*>* g_pid_map = nullptr;
u32 g_count = 0;

void set_default_rlimits(Process* p) {
    constexpr u64 INF = ~0ull;
    for (auto& r : p->rlimits) r = {INF, INF};
    p->rlimits[3] = {8ull << 20, INF};  // RLIMIT_STACK
    p->rlimits[7] = {1024, 4096};       // RLIMIT_NOFILE
    p->rlimits[6] = {16384, 16384};     // RLIMIT_NPROC
    p->rlimits[4] = {0, INF};           // RLIMIT_CORE
}

}  // namespace

void init() {
    g_pid_bitmap = static_cast<u64*>(kzalloc(PID_MAX / 8));
    KASSERT(g_pid_bitmap);
    g_pid_bitmap[0] = 1;  // pid 0 = kernel
    g_pid_map = new nstd::HashMap<i32, Process*>();
    g_kernel = new Process();
    g_kernel->pid = 0;
    g_kernel->is_kernel = true;
    g_kernel->refs = 1u << 30;
    g_kernel->start_ns = 0;
    strlcpy(g_kernel->comm, "kernel", sizeof(g_kernel->comm));
    set_default_rlimits(g_kernel);
}

Process* kernel_process() { return g_kernel; }

i32 alloc_pid() {
    bool irq = g_pid_lock.lock();
    i32 pid = g_last_pid;
    for (i32 n = 0; n < PID_MAX; n++) {
        pid++;
        if (pid >= PID_MAX) pid = 1;
        u64& w = g_pid_bitmap[pid / 64];
        u64 bit = 1ull << (pid % 64);
        if (!(w & bit)) {
            w |= bit;
            g_last_pid = pid;
            g_pid_lock.unlock(irq);
            return pid;
        }
    }
    g_pid_lock.unlock(irq);
    return -11;  // -EAGAIN
}

void release_pid(i32 pid) {
    if (pid <= 0 || pid >= PID_MAX) return;
    bool irq = g_pid_lock.lock();
    g_pid_bitmap[pid / 64] &= ~(1ull << (pid % 64));
    g_pid_lock.unlock(irq);
}

Process* find(i32 pid) {
    bool irq = g_pid_lock.lock();
    Process** p = g_pid_map->find(pid);
    Process* r = p ? *p : nullptr;
    g_pid_lock.unlock(irq);
    return r;
}

Process* create(Process* parent) {
    Process* p = new Process();
    if (!p) return nullptr;
    i32 pid = alloc_pid();
    if (pid < 0) {
        delete p;
        return nullptr;
    }
    p->pid = pid;
    p->start_ns = time::monotonic_ns();
    if (parent && !parent->is_kernel) {
        p->pgid = parent->pgid;
        p->sid = parent->sid;
        p->cred = parent->cred;
        p->umask_ = parent->umask_;
        p->personality = parent->personality;
        p->personality_flags = parent->personality_flags;
        p->ctty = parent->ctty;
        p->nice = parent->nice;
        for (int i = 0; i < RLIMIT_COUNT; i++) p->rlimits[i] = parent->rlimits[i];
        memcpy(p->comm, parent->comm, sizeof(p->comm));
    } else {
        p->pgid = pid;
        p->sid = pid;
        set_default_rlimits(p);
    }
    bool irq = g_pid_lock.lock();
    bool ok = g_pid_map->insert(pid, p) != nullptr;
    g_pid_lock.unlock(irq);
    if (!ok) {
        release_pid(pid);
        delete p;
        return nullptr;
    }
    MutexGuard g(g_tree_lock);
    p->parent = parent;
    if (parent) parent->children.push_back(p);
    g_all.push_back(p);
    __atomic_add_fetch(&g_count, 1, __ATOMIC_RELAXED);
    return p;
}

void get(Process* p) { __atomic_add_fetch(&p->refs, 1, __ATOMIC_ACQ_REL); }

void put(Process* p) {
    if (__atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL) != 0) return;
    KASSERT(!p->is_kernel);
    release_pid(p->pid);
    delete p;
}

void reap(Process* p) {
    {
        MutexGuard g(g_tree_lock);
        if (p->parent && p->sibling_node.linked()) p->parent->children.remove(p);
        if (p->all_node.linked()) g_all.remove(p);
        p->reaped = true;
    }
    bool irq = g_pid_lock.lock();
    g_pid_map->remove(p->pid);
    g_pid_lock.unlock(irq);
    __atomic_sub_fetch(&g_count, 1, __ATOMIC_RELAXED);
    put(p);
}

u32 count() { return __atomic_load_n(&g_count, __ATOMIC_RELAXED); }

}  // namespace proc

bool current_signal_pending() {
    Thread* t = current_thread();
    if (t->kernel_thread) return false;
    u64 pend = __atomic_load_n(&t->sigpending, __ATOMIC_RELAXED) |
               __atomic_load_n(&t->process->shared_sigpending, __ATOMIC_RELAXED);
    return (pend & ~t->sigmask) != 0;
}
