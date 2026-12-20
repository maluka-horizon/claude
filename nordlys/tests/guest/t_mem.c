// Memory management: brk/malloc, anonymous and file mappings, protection
// faults, copy-on-write isolation after fork, shared mappings, mremap,
// stack growth.
#define _GNU_SOURCE
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include "t.h"

static sigjmp_buf g_jmp;
static volatile sig_atomic_t g_sig;
static volatile void* g_addr;

static void on_fault(int s, siginfo_t* si, void* uc) {
    (void)uc;
    g_sig = s;
    g_addr = si->si_addr;
    siglongjmp(g_jmp, 1);
}

// Returns the signal raised by writing (write=1) or reading `p`, 0 if none.
static int probe(volatile char* p, int write) {
    g_sig = 0;
    if (sigsetjmp(g_jmp, 1) == 0) {
        if (write) *p = 1;
        else (void)*p;
    }
    return g_sig;
}

static int recurse(int depth) {
    volatile char buf[1024];
    buf[0] = (char)depth;
    if (depth == 0) return buf[0];
    return recurse(depth - 1) + buf[0];
}

#if defined(__x86_64__)
// Returns from the handler to a non-canonical RIP. The IRETQ back to user
// mode then faults inside the kernel on real hardware; the kernel must turn
// that into SIGSEGV for this process instead of crashing.
static void on_usr1_bad_rip(int s, siginfo_t* si, void* ctx) {
    (void)s;
    (void)si;
    ucontext_t* uc = ctx;
    uc->uc_mcontext.gregs[REG_RIP] = (greg_t)0x8000000000001000ull;
}
#endif

int main(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);

    SECTION("brk/malloc");
    // musl's sbrk() refuses to move the break; use the system call.
    uintptr_t b0 = (uintptr_t)syscall(SYS_brk, 0);
    CHECK(b0 != 0);
    CHECK((uintptr_t)syscall(SYS_brk, b0 + 65536) == b0 + 65536);
    memset((void*)b0, 0xab, 65536);
    CHECK(((unsigned char*)b0)[65535] == 0xab);
    CHECK((uintptr_t)syscall(SYS_brk, b0) == b0);
    CHECK_EQ(probe((volatile char*)b0 + 8192, 0), SIGSEGV);  // released
    for (int round = 0; round < 3; round++) {
        size_t total = 0;
        char* blocks[256];
        for (int i = 0; i < 256; i++) {
            size_t sz = (size_t)(i * 997 % 65536) + 1;
            blocks[i] = malloc(sz);
            if (!blocks[i]) break;
            memset(blocks[i], i, sz);
            total += sz;
        }
        int ok = 1;
        for (int i = 0; i < 256; i++) {
            size_t sz = (size_t)(i * 997 % 65536) + 1;
            if (blocks[i][0] != (char)i || blocks[i][sz - 1] != (char)i) ok = 0;
            free(blocks[i]);
        }
        CHECK(ok);
        CHECK(total > 1000000);
    }
    char* big = malloc(64 << 20);  // 64 MiB, demand paged
    CHECK(big != NULL);
    if (big) {
        for (size_t i = 0; i < (64u << 20); i += 4096) big[i] = (char)i;
        int ok = 1;
        for (size_t i = 0; i < (64u << 20); i += 4096)
            if (big[i] != (char)i) ok = 0;
        CHECK(ok);
        free(big);
    }

    SECTION("mmap/munmap/mprotect");
    char* m = mmap(NULL, 16 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(m != MAP_FAILED);
    int zero = 1;
    for (int i = 0; i < 16 * 4096; i++)
        if (m[i]) zero = 0;
    CHECK(zero);  // anonymous memory starts zeroed
    m[0] = 'x';
    CHECK(mprotect(m, 4096, PROT_READ) == 0);
    CHECK(probe(m, 0) == 0);
    CHECK_EQ(probe(m, 1), SIGSEGV);
    CHECK(g_addr == m);
    CHECK(m[0] == 'x');
    CHECK(mprotect(m, 4096, PROT_NONE) == 0);
    CHECK_EQ(probe(m, 0), SIGSEGV);
    CHECK(mprotect(m, 4096, PROT_READ | PROT_WRITE) == 0);
    CHECK(probe(m, 1) == 0);
    CHECK(munmap(m + 4096, 4096) == 0);  // hole in the middle
    CHECK_EQ(probe(m + 4096, 0), SIGSEGV);
    CHECK(probe(m + 8192, 1) == 0);
    CHECK(munmap(m, 16 * 4096) == 0);
    CHECK_EQ(probe(m, 0), SIGSEGV);
    // MAP_FIXED over an existing mapping replaces it.
    char* f = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    f[0] = 7;
    char* f2 = mmap(f, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    CHECK(f2 == f);
    CHECK(f[0] == 0);
    munmap(f, 8192);
    // Invalid arguments.
    errno = 0;
    CHECK(mmap(NULL, 0, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED && errno == EINVAL);
    CHECK(munmap((void*)0x1001, 4096) == -1 && errno == EINVAL);
#if defined(__x86_64__)
    // Kernel memory is not accessible.
    CHECK_EQ(probe((volatile char*)0xffffffff80000000ull, 0), SIGSEGV);
    CHECK_EQ(probe((volatile char*)0, 0), SIGSEGV);
    // System calls report EFAULT instead of crashing on bad pointers.
    CHECK(write(1, (void*)0xffff800000000000ull, 10) == -1 && errno == EFAULT);
    // A bad user frame installed by sigreturn kills only the process.
    pid_t bad = fork();
    if (bad == 0) {
        struct sigaction ba;
        memset(&ba, 0, sizeof(ba));
        ba.sa_sigaction = on_usr1_bad_rip;
        ba.sa_flags = SA_SIGINFO;
        sigaction(SIGUSR1, &ba, NULL);
        signal(SIGSEGV, SIG_DFL);
        raise(SIGUSR1);
        _exit(0);  // not reached
    }
    int bst = 0;
    CHECK(waitpid(bad, &bst, 0) == bad);
    CHECK(WIFSIGNALED(bst) && WTERMSIG(bst) == SIGSEGV);
#else
    // i386: the top page of the 4 GiB address space is never mapped.
    CHECK_EQ(probe((volatile char*)0xfffff000u, 0), SIGSEGV);
    CHECK_EQ(probe((volatile char*)0, 0), SIGSEGV);
    CHECK(write(1, (void*)0xfffff000u, 10) == -1 && errno == EFAULT);
#endif
    int pp[2];
    CHECK(pipe(pp) == 0);
    CHECK(write(pp[1], "data", 4) == 4);
    CHECK(read(pp[0], (void*)8, 4) == -1 && errno == EFAULT);
    close(pp[0]);
    close(pp[1]);

    SECTION("mremap");
    char* r = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    strcpy(r, "remap");
    char* r2 = mremap(r, 4096, 16 * 4096, MREMAP_MAYMOVE);
    CHECK(r2 != MAP_FAILED);
    CHECK(strcmp(r2, "remap") == 0);
    r2[15 * 4096] = 1;
    munmap(r2, 16 * 4096);

    SECTION("file mappings");
    int fd = open("/tmp/t_mem.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK(ftruncate(fd, 3 * 4096) == 0);
    char* fm = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(fm != MAP_FAILED);
    strcpy(fm + 4096, "shared-file");
    CHECK(msync(fm, 3 * 4096, MS_SYNC) == 0);
    char buf[32] = {0};
    CHECK(pread(fd, buf, 11, 4096) == 11);
    CHECK(strcmp(buf, "shared-file") == 0);
    CHECK(pwrite(fd, "XY", 2, 0) == 2);
    CHECK(fm[0] == 'X' && fm[1] == 'Y');
    char* pm = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 4096);
    CHECK(pm != MAP_FAILED);
    pm[0] = 'S';  // private copy: file unchanged
    CHECK(pread(fd, buf, 1, 4096) == 1 && buf[0] == 's');
    munmap(pm, 4096);
    munmap(fm, 3 * 4096);
    close(fd);
    unlink("/tmp/t_mem.dat");

    SECTION("fork isolation (copy-on-write)");
    volatile int* shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(shared != MAP_FAILED);
    char* priv = malloc(1 << 20);
    memset(priv, 'p', 1 << 20);
    *shared = 0;
    pid_t pid = fork();
    if (pid == 0) {
        memset(priv, 'c', 1 << 20);  // must not affect the parent
        *shared = 42;                // must be visible to the parent
        _exit(priv[12345] == 'c' ? 0 : 1);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(priv[12345] == 'p' && priv[(1 << 20) - 1] == 'p');
    CHECK_EQ(*shared, 42);
    free(priv);

    SECTION("stack growth");
    CHECK(recurse(4000) != 12345);  // ~4 MiB of stack

    return t_done("t_mem");
}
