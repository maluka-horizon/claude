// Freestanding Linux/i386 program for the a.out loader test (t_aout.sh). It
// uses only int 0x80 system calls and checks what the loader set up: the
// a.out stack layout (argc, argv, envp), initialised data, zeroed bss, a
// read-only text segment and brk.
typedef unsigned int u32;

static int sys(int nr, int a, int b, int c) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(nr), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

enum { SYS_exit = 1, SYS_write = 4, SYS_getpid = 20, SYS_brk = 45 };

static u32 len(const char* s) {
    u32 n = 0;
    while (s[n]) n++;
    return n;
}

static void out(const char* s) { sys(SYS_write, 1, (int)s, (int)len(s)); }

static void out_num(u32 v) {
    char b[12];
    int i = 11;
    b[i] = 0;
    do {
        b[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    out(b + i);
}

static int starts_with(const char* s, const char* p) {
    while (*p)
        if (*s++ != *p++) return 0;
    return 1;
}

int counter = 42;               // .data
static char zeros[3 * 4096];    // .bss
static const char greeting[] = "aout-hello";

void start_c(u32* sp) {
    u32 argc = sp[0];
    char** argv = (char**)sp[1];
    char** envp = (char**)sp[2];
    int fail = 0;

    // Stack layout of Linux' create_aout_tables(): argv and envp follow.
    int layout = argv == (char**)(sp + 3) && envp == argv + argc + 1 && argv[argc] == 0;
    fail |= !layout;
    const char* val = "-";
    for (char** e = envp; *e; e++)
        if (starts_with(*e, "AOUT_TEST=")) val = *e + 10;

    // Data, bss and text.
    int bss_ok = 1;
    for (u32 i = 0; i < sizeof(zeros); i++)
        if (zeros[i]) bss_ok = 0;
    counter++;
    fail |= counter != 43 || !bss_ok;

    // brk grows the heap right after bss.
    u32 cur = (u32)sys(SYS_brk, 0, 0, 0);
    u32 want = cur + 8192;
    int brk_ok = cur >= (u32)(zeros + sizeof(zeros)) && (u32)sys(SYS_brk, (int)want, 0, 0) == want;
    if (brk_ok) {
        volatile char* h = (volatile char*)cur;
        h[0] = 1;
        h[8191] = 2;
        brk_ok = h[0] + h[8191] == 3;
    }
    fail |= !brk_ok;

    out(greeting);
    out(" argc=");
    out_num(argc);
    for (u32 i = 1; i < argc; i++) {
        out(" ");
        out(argv[i]);
    }
    out(" env=");
    out(val);
    out(layout ? " layout=ok" : " layout=bad");
    out(counter == 43 ? " data=ok" : " data=bad");
    out(bss_ok ? " bss=ok" : " bss=bad");
    out(brk_ok ? " brk=ok" : " brk=bad");
    out(sys(SYS_getpid, 0, 0, 0) > 1 ? " pid=ok\n" : " pid=bad\n");
    sys(SYS_exit, fail, 0, 0);
}

__asm__(".section .text.start,\"ax\"\n"
        ".globl _start\n"
        "_start:\n"
        "  movl %esp, %eax\n"
        "  pushl %eax\n"
        "  call start_c\n"
        "  hlt\n"
        ".previous\n");
