// Terminals: pseudo-terminal pairs, canonical and raw line discipline,
// echo, signals from control characters, window size.
#define _GNU_SOURCE
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include "t.h"

static ssize_t read_avail(int fd, char* buf, size_t cap, int timeout_ms) {
    struct pollfd p = {fd, POLLIN, 0};
    if (poll(&p, 1, timeout_ms) != 1) return 0;
    return read(fd, buf, cap);
}

int main(void) {
    SECTION("open pty pair");
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(m >= 0);
    CHECK(grantpt(m) == 0 && unlockpt(m) == 0);
    char* name = ptsname(m);
    CHECK(name && strncmp(name, "/dev/pts/", 9) == 0);
    int s = open(name, O_RDWR | O_NOCTTY);
    CHECK(s >= 0);
    CHECK(isatty(s) && isatty(m));

    SECTION("canonical mode with echo");
    char buf[256];
    CHECK(write(m, "hello\n", 6) == 6);
    ssize_t n = read(s, buf, sizeof(buf));
    CHECK(n == 6 && memcmp(buf, "hello\n", 6) == 0);
    n = read_avail(m, buf, sizeof(buf), 1000);  // echo, with ONLCR
    CHECK(n == 7 && memcmp(buf, "hello\r\n", 7) == 0);
    // Erase character edits the line before it is delivered.
    write(m, "abc\x7f\x7f" "d\n", 7);
    n = read(s, buf, sizeof(buf));
    CHECK(n == 3 && memcmp(buf, "ad\n", 3) == 0);
    read_avail(m, buf, sizeof(buf), 100);

    SECTION("raw mode");
    struct termios t;
    CHECK(tcgetattr(s, &t) == 0);
    cfmakeraw(&t);
    CHECK(tcsetattr(s, TCSANOW, &t) == 0);
    write(m, "x", 1);
    n = read(s, buf, sizeof(buf));
    CHECK(n == 1 && buf[0] == 'x');
    CHECK(read_avail(m, buf, sizeof(buf), 50) == 0);  // no echo
    write(s, "out\n", 4);
    n = read_avail(m, buf, sizeof(buf), 1000);
    CHECK(n == 4 && memcmp(buf, "out\n", 4) == 0);  // no output processing

    SECTION("window size");
    struct winsize ws = {.ws_row = 40, .ws_col = 132};
    CHECK(ioctl(m, TIOCSWINSZ, &ws) == 0);
    memset(&ws, 0, sizeof(ws));
    CHECK(ioctl(s, TIOCGWINSZ, &ws) == 0 && ws.ws_row == 40 && ws.ws_col == 132);

    SECTION("controlling terminal and ^C");
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int cs = open(name, O_RDWR);  // becomes the controlling terminal
        if (cs < 0) _exit(10);
        struct termios ct;
        tcgetattr(cs, &ct);
        ct.c_lflag |= ISIG | ICANON;
        tcsetattr(cs, TCSANOW, &ct);
        if (tcgetpgrp(cs) != getpid()) _exit(11);
        write(cs, "R", 1);
        for (;;) pause();
    }
    n = read_avail(m, buf, 1, 5000);
    CHECK(n == 1 && buf[0] == 'R');
    write(m, "\x03", 1);  // VINTR
    int st;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGINT);

    SECTION("hangup");
    close(s);
    close(m);
    return t_done("t_tty");
}
