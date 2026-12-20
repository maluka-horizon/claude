// Time and multiplexing: clocks, sleeps, poll/select/epoll timeouts and
// readiness, eventfd, timerfd, signalfd.
#define _GNU_SOURCE
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/signalfd.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include "t.h"

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

int main(void) {
    SECTION("clocks");
    struct timespec a, b;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &a) == 0);
    CHECK(clock_gettime(CLOCK_MONOTONIC, &b) == 0);
    CHECK(b.tv_sec > a.tv_sec || (b.tv_sec == a.tv_sec && b.tv_nsec >= a.tv_nsec));
    CHECK(clock_gettime(CLOCK_REALTIME, &a) == 0 && a.tv_sec > 1600000000);  // RTC-based wall clock
    struct timeval tv;
    CHECK(gettimeofday(&tv, NULL) == 0 && tv.tv_sec > 1600000000);
    CHECK(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &a) == 0);
    CHECK(clock_getres(CLOCK_MONOTONIC, &a) == 0 && a.tv_nsec > 0);
    CHECK(clock_gettime(12345, &a) == -1 && errno == EINVAL);

    SECTION("sleep");
    long long t0 = now_ms();
    struct timespec req = {0, 50 * 1000000};
    CHECK(nanosleep(&req, NULL) == 0);
    long long dt = now_ms() - t0;
    CHECK(dt >= 50 && dt < 1000);
    t0 = now_ms();
    usleep(30000);
    dt = now_ms() - t0;
    CHECK(dt >= 30 && dt < 1000);

    SECTION("poll/select timeouts and readiness");
    int p[2];
    pipe(p);
    struct pollfd pfd = {p[0], POLLIN, 0};
    t0 = now_ms();
    CHECK(poll(&pfd, 1, 40) == 0);
    dt = now_ms() - t0;
    CHECK(dt >= 40 && dt < 1000);
    write(p[1], "x", 1);
    CHECK(poll(&pfd, 1, -1) == 1 && (pfd.revents & POLLIN));
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(p[0], &rs);
    struct timeval to = {0, 0};
    CHECK(select(p[0] + 1, &rs, NULL, NULL, &to) == 1 && FD_ISSET(p[0], &rs));
    char c;
    read(p[0], &c, 1);
    FD_ZERO(&rs);
    FD_SET(p[0], &rs);
    to.tv_usec = 30000;
    t0 = now_ms();
    CHECK(select(p[0] + 1, &rs, NULL, NULL, &to) == 0);
    CHECK(now_ms() - t0 >= 30);
    // Wake-up from another process.
    pid_t pid = fork();
    if (pid == 0) {
        usleep(50000);
        write(p[1], "y", 1);
        _exit(0);
    }
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 5000) == 1 && (pfd.revents & POLLIN));
    read(p[0], &c, 1);
    CHECK(c == 'y');
    int st;
    waitpid(pid, &st, 0);
    close(p[1]);
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLHUP));
    close(p[0]);

    SECTION("epoll");
    int ep = epoll_create1(EPOLL_CLOEXEC);
    CHECK(ep >= 0);
    pipe(p);
    struct epoll_event ev = {.events = EPOLLIN, .data.u64 = 0x1234};
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev) == 0);
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev) == -1 && errno == EEXIST);
    struct epoll_event out[4];
    CHECK(epoll_wait(ep, out, 4, 10) == 0);
    write(p[1], "ab", 2);
    CHECK(epoll_wait(ep, out, 4, 1000) == 1 && out[0].data.u64 == 0x1234 && (out[0].events & EPOLLIN));
    CHECK(epoll_wait(ep, out, 4, 0) == 1);  // level triggered: still readable
    ev.events = EPOLLIN | EPOLLET;
    CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev) == 0);
    CHECK(epoll_wait(ep, out, 4, 0) == 1);  // first report after MOD
    CHECK(epoll_wait(ep, out, 4, 0) == 0);  // edge already reported
    write(p[1], "c", 1);
    CHECK(epoll_wait(ep, out, 4, 0) == 1);  // new data is a new edge
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, p[0], NULL) == 0);
    CHECK(epoll_wait(ep, out, 4, 0) == 0);
    close(p[0]);
    close(p[1]);

    SECTION("eventfd");
    int efd = eventfd(0, EFD_NONBLOCK);
    uint64_t v = 0;
    CHECK(read(efd, &v, 8) == -1 && errno == EAGAIN);
    v = 3;
    CHECK(write(efd, &v, 8) == 8);
    v = 4;
    CHECK(write(efd, &v, 8) == 8);
    CHECK(read(efd, &v, 8) == 8 && v == 7);
    close(efd);

    SECTION("timerfd");
    int tfd = timerfd_create(CLOCK_MONOTONIC, 0);
    CHECK(tfd >= 0);
    struct itimerspec its = {{0, 20 * 1000000}, {0, 20 * 1000000}};
    t0 = now_ms();
    CHECK(timerfd_settime(tfd, 0, &its, NULL) == 0);
    uint64_t exp = 0, total = 0;
    while (total < 3) {
        CHECK(read(tfd, &exp, 8) == 8);
        total += exp;
    }
    dt = now_ms() - t0;
    CHECK(dt >= 55 && dt < 2000);
    struct itimerspec cur;
    CHECK(timerfd_gettime(tfd, &cur) == 0 && cur.it_interval.tv_nsec == 20 * 1000000);
    close(tfd);

    SECTION("signalfd");
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    sigprocmask(SIG_BLOCK, &m, NULL);
    int sfd = signalfd(-1, &m, 0);
    CHECK(sfd >= 0);
    kill(getpid(), SIGUSR1);
    struct signalfd_siginfo si;
    CHECK(read(sfd, &si, sizeof(si)) == sizeof(si) && si.ssi_signo == SIGUSR1 && (pid_t)si.ssi_pid == getpid());
    close(sfd);

    SECTION("interval timer");
    struct itimerval itv = {{0, 10000}, {0, 10000}};
    sigset_t am;
    sigemptyset(&am);
    sigaddset(&am, SIGALRM);
    sigprocmask(SIG_BLOCK, &am, NULL);
    CHECK(setitimer(ITIMER_REAL, &itv, NULL) == 0);
    int got = 0;
    for (int i = 0; i < 3; i++) {
        int s;
        if (sigwait(&am, &s) == 0 && s == SIGALRM) got++;
    }
    CHECK_EQ(got, 3);
    memset(&itv, 0, sizeof(itv));
    setitimer(ITIMER_REAL, &itv, NULL);

    return t_done("t_time");
}
