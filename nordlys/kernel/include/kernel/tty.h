// Terminals: line discipline, console, pseudo terminals.
#pragma once
#include <kernel/sched.h>
#include <kernel/vfs.h>
#include <nstd/types.h>

struct Tty;

// termios bits (Linux values)
namespace tio {
constexpr u32 IGNBRK = 1, BRKINT = 2, IGNPAR = 4, PARMRK = 010, INPCK = 020, ISTRIP = 040, INLCR = 0100,
              IGNCR = 0200, ICRNL = 0400, IUCLC = 01000, IXON = 02000, IXANY = 04000, IXOFF = 010000,
              IMAXBEL = 020000, IUTF8 = 040000;
constexpr u32 OPOST = 1, OLCUC = 2, ONLCR = 4, OCRNL = 010, ONOCR = 020, ONLRET = 040;
constexpr u32 CS8 = 060, CREAD = 0200, HUPCL = 02000, CLOCAL = 04000, B38400 = 017;
constexpr u32 ISIG = 1, ICANON = 2, ECHO = 010, ECHOE = 020, ECHOK = 040, ECHONL = 0100, NOFLSH = 0200,
              TOSTOP = 0400, ECHOCTL = 01000, ECHOPRT = 02000, ECHOKE = 04000, IEXTEN = 0100000;
enum Cc {
    VINTR = 0, VQUIT = 1, VERASE = 2, VKILL = 3, VEOF = 4, VTIME = 5, VMIN = 6, VSWTC = 7, VSTART = 8,
    VSTOP = 9, VSUSP = 10, VEOL = 11, VREPRINT = 12, VDISCARD = 13, VWERASE = 14, VLNEXT = 15, VEOL2 = 16,
    NCCS = 19
};
}  // namespace tio

struct KTermios {
    u32 c_iflag, c_oflag, c_cflag, c_lflag;
    u8 c_line;
    u8 c_cc[tio::NCCS];
    u32 ispeed, ospeed;
};

struct Winsize {
    u16 rows, cols, xpixel, ypixel;
};

struct TtyDriver {
    // Output after OPOST processing, called with the tty output lock held.
    // Must not block; output that does not fit may be dropped (writers
    // wait for write_room() first).
    virtual void write(Tty* tty, const u8* data, usize n) = 0;
    // Bytes the driver can accept without dropping.
    virtual usize write_room(Tty*) { return ~(usize)0; }
    virtual void hangup(Tty*) {}
    // Called when the last open file of the tty is closed.
    virtual void last_close(Tty*) {}
    // Called before a tty is freed (last reference dropped).
    virtual void destroy(Tty*) {}
    virtual ~TtyDriver() = default;
};

struct Tty {
    nstd::String name;
    u32 index = 0;
    TtyDriver* driver = nullptr;
    KTermios termios;
    Winsize ws{25, 80, 0, 0};
    i32 pgrp = 0;
    i32 session = 0;

    // Raw input from drivers (any context) waiting for the line discipline.
    Spinlock raw_lock{"tty-raw"};
    u8 raw[2048];
    usize raw_head = 0, raw_count = 0;

    // Processed input available to readers (protected by `lock`).
    Mutex lock;
    u8* buf = nullptr;
    usize buf_cap = 8192, buf_head = 0, buf_count = 0;
    u64 consumed = 0, produced = 0;  // absolute byte counters
    u64 bounds[64];                   // canonical line ends (absolute offsets)
    bool bound_eof[64];
    usize nbounds = 0;
    u8 line[4096];
    usize line_len = 0;
    bool lnext = false;
    u32 column = 0;

    WaitQueue read_wq, write_wq;
    Mutex out_lock;
    bool hung_up = false;
    bool async_input = true;  // input arrives through receive() (worker thread)
    u32 opens = 0;
    u32 refs = 1;  // creator + open files + sessions using it as ctty
    void* priv = nullptr;  // driver data (pty pair)
};

namespace tty {
void init();
Tty* console();
// async_input: the tty receives input through receive() (keyboard, serial).
Tty* alloc(const char* name, TtyDriver* drv, bool async_input = true);
void get(Tty* t);
void put(Tty* t);  // frees a tty without async input when the last reference goes
// Feeds input bytes (from interrupt or thread context).
void receive(Tty* t, const u8* data, usize n);
// Runs the line discipline synchronously on input from a thread (pty
// master writes). Blocks while the input buffer is full unless nonblock.
i64 input_from(Tty* t, UBuf buf, usize n, bool nonblock);
// Space left in the input buffer.
usize input_room(Tty* t);
// Writes output (processes OPOST).
i64 write(Tty* t, UBuf buf, usize n, bool nonblock);
i64 read(Tty* t, UBuf buf, usize n, bool nonblock, File* f);
i64 ioctl(Tty* t, File* f, u32 cmd, u64 arg);
u32 poll(Tty* t, PollTable* pt);
void hangup(Tty* t);
File* open_file(Tty* t, u32 flags);
// Makes `t` the controlling tty of the current session if appropriate.
void maybe_set_ctty(Tty* t, u32 flags);
// Called when a session leader exits.
void session_leader_exit(Process* p);
void pty_init();
void set_console_size(u16 rows, u16 cols);
}  // namespace tty
