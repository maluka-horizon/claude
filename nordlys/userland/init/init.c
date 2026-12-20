// Nordlys init (pid 1).
//
//  - runs /etc/rc.boot (if present) with /bin/sh
//  - test mode (kernel command line "nordlys.test" or "nordlys.test=<list>"):
//    runs /system/tests/runner, then powers the machine off
//  - otherwise starts a login shell on /dev/tty1 and respawns it
//  - reaps orphaned processes
//  - shuts down on SIGUSR1 (halt), SIGUSR2 (power off) and SIGTERM (reboot),
//    the signals BusyBox' halt/poweroff/reboot send to pid 1
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char g_cmdline[4096];
static volatile sig_atomic_t g_shutdown;  // signal that requested a shutdown

static void on_shutdown_signal(int sig) { g_shutdown = sig; }

static void read_cmdline(void) {
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, g_cmdline, sizeof(g_cmdline) - 1);
    if (n > 0) g_cmdline[n] = 0;
    close(fd);
    for (char* p = g_cmdline; *p; p++)
        if (*p == '\n') *p = 0;
}

// Returns the value of key=value on the command line, "" for a bare key, or NULL.
static const char* cmdline_value(const char* key, char* buf, size_t cap) {
    size_t kl = strlen(key);
    for (char* p = g_cmdline; *p;) {
        while (*p == ' ') p++;
        char* end = p;
        while (*end && *end != ' ') end++;
        if ((size_t)(end - p) >= kl && strncmp(p, key, kl) == 0 && (p[kl] == '=' || p + kl == end)) {
            if (p + kl == end) {
                buf[0] = 0;
                return buf;
            }
            size_t vl = (size_t)(end - (p + kl + 1));
            if (vl >= cap) vl = cap - 1;
            memcpy(buf, p + kl + 1, vl);
            buf[vl] = 0;
            return buf;
        }
        p = end;
    }
    return NULL;
}

static void set_hostname(void) {
    char name[65] = "nordlys";
    int fd = open("/etc/hostname", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = read(fd, name, sizeof(name) - 1);
        if (n > 0) {
            name[n] = 0;
            char* nl = strchr(name, '\n');
            if (nl) *nl = 0;
        }
        close(fd);
    }
    sethostname(name, strlen(name));
}

static void shutdown_now(void);

// Waits for `pid`, reaping any other children (orphans) on the way.
static int wait_for(pid_t pid) {
    for (;;) {
        if (g_shutdown) shutdown_now();
        int st;
        pid_t w = waitpid(-1, &st, 0);
        if (w == pid) return st;
        if (w < 0 && errno == ECHILD) return -1;
    }
}

static pid_t spawn(const char* path, char* const argv[], const char* tty) {
    pid_t pid = fork();
    if (pid != 0) return pid;
    // Child: default signal dispositions (ignored ones would be inherited
    // across exec), empty mask, own session with the terminal as controlling tty.
    for (int s = 1; s < NSIG; s++)
        if (s != SIGKILL && s != SIGSTOP) signal(s, SIG_DFL);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    setsid();
    if (tty) {
        int fd = open(tty, O_RDWR);
        if (fd >= 0) {
            ioctl(fd, TIOCSCTTY, 1);
            dup2(fd, 0);
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
    }
    execv(path, argv);
    fprintf(stderr, "init: cannot run %s: %s\n", path, strerror(errno));
    _exit(127);
}

static void run_rc(void) {
    if (access("/etc/rc.boot", R_OK) != 0 || access("/bin/sh", X_OK) != 0) return;
    char* argv[] = {"/bin/sh", "/etc/rc.boot", NULL};
    pid_t pid = spawn("/bin/sh", argv, NULL);
    if (pid > 0) wait_for(pid);
}

static void power_off(void) {
    sync();
    reboot(RB_POWER_OFF);
    for (;;) pause();
}

// Orderly shutdown: TERM, then KILL, everything else; sync; halt/power off/reboot.
static void shutdown_now(void) {
    int sig = g_shutdown;
    printf("\nNordlys init: %s\n", sig == SIGTERM ? "restarting" : sig == SIGUSR1 ? "halting" : "powering off");
    fflush(stdout);
    kill(-1, SIGTERM);
    kill(-1, SIGCONT);
    for (int i = 0; i < 20; i++) {  // up to 2 s for clean exits
        while (waitpid(-1, NULL, WNOHANG) > 0) {
        }
        if (kill(-1, 0) < 0 && errno == ESRCH) break;
        usleep(100000);
    }
    kill(-1, SIGKILL);
    while (waitpid(-1, NULL, WNOHANG) > 0) {
    }
    sync();
    reboot(sig == SIGTERM ? RB_AUTOBOOT : sig == SIGUSR1 ? RB_HALT_SYSTEM : RB_POWER_OFF);
    for (;;) pause();
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    setenv("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin", 1);
    setenv("HOME", "/root", 1);
    setenv("TERM", "linux", 0);
    umask(022);
    // init ignores the signals that would otherwise kill it; the shutdown
    // signals interrupt its waits (no SA_RESTART).
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_shutdown_signal;
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGINT, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    read_cmdline();
    set_hostname();
    printf("Nordlys init: system ready\n");
    run_rc();

    char val[512];
    if (cmdline_value("nordlys.test", val, sizeof(val))) {
        char* targv[3] = {"/system/tests/runner", val[0] ? val : NULL, NULL};
        pid_t pid = spawn(targv[0], targv, NULL);
        int st = pid > 0 ? wait_for(pid) : -1;
        printf("NORDLYS-TESTS-DONE status=%d\n", st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1);
        fflush(stdout);
        if (!cmdline_value("nordlys.keep", val, sizeof(val))) power_off();
    }

    const char* tty = access("/dev/tty1", F_OK) == 0 ? "/dev/tty1" : "/dev/console";
    for (;;) {
        char* sargv[] = {"-sh", NULL};
        time_t start = time(NULL);
        pid_t pid = spawn("/bin/sh", sargv, tty);
        if (pid < 0) {
            sleep(5);
            continue;
        }
        wait_for(pid);
        if (g_shutdown) shutdown_now();
        // Avoid a tight respawn loop if the shell cannot start.
        if (time(NULL) - start < 2) sleep(2);
    }
}
