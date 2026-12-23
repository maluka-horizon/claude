// Processes: fork/exec/wait, many concurrent processes, process groups and
// sessions, signals (handlers, masks, sigsuspend, alarm, SIGCHLD), pipes,
// vfork and exit statuses.
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include "t.h"

static volatile sig_atomic_t g_usr1, g_chld, g_alrm;
static void on_usr1(int s) { (void)s; g_usr1++; }
static void on_chld(int s) { (void)s; g_chld++; }
static void on_alrm(int s) { (void)s; g_alrm++; }

static unsigned long long work(unsigned seed) {
    unsigned long long x = seed;
    for (int i = 0; i < 2000000; i++) x = x * 6364136223846793005ull + 1442695040888963407ull;
    return x;
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "child-exec") == 0) {
        // Exec'd child: report argv/env and exit with a code.
        const char* e = getenv("T_PROC_ENV");
        return (argc == 3 && strcmp(argv[2], "arg") == 0 && e && strcmp(e, "value") == 0) ? 33 : 1;
    }

    SECTION("identity");
    CHECK(getpid() > 1);
    CHECK(getppid() >= 1);
    struct utsname u;
    CHECK(uname(&u) == 0);
#if defined(__x86_64__)
    CHECK(strcmp(u.sysname, "Nordlys") == 0);
#else
    // 32-bit programs always run with the Linux i386 personality (int 0x80).
    CHECK(strcmp(u.sysname, "Linux") == 0);
#endif
    CHECK(strcmp(u.machine, "x86_64") == 0);

    SECTION("fork/wait exit status");
    pid_t pid = fork();
    if (pid == 0) _exit(7);
    int st;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 7);
    pid = fork();
    if (pid == 0) {
        raise(SIGTERM);
        _exit(0);
    }
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);
    CHECK(waitpid(-1, &st, WNOHANG) == -1 && errno == ECHILD);

    SECTION("concurrent processes");
    enum { N = 24 };
    int fds[2];
    CHECK(pipe(fds) == 0);
    pid_t kids[N];
    for (int i = 0; i < N; i++) {
        kids[i] = fork();
        if (kids[i] == 0) {
            close(fds[0]);
            unsigned long long r = work((unsigned)i);
            unsigned long long msg[2] = {(unsigned long long)i, r};
            if (write(fds[1], msg, sizeof(msg)) != sizeof(msg)) _exit(2);
            _exit(0);
        }
    }
    close(fds[1]);
    int seen = 0, correct = 0;
    unsigned long long msg[2];
    while (read(fds[0], msg, sizeof(msg)) == sizeof(msg)) {
        seen++;
        if (msg[0] < N && msg[1] == work((unsigned)msg[0])) correct++;
    }
    close(fds[0]);
    int exited = 0;
    for (int i = 0; i < N; i++)
        if (waitpid(kids[i], &st, 0) == kids[i] && WIFEXITED(st) && WEXITSTATUS(st) == 0) exited++;
    CHECK_EQ(seen, N);
    CHECK_EQ(correct, N);
    CHECK_EQ(exited, N);

    SECTION("execve");
    pid = fork();
    if (pid == 0) {
        char* av[] = {argv[0], "child-exec", "arg", NULL};
        char* ev[] = {"T_PROC_ENV=value", NULL};
        execve("/proc/self/exe", av, ev);
        _exit(99);
    }
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 33);
    pid = fork();
    if (pid == 0) {
        char* av[] = {"nonexistent", NULL};
        execve("/nonexistent/program", av, NULL);
        _exit(errno == ENOENT ? 5 : 6);
    }
    CHECK(waitpid(pid, &st, 0) == pid && WEXITSTATUS(st) == 5);

    SECTION("vfork");
    volatile int touched = 0;
    pid = vfork();
    if (pid == 0) {
        touched = 1;  // shares memory with the parent until _exit
        _exit(3);
    }
    CHECK(touched == 1);
    CHECK(waitpid(pid, &st, 0) == pid && WEXITSTATUS(st) == 3);

    SECTION("signals");
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_usr1;
    CHECK(sigaction(SIGUSR1, &sa, NULL) == 0);
    CHECK(kill(getpid(), SIGUSR1) == 0);
    CHECK_EQ(g_usr1, 1);
    sigset_t block, old, pending;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    CHECK(sigprocmask(SIG_BLOCK, &block, &old) == 0);
    kill(getpid(), SIGUSR1);
    CHECK_EQ(g_usr1, 1);  // blocked
    CHECK(sigpending(&pending) == 0 && sigismember(&pending, SIGUSR1));
    CHECK(sigprocmask(SIG_SETMASK, &old, NULL) == 0);
    CHECK_EQ(g_usr1, 2);  // delivered on unblock
    // sigsuspend wakes up for a signal from a child.
    sigprocmask(SIG_BLOCK, &block, &old);
    pid = fork();
    if (pid == 0) {
        kill(getppid(), SIGUSR1);
        _exit(0);
    }
    sigset_t wait_mask = old;
    sigdelset(&wait_mask, SIGUSR1);
    while (g_usr1 < 3) sigsuspend(&wait_mask);
    CHECK_EQ(g_usr1, 3);
    sigprocmask(SIG_SETMASK, &old, NULL);
    waitpid(pid, &st, 0);
    // SIGCHLD handler.
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_chld;
    sigaction(SIGCHLD, &sa, NULL);
    pid = fork();
    if (pid == 0) _exit(0);
    waitpid(pid, &st, 0);
    CHECK(g_chld >= 1);
    signal(SIGCHLD, SIG_DFL);
    // alarm interrupts a blocking read with EINTR when SA_RESTART is off.
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_alrm;
    sigaction(SIGALRM, &sa, NULL);
    int p2[2];
    pipe(p2);
    alarm(1);
    char c;
    errno = 0;
    ssize_t n = read(p2[0], &c, 1);
    CHECK(n == -1 && errno == EINTR);
    CHECK_EQ(g_alrm, 1);
    // ... and is restarted with SA_RESTART.
    sa.sa_flags = SA_RESTART;
    sigaction(SIGALRM, &sa, NULL);
    pid = fork();
    if (pid == 0) {
        sleep(2);
        write(p2[1], "z", 1);
        _exit(0);
    }
    alarm(1);
    n = read(p2[0], &c, 1);
    CHECK(n == 1 && c == 'z');
    CHECK_EQ(g_alrm, 2);
    waitpid(pid, &st, 0);
    close(p2[0]);
    close(p2[1]);
    // Default action of SIGPIPE.
    pipe(p2);
    pid = fork();
    if (pid == 0) {
        close(p2[0]);
        write(p2[1], "x", 1);
        _exit(0);
    }
    close(p2[0]);
    close(p2[1]);
    waitpid(pid, &st, 0);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGPIPE);
    // A process killed while stopped.
    pid = fork();
    if (pid == 0) {
        for (;;) pause();
    }
    CHECK(kill(pid, SIGSTOP) == 0);
    CHECK(waitpid(pid, &st, WUNTRACED) == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP);
    CHECK(kill(pid, SIGCONT) == 0);
    CHECK(waitpid(pid, &st, WCONTINUED) == pid && WIFCONTINUED(st));
    CHECK(kill(pid, SIGKILL) == 0);
    CHECK(waitpid(pid, &st, 0) == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);

    SECTION("process groups and sessions");
    pid = fork();
    if (pid == 0) {
        if (setsid() != getpid()) _exit(1);
        if (getsid(0) != getpid() || getpgrp() != getpid()) _exit(2);
        if (setpgid(0, 0) != -1) _exit(3);  // a session leader cannot change its group
        _exit(0);
    }
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        for (;;) pause();
    }
    setpgid(pid, pid);
    CHECK(getpgid(pid) == pid);
    CHECK(kill(-pid, SIGTERM) == 0);
    CHECK(waitpid(pid, &st, 0) == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);

    SECTION("resource limits and usage");
    struct rlimit rl;
    CHECK(getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur >= 256);
    struct rusage ru;
    CHECK(getrusage(RUSAGE_SELF, &ru) == 0);
    CHECK(ru.ru_utime.tv_sec > 0 || ru.ru_utime.tv_usec > 0);

    return t_done("t_proc");
}
