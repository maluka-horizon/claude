// Runs the guest test programs and prints machine-readable results:
//   TEST <name> PASS|FAIL <detail> <milliseconds>
//   TESTS-SUMMARY passed=N failed=M
// Usage: runner [comma-separated test names | "all"]
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DIR_PATH "/system/tests"
#define TIMEOUT_S 120

// Asks the kernel for a thread dump (shows where a hung test is blocked).
static void sysrq(const char* cmd) {
    int fd = open("/proc/sysrq-trigger", O_WRONLY);
    if (fd < 0) return;
    if (write(fd, cmd, strlen(cmd)) < 0) {
    }
    close(fd);
}

// Waits for `pid` for at most `timeout_s` seconds (SIGCHLD must be blocked).
// Returns 1 and the status when it exited, 0 on timeout.
static int wait_timeout(pid_t pid, int* st, int timeout_s) {
    sigset_t chld;
    sigemptyset(&chld);
    sigaddset(&chld, SIGCHLD);
    struct timespec end;
    clock_gettime(CLOCK_MONOTONIC, &end);
    end.tv_sec += timeout_s;
    for (;;) {
        pid_t r = waitpid(pid, st, WNOHANG);
        if (r == pid) return 1;
        struct timespec now, left;
        clock_gettime(CLOCK_MONOTONIC, &now);
        left.tv_sec = end.tv_sec - now.tv_sec;
        left.tv_nsec = end.tv_nsec - now.tv_nsec;
        if (left.tv_nsec < 0) {
            left.tv_sec--;
            left.tv_nsec += 1000000000L;
        }
        if (left.tv_sec < 0) return 0;
        sigtimedwait(&chld, NULL, &left);
    }
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static int selected(const char* list, const char* name) {
    if (!list || !*list || strcmp(list, "all") == 0 || strcmp(list, "1") == 0) return 1;
    size_t n = strlen(name);
    for (const char* p = list; *p;) {
        const char* e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && strncmp(p, name, n) == 0) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

static int cmp(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

static void print_file(const char* path, const char* prefix, int max_lines) {
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[256];
    for (int i = 0; i < max_lines && fgets(line, sizeof(line), f); i++) printf("%s%s", prefix, line);
    fclose(f);
}

int main(int argc, char** argv) {
    const char* list = argc > 1 ? argv[1] : NULL;
    DIR* d = opendir(DIR_PATH);
    if (!d) {
        printf("runner: cannot open %s\n", DIR_PATH);
        return 2;
    }
    char* names[256];
    int count = 0;
    struct dirent* e;
    while ((e = readdir(d)) && count < 256)
        if (strncmp(e->d_name, "t_", 2) == 0 && selected(list, e->d_name)) names[count++] = strdup(e->d_name);
    closedir(d);
    qsort(names, (size_t)count, sizeof(char*), cmp);

    sigset_t chld, old_mask;
    sigemptyset(&chld);
    sigaddset(&chld, SIGCHLD);
    sigprocmask(SIG_BLOCK, &chld, &old_mask);
    print_file("/proc/version", "INFO version: ", 1);
    printf("INFO tests: %d\n", count);
    fflush(stdout);
    int passed = 0, failed = 0;
    for (int i = 0; i < count; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", DIR_PATH, names[i]);
        printf("RUN %s\n", names[i]);
        fflush(stdout);
        long long t0 = now_ms();
        pid_t pid = fork();
        if (pid == 0) {
            setpgid(0, 0);  // own process group: a timeout kills all of it
            sigprocmask(SIG_SETMASK, &old_mask, NULL);
            char* av[] = {path, NULL};
            execv(path, av);
            printf("  exec failed\n");
            _exit(127);
        }
        setpgid(pid, pid);
        int st = 0, timed_out = 0;
        if (!wait_timeout(pid, &st, TIMEOUT_S)) {
            timed_out = 1;
            printf("  timeout after %d s; kernel thread dump follows\n", TIMEOUT_S);
            fflush(stdout);
            sysrq("t");
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            while (waitpid(pid, &st, 0) < 0) {
            }
        }
        while (waitpid(-pid, NULL, WNOHANG) > 0) {
        }
        long long dt = now_ms() - t0;
        char detail[64];
        int ok = !timed_out && WIFEXITED(st) && WEXITSTATUS(st) == 0;
        if (timed_out) snprintf(detail, sizeof(detail), "timeout");
        else if (WIFEXITED(st)) snprintf(detail, sizeof(detail), "exit=%d", WEXITSTATUS(st));
        else if (WIFSIGNALED(st)) snprintf(detail, sizeof(detail), "signal=%d", WTERMSIG(st));
        else snprintf(detail, sizeof(detail), "status=%d", st);
        printf("TEST %s %s %s %lldms\n", names[i], ok ? "PASS" : "FAIL", detail, dt);
        fflush(stdout);
        if (ok) passed++;
        else failed++;
    }
    // Resource snapshot after the run.
    print_file("/proc/meminfo", "INFO meminfo: ", 3);
    print_file("/proc/loadavg", "INFO loadavg: ", 1);
    print_file("/proc/uptime", "INFO uptime: ", 1);
    printf("TESTS-SUMMARY passed=%d failed=%d\n", passed, failed);
    fflush(stdout);
    return failed ? 1 : 0;
}
