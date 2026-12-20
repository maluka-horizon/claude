// Threads: pthread create/join, mutex and condition variable contention
// across CPUs, thread-local storage, per-thread signals, thread exit
// while other threads run.
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/syscall.h>
#include "t.h"

enum { NTHREADS = 8, ITER = 20000 };

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static long g_counter;
static atomic_long g_atomic;
static __thread int t_local = 5;
static int g_ready, g_go;

static void* adder(void* arg) {
    long id = (long)arg;
    t_local = (int)id;
    pthread_mutex_lock(&g_lock);
    g_ready++;
    pthread_cond_broadcast(&g_cond);
    while (!g_go) pthread_cond_wait(&g_cond, &g_lock);
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < ITER; i++) {
        pthread_mutex_lock(&g_lock);
        g_counter++;
        pthread_mutex_unlock(&g_lock);
        atomic_fetch_add(&g_atomic, 1);
        if (i % 1000 == 0) sched_yield();
    }
    return (void*)(long)(t_local == (int)id ? syscall(SYS_gettid) : -1);
}

static volatile sig_atomic_t g_sig_tid;
static void on_usr2(int s) {
    (void)s;
    g_sig_tid = (sig_atomic_t)syscall(SYS_gettid);
}

static void* sleeper(void* arg) {
    (void)arg;
    sigset_t m;
    sigemptyset(&m);
    pthread_sigmask(SIG_SETMASK, &m, NULL);
    while (!g_sig_tid) usleep(1000);
    return (void*)(long)syscall(SYS_gettid);
}

static void* exiter(void* arg) {
    (void)arg;
    pthread_exit((void*)77);
}

int main(void) {
    SECTION("create/join and contention");
    pthread_t th[NTHREADS];
    for (long i = 0; i < NTHREADS; i++) CHECK(pthread_create(&th[i], NULL, adder, (void*)(i + 100)) == 0);
    pthread_mutex_lock(&g_lock);
    while (g_ready < NTHREADS) pthread_cond_wait(&g_cond, &g_lock);
    g_go = 1;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    long tids[NTHREADS];
    for (int i = 0; i < NTHREADS; i++) {
        void* ret;
        CHECK(pthread_join(th[i], &ret) == 0);
        tids[i] = (long)ret;
        CHECK(tids[i] > 0 && tids[i] != getpid());
    }
    for (int i = 0; i < NTHREADS; i++)
        for (int j = i + 1; j < NTHREADS; j++) CHECK(tids[i] != tids[j]);
    CHECK_EQ(g_counter, (long)NTHREADS * ITER);
    CHECK_EQ(atomic_load(&g_atomic), (long)NTHREADS * ITER);
    CHECK_EQ(t_local, 5);  // main thread's TLS untouched

    SECTION("pthread_exit");
    pthread_t e;
    void* ret = NULL;
    CHECK(pthread_create(&e, NULL, exiter, NULL) == 0);
    CHECK(pthread_join(e, &ret) == 0 && ret == (void*)77);

    SECTION("signal to a specific thread");
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_usr2;
    sigaction(SIGUSR2, &sa, NULL);
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR2);
    pthread_sigmask(SIG_BLOCK, &block, NULL);  // main thread blocks it
    pthread_t s;
    CHECK(pthread_create(&s, NULL, sleeper, NULL) == 0);
    usleep(20000);
    CHECK(pthread_kill(s, SIGUSR2) == 0);
    CHECK(pthread_join(s, &ret) == 0);
    CHECK(g_sig_tid == (long)ret);

    SECTION("process-directed signal reaches an unblocked thread");
    g_sig_tid = 0;
    CHECK(pthread_create(&s, NULL, sleeper, NULL) == 0);
    usleep(20000);
    kill(getpid(), SIGUSR2);
    CHECK(pthread_join(s, &ret) == 0);
    CHECK(g_sig_tid == (long)ret);

    return t_done("t_thread");
}
