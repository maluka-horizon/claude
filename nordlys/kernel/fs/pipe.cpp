// Anonymous pipes and FIFOs.
#include <kernel/log.h>
#include <kernel/mm.h>
#include <kernel/process.h>
#include <kernel/signal.h>
#include <kernel/vfs.h>
#include <nstd/format.h>

using namespace err;

namespace {

constexpr usize PIPE_BUF = 4096;

struct Pipe {
    u8* buf = nullptr;
    usize cap = 65536;
    usize head = 0;  // read position
    usize count = 0;
    u32 readers = 0, writers = 0;
    u32 r_counter = 0, w_counter = 0;  // FIFO opens so far (see fifo_open)
    u32 refs = 0;  // open File objects + FIFO inode binding
    Mutex lock;
    WaitQueue rd_wq, wr_wq;
    u64 ino = 0;
    ~Pipe() { kfree(buf); }
};

u64 g_pipe_ino = 1000;

void pipe_put(Pipe* p) {
    if (__atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL) == 0) delete p;
}

class PipeFile : public File {
public:
    PipeFile(Pipe* p, bool reader, bool writer) : pipe_(p), reader_(reader), writer_(writer) {
        __atomic_add_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);
        MutexGuard g(p->lock);
        if (reader) p->readers++;
        if (writer) p->writers++;
    }
    ~PipeFile() override {
        {
            MutexGuard g(pipe_->lock);
            if (reader_) pipe_->readers--;
            if (writer_) pipe_->writers--;
        }
        pipe_->rd_wq.wake_all();
        pipe_->wr_wq.wake_all();
        pipe_put(pipe_);
    }
    bool is_stream() const override { return true; }
    bool can_mmap() const override { return false; }

    i64 read(UBuf buf, usize n, u64*) override {
        if (!reader_) return -EBADF;
        if (!n) return 0;
        Pipe* p = pipe_;
        for (;;) {
            {
                MutexGuard g(p->lock);
                if (p->count > 0) {
                    usize done = 0;
                    while (done < n && p->count > 0) {
                        usize chunk = p->cap - p->head;
                        if (chunk > p->count) chunk = p->count;
                        if (chunk > n - done) chunk = n - done;
                        if (!buf.write(done, p->buf + p->head, chunk)) {
                            if (!done) return -EFAULT;
                            break;
                        }
                        p->head = (p->head + chunk) % p->cap;
                        p->count -= chunk;
                        done += chunk;
                    }
                    if (p->count == 0) p->head = 0;
                    p->wr_wq.wake_all();
                    return (i64)done;
                }
                if (p->writers == 0) return 0;
                if (flags & O_NONBLOCK) return -EAGAIN;
            }
            int r = wait_event(p->rd_wq, [&] { return p->count > 0 || p->writers == 0; });
            if (r == WAIT_INTR) return -ERESTARTSYS;
        }
    }

    i64 write(UBuf buf, usize n, u64*) override {
        if (!writer_) return -EBADF;
        if (!n) return 0;
        Pipe* p = pipe_;
        usize done = 0;
        for (;;) {
            {
                MutexGuard g(p->lock);
                if (p->readers == 0) {
                    sig::SigInfo si;
                    si.signo = sig::SIGPIPE;
                    si.code = sig::SI_USER;
                    sig::send_thread(current_thread(), sig::SIGPIPE, &si);
                    return done ? (i64)done : -EPIPE;
                }
                usize space = p->cap - p->count;
                usize want = n - done;
                // Writes of at most PIPE_BUF bytes are atomic.
                bool can = want <= PIPE_BUF ? space >= want : space > 0;
                if (can) {
                    while (done < n && p->count < p->cap) {
                        usize tail = (p->head + p->count) % p->cap;
                        usize chunk = tail >= p->head ? p->cap - tail : p->head - tail;
                        if (chunk > p->cap - p->count) chunk = p->cap - p->count;
                        if (chunk > n - done) chunk = n - done;
                        if (!buf.read(done, p->buf + tail, chunk)) {
                            p->rd_wq.wake_all();
                            return done ? (i64)done : -EFAULT;
                        }
                        p->count += chunk;
                        done += chunk;
                    }
                    p->rd_wq.wake_all();
                    if (done == n) return (i64)done;
                }
                if (flags & O_NONBLOCK) return done ? (i64)done : -EAGAIN;
            }
            usize need = (n - done) <= PIPE_BUF ? n - done : 1;
            int r = wait_event(p->wr_wq, [&] { return p->cap - p->count >= need || p->readers == 0; });
            if (r == WAIT_INTR) return done ? (i64)done : -ERESTARTSYS;
        }
    }

    u32 poll(PollTable* pt) override {
        Pipe* p = pipe_;
        if (pt) {
            if (reader_) pt->add(p->rd_wq);
            if (writer_) pt->add(p->wr_wq);
        }
        MutexGuard g(p->lock);
        u32 m = 0;
        if (reader_) {
            if (p->count) m |= POLLIN | POLLRDNORM;
            if (!p->writers) m |= POLLHUP;
        }
        if (writer_) {
            if (p->cap - p->count >= PIPE_BUF) m |= POLLOUT | POLLWRNORM;
            if (!p->readers) m |= POLLERR;
        }
        return m;
    }

    i64 ioctl(u32 cmd, u64 arg) override {
        if (cmd == 0x541B) {  // FIONREAD
            MutexGuard g(pipe_->lock);
            int v = (int)pipe_->count;
            return copy_to_user(reinterpret_cast<void*>(arg), &v, 4) ? 0 : -EFAULT;
        }
        return -ENOTTY;
    }

    Pipe* pipe_;
    bool reader_, writer_;
};

Pipe* pipe_alloc() {
    auto* p = new Pipe();
    if (!p) return nullptr;
    p->buf = static_cast<u8*>(kmalloc(p->cap));
    if (!p->buf) {
        delete p;
        return nullptr;
    }
    p->ino = __atomic_add_fetch(&g_pipe_ino, 1, __ATOMIC_RELAXED);
    return p;
}

// Inode used for fstat() on anonymous pipes.
struct PipeInode : Inode {
    PipeInode(u64 n) : Inode(nullptr, n, S_IFIFO | 0600) {}
};

}  // namespace

i64 pipe_create(nstd::RefPtr<File>* rd, nstd::RefPtr<File>* wr, u32 flags) {
    Pipe* p = pipe_alloc();
    if (!p) return -ENOMEM;
    p->refs = 1;
    auto* r = new PipeFile(p, true, false);
    auto* w = new PipeFile(p, false, true);
    pipe_put(p);
    auto* ino = new PipeInode(p->ino);
    r->inode = ino;
    ino->get();
    w->inode = ino;
    r->flags = O_RDONLY | (flags & O_NONBLOCK);
    w->flags = O_WRONLY | (flags & O_NONBLOCK);
    r->anon_name = nstd::String("pipe:[");
    char num[24];
    nstd::snformat(num, sizeof(num), "%llu]", p->ino);
    r->anon_name.append(num);
    w->anon_name = r->anon_name;
    *rd = nstd::RefPtr<File>::adopt(r);
    *wr = nstd::RefPtr<File>::adopt(w);
    return 0;
}

// FIFO open: the pipe is attached to the inode while any end is open.
i64 fifo_open(Inode* ino, u32 flags, File** out) {
    Pipe* p;
    {
        MutexGuard g(ino->lock);
        p = static_cast<Pipe*>(ino->fifo);
        if (!p) {
            p = pipe_alloc();
            if (!p) return -ENOMEM;
            p->refs = 1;  // the inode binding
            ino->fifo = p;
        }
        __atomic_add_fetch(&p->refs, 1, __ATOMIC_ACQ_REL);  // our temporary reference
    }
    u32 acc = flags & O_ACCMODE;
    bool reader = acc == O_RDONLY || acc == O_RDWR;
    bool writer = acc == O_WRONLY || acc == O_RDWR;
    if (acc == O_WRONLY && (flags & O_NONBLOCK)) {
        MutexGuard g(p->lock);
        if (p->readers == 0) {
            pipe_put(p);
            return -ENXIO;
        }
    }
    // A blocking open waits for the other end. "Is there a writer now?" is
    // not enough: the writer may open, write and close again before this
    // reader looks, and would then never be seen. Like Linux, also accept any
    // partner that opened after we started (the open counters changed).
    u32 rc0, wc0;
    {
        MutexGuard g(p->lock);
        rc0 = p->r_counter;
        wc0 = p->w_counter;
    }
    auto* f = new PipeFile(p, reader, writer);
    {
        MutexGuard g(p->lock);
        if (reader) p->r_counter++;
        if (writer) p->w_counter++;
    }
    p->rd_wq.wake_all();
    p->wr_wq.wake_all();
    if (!(flags & O_NONBLOCK) && acc != O_RDWR) {
        int r = acc == O_RDONLY
                    ? wait_event(p->wr_wq, [&] { return p->writers > 0 || __atomic_load_n(&p->w_counter, __ATOMIC_ACQUIRE) != wc0; })
                    : wait_event(p->rd_wq, [&] { return p->readers > 0 || __atomic_load_n(&p->r_counter, __ATOMIC_ACQUIRE) != rc0; });
        if (r == WAIT_INTR) {
            nstd::unref_object(f);
            pipe_put(p);
            return -ERESTARTSYS;
        }
    }
    pipe_put(p);
    *out = f;
    return 0;
}
