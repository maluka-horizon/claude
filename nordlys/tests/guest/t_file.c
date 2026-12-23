// Files and directories on tmpfs, descriptors, /proc and /dev.
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include "t.h"

static int count_entries(const char* path, const char* want, int* found) {
    DIR* d = opendir(path);
    if (!d) return -1;
    int n = 0;
    struct dirent* e;
    *found = 0;
    while ((e = readdir(d))) {
        n++;
        if (want && strcmp(e->d_name, want) == 0) *found = 1;
    }
    closedir(d);
    return n;
}

int main(void) {
    char buf[8192];
    const char* dir = "/tmp/t_file";
    SECTION("create/write/read");
    CHECK(mkdir(dir, 0755) == 0);
    CHECK(mkdir(dir, 0755) == -1 && errno == EEXIST);
    CHECK(chdir(dir) == 0);
    CHECK(getcwd(buf, sizeof(buf)) && strcmp(buf, dir) == 0);
    int fd = open("a.txt", O_RDWR | O_CREAT | O_EXCL, 0640);
    CHECK(fd >= 0);
    CHECK(open("a.txt", O_RDWR | O_CREAT | O_EXCL, 0640) == -1 && errno == EEXIST);
    const char* text = "Nordlys over fjellet\n";
    CHECK_EQ(write(fd, text, strlen(text)), (long)strlen(text));
    CHECK_EQ(lseek(fd, 0, SEEK_CUR), (long)strlen(text));
    CHECK_EQ(lseek(fd, 0, SEEK_SET), 0);
    memset(buf, 0, sizeof(buf));
    CHECK_EQ(read(fd, buf, sizeof(buf)), (long)strlen(text));
    CHECK(strcmp(buf, text) == 0);
    CHECK_EQ(read(fd, buf, sizeof(buf)), 0);  // EOF
    // Large file spanning many pages, with a hole.
    for (int i = 0; i < 64; i++) {
        memset(buf, 'a' + i % 26, sizeof(buf));
        CHECK_EQ(pwrite(fd, buf, sizeof(buf), (off_t)i * 8192 + 100000), 8192);
    }
    struct stat st;
    CHECK(fstat(fd, &st) == 0);
    CHECK_EQ(st.st_size, 100000 + 64 * 8192);
    CHECK(S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0640);
    CHECK(pread(fd, buf, 10, 50000) == 10 && buf[0] == 0 && buf[9] == 0);  // hole reads as zeros
    CHECK(pread(fd, buf, 1, 100000 + 63 * 8192) == 1 && buf[0] == 'a' + 63 % 26);
    CHECK(ftruncate(fd, 10) == 0);
    CHECK(fstat(fd, &st) == 0 && st.st_size == 10);
    close(fd);
    // O_APPEND
    fd = open("a.txt", O_WRONLY | O_APPEND);
    CHECK(fd >= 0);
    lseek(fd, 0, SEEK_SET);
    write(fd, "END", 3);
    close(fd);
    fd = open("a.txt", O_RDONLY);
    CHECK_EQ(read(fd, buf, sizeof(buf)), 13);
    CHECK(memcmp(buf + 10, "END", 3) == 0);
    close(fd);

    SECTION("descriptors");
    fd = open("a.txt", O_RDONLY);
    int d2 = dup(fd);
    CHECK(d2 > fd);
    CHECK(dup2(fd, 40) == 40);
    CHECK(fcntl(40, F_GETFD) == 0);
    CHECK(fcntl(40, F_SETFD, FD_CLOEXEC) == 0 && fcntl(40, F_GETFD) == FD_CLOEXEC);
    CHECK(fcntl(fd, F_DUPFD, 50) >= 50);
    lseek(fd, 5, SEEK_SET);
    CHECK_EQ(lseek(d2, 0, SEEK_CUR), 5);  // shared offset
    CHECK(close(40) == 0);
    CHECK(close(40) == -1 && errno == EBADF);
    CHECK(read(1000, buf, 1) == -1 && errno == EBADF);
    int fl = fcntl(fd, F_GETFL);
    CHECK((fl & O_ACCMODE) == O_RDONLY);
    CHECK(write(fd, "x", 1) == -1 && errno == EBADF);
    close(fd);
    close(d2);

    SECTION("directories and names");
    CHECK(mkdir("sub", 0700) == 0);
    CHECK(rename("a.txt", "sub/b.txt") == 0);
    CHECK(access("a.txt", F_OK) == -1 && errno == ENOENT);
    CHECK(access("sub/b.txt", R_OK) == 0);
    CHECK(link("sub/b.txt", "hard") == 0);
    CHECK(stat("hard", &st) == 0 && st.st_nlink == 2);
    CHECK(symlink("sub/b.txt", "soft") == 0);
    CHECK(lstat("soft", &st) == 0 && S_ISLNK(st.st_mode));
    CHECK(stat("soft", &st) == 0 && S_ISREG(st.st_mode));
    ssize_t n = readlink("soft", buf, sizeof(buf));
    CHECK(n == 9 && memcmp(buf, "sub/b.txt", 9) == 0);
    int found;
    CHECK_EQ(count_entries(".", "soft", &found), 5);  // . .. sub hard soft
    CHECK(found);
    CHECK(rmdir("sub") == -1 && errno == ENOTEMPTY);
    CHECK(unlink("sub/b.txt") == 0);
    CHECK(stat("hard", &st) == 0 && st.st_nlink == 1);
    CHECK(stat("soft", &st) == -1 && errno == ENOENT);  // dangling
    CHECK(rmdir("sub") == 0);
    CHECK(chmod("hard", 0600) == 0 && stat("hard", &st) == 0 && (st.st_mode & 0777) == 0600);
    // Unlinked files stay readable while open.
    fd = open("hard", O_RDONLY);
    CHECK(unlink("hard") == 0);
    CHECK(read(fd, buf, 4) == 4);
    close(fd);
    unlink("soft");
    CHECK(chdir("/") == 0);
    CHECK(rmdir(dir) == 0);

    SECTION("/proc and /dev");
    fd = open("/proc/self/status", O_RDONLY);
    CHECK(fd >= 0);
    n = read(fd, buf, sizeof(buf) - 1);
    CHECK(n > 0);
    buf[n > 0 ? n : 0] = 0;
    char want[64];
    snprintf(want, sizeof(want), "Pid:\t%d\n", getpid());
    CHECK(strstr(buf, want) != NULL);
    close(fd);
    n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    CHECK(n > 0 && memcmp(buf, "/system/tests/", 14) == 0);
    fd = open("/proc/meminfo", O_RDONLY);
    n = read(fd, buf, sizeof(buf) - 1);
    CHECK(n > 0 && strncmp(buf, "MemTotal:", 9) == 0);
    close(fd);
    fd = open("/dev/null", O_RDWR);
    CHECK(write(fd, "x", 1) == 1 && read(fd, buf, 1) == 0);
    close(fd);
    fd = open("/dev/zero", O_RDONLY);
    memset(buf, 1, 100);
    CHECK(read(fd, buf, 100) == 100 && buf[0] == 0 && buf[99] == 0);
    close(fd);
    fd = open("/dev/urandom", O_RDONLY);
    unsigned char r1[32], r2[32];
    CHECK(read(fd, r1, 32) == 32 && read(fd, r2, 32) == 32 && memcmp(r1, r2, 32) != 0);
    close(fd);
    struct statfs sfs;
    CHECK(statfs("/tmp", &sfs) == 0 && sfs.f_bsize > 0);

    SECTION("pipes and FIFOs");
    int p[2];
    CHECK(pipe2(p, O_CLOEXEC) == 0);
    CHECK(write(p[1], "pipe", 4) == 4);
    CHECK(read(p[0], buf, 10) == 4 && memcmp(buf, "pipe", 4) == 0);
    close(p[1]);
    CHECK(read(p[0], buf, 10) == 0);
    close(p[0]);
    unlink("/tmp/t_fifo");  // left over if an earlier run was killed
    CHECK(mkfifo("/tmp/t_fifo", 0600) == 0);
    // The writer may open, write and exit before the reader's open returns;
    // repeat to give that race (once a lost wakeup) a chance to show up.
    int fifo_ok = 0;
    for (int i = 0; i < 200; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            int w = open("/tmp/t_fifo", O_WRONLY);
            if (write(w, "fifo", 4) != 4) _exit(1);
            _exit(0);
        }
        int r = open("/tmp/t_fifo", O_RDONLY);
        memset(buf, 0, 8);
        if (r >= 0 && read(r, buf, 4) == 4 && memcmp(buf, "fifo", 4) == 0) fifo_ok++;
        close(r);
        int stc;
        waitpid(pid, &stc, 0);
    }
    CHECK_EQ(fifo_ok, 200);
    unlink("/tmp/t_fifo");

    return t_done("t_file");
}
