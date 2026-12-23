// Virtual file system: inodes, dentries, mounts and open files.
#pragma once
#include <kernel/sched.h>
#include <nstd/containers.h>
#include <nstd/types.h>

struct Inode;
struct Path;
struct Dentry;
struct SuperBlock;
struct Mount;
class File;
struct PollTable;

// ---- Linux-compatible constants ----------------------------------------------
constexpr u32 S_IFMT = 0170000, S_IFSOCK = 0140000, S_IFLNK = 0120000, S_IFREG = 0100000, S_IFBLK = 0060000,
              S_IFDIR = 0040000, S_IFCHR = 0020000, S_IFIFO = 0010000;
constexpr u32 S_ISUID = 04000, S_ISGID = 02000, S_ISVTX = 01000;
inline bool S_ISDIR(u32 m) { return (m & S_IFMT) == S_IFDIR; }
inline bool S_ISREG(u32 m) { return (m & S_IFMT) == S_IFREG; }
inline bool S_ISLNK(u32 m) { return (m & S_IFMT) == S_IFLNK; }
inline bool S_ISCHR(u32 m) { return (m & S_IFMT) == S_IFCHR; }
inline bool S_ISBLK(u32 m) { return (m & S_IFMT) == S_IFBLK; }
inline bool S_ISFIFO(u32 m) { return (m & S_IFMT) == S_IFIFO; }
inline bool S_ISSOCK(u32 m) { return (m & S_IFMT) == S_IFSOCK; }

constexpr u32 O_ACCMODE = 03, O_RDONLY = 0, O_WRONLY = 1, O_RDWR = 2, O_CREAT = 0100, O_EXCL = 0200,
              O_NOCTTY = 0400, O_TRUNC = 01000, O_APPEND = 02000, O_NONBLOCK = 04000, O_DSYNC = 010000,
              O_ASYNC = 020000, O_DIRECT = 040000, O_LARGEFILE = 0100000, O_DIRECTORY = 0200000,
              O_NOFOLLOW = 0400000, O_NOATIME = 01000000, O_CLOEXEC = 02000000, O_PATH = 010000000,
              O_TMPFILE = 020000000 | O_DIRECTORY;

constexpr u16 POLLIN = 0x1, POLLPRI = 0x2, POLLOUT = 0x4, POLLERR = 0x8, POLLHUP = 0x10, POLLNVAL = 0x20,
              POLLRDNORM = 0x40, POLLRDBAND = 0x80, POLLWRNORM = 0x100, POLLWRBAND = 0x200, POLLRDHUP = 0x2000;

// dirent d_type values
constexpr u8 DT_UNKNOWN = 0, DT_FIFO = 1, DT_CHR = 2, DT_DIR = 4, DT_BLK = 6, DT_REG = 8, DT_LNK = 10, DT_SOCK = 12;
inline u8 mode_to_dtype(u32 m) { return (u8)((m & S_IFMT) >> 12); }

struct Timespec {
    i64 sec = 0;
    i64 nsec = 0;
};
Timespec now_timespec();

struct KStat {
    u64 dev, ino;
    u32 mode, nlink, uid, gid;
    u64 rdev;
    i64 size;
    i64 blksize, blocks;
    Timespec atime, mtime, ctime;
};

inline u32 make_dev(u32 major, u32 minor) { return (major << 8) | (minor & 0xff) | ((minor & ~0xffu) << 12); }
inline u32 dev_major(u32 d) { return (d >> 8) & 0xfff; }
inline u32 dev_minor(u32 d) { return (d & 0xff) | ((d >> 12) & ~0xffu); }

// A buffer in either user or kernel memory.
struct UBuf {
    u8* p = nullptr;
    bool user = false;
    static UBuf kernel(void* k) { return {static_cast<u8*>(k), false}; }
    static UBuf from_user(void* u) { return {static_cast<u8*>(u), true}; }
    UBuf operator+(usize off) const { return {p + off, user}; }
    // Copy `n` bytes from kernel memory into this buffer at `off`.
    bool write(usize off, const void* src, usize n) const;
    // Copy `n` bytes from this buffer at `off` into kernel memory.
    bool read(usize off, void* dst, usize n) const;
    bool zero(usize off, usize n) const;
};

// Page supplied to the VM for a file mapping.
struct PageRef {
    u64 phys = 0;
    u64 pte_flags = 0;  // extra PTE bits (cache attributes)
    bool noref = false; // device memory: no struct Page reference counting
};

// Directory entry callback: return false to stop.
using DirEmit = bool (*)(void* ctx, nstd::StringView name, u64 ino, u8 type);

struct SuperBlock {
    const char* fstype = "";
    u64 dev = 0;
    u32 block_size = 4096;
    u64 next_ino = 2;
    Inode* root = nullptr;
    u32 flags = 0;  // MS_RDONLY etc.
    void* priv = nullptr;
    virtual ~SuperBlock() = default;
    virtual i64 statfs(void* out_linux_statfs);
};

struct Inode {
    Inode(SuperBlock* sb, u64 ino, u32 mode);
    virtual ~Inode();
    void get() { __atomic_add_fetch(&refs, 1, __ATOMIC_RELAXED); }
    void put();

    // Directory operations (default: -ENOTDIR / -EPERM).
    virtual i64 lookup(nstd::StringView name, Inode** out);  // returns a referenced inode
    virtual i64 create(nstd::StringView name, u32 mode, u32 uid, u32 gid, Inode** out);
    virtual i64 mkdir(nstd::StringView name, u32 mode, u32 uid, u32 gid);
    virtual i64 mknod(nstd::StringView name, u32 mode, u32 rdev, u32 uid, u32 gid);
    virtual i64 symlink(nstd::StringView name, nstd::StringView target, u32 uid, u32 gid);
    virtual i64 link(nstd::StringView name, Inode* target);
    virtual i64 unlink(nstd::StringView name);
    virtual i64 rmdir(nstd::StringView name);
    virtual i64 rename(nstd::StringView oldname, Inode* newdir, nstd::StringView newname);
    virtual i64 readdir(u64* pos, DirEmit emit, void* ctx);
    virtual i64 readlink(char* buf, usize cap);
    // Symlinks that resolve directly to a path (procfs fd/exe/cwd links).
    // Returns -EINVAL for ordinary symlinks.
    virtual i64 follow_link(struct Path* out);
    // Regular file data.
    virtual i64 read(u64 off, UBuf buf, usize n);
    virtual i64 write(u64 off, UBuf buf, usize n);
    virtual i64 truncate(u64 size);
    virtual i64 fault_page(u64 index, PageRef* out);
    // Creates the File object for an open() of this inode.
    virtual i64 open(u32 flags, File** out);
    virtual void stat(KStat* st);
    virtual i64 sync() { return 0; }

    SuperBlock* sb;
    u64 ino;
    u32 mode;
    u32 uid = 0, gid = 0;
    u32 nlink = 1;
    u32 rdev = 0;
    u64 size = 0;
    Timespec atime, mtime, ctime;
    Mutex lock;
    u32 refs = 1;
    void* priv = nullptr;  // filesystem private
    // Pipe/socket rendezvous for FIFOs and bound unix sockets.
    void* fifo = nullptr;
    void* bound_socket = nullptr;
};

struct Dentry : nstd::RefCounted {
    nstd::String name;
    nstd::RefPtr<Dentry> parent;  // null for a filesystem root
    Inode* inode = nullptr;       // referenced; null = negative (never cached)
    Mount* mounted = nullptr;     // a filesystem mounted on this dentry
    SuperBlock* sb = nullptr;
    nstd::HashMap<nstd::String, Dentry*> children;  // cached children (weak)
    Spinlock children_lock{"dentry"};
    bool deleted = false;
    ~Dentry() override;
    void release_hook();
};

struct Mount {
    SuperBlock* sb = nullptr;
    nstd::RefPtr<Dentry> root;        // root dentry of the mounted filesystem
    nstd::RefPtr<Dentry> mountpoint;  // dentry covered by this mount (null for the root mount)
    Mount* parent = nullptr;
    nstd::String source;
    u32 flags = 0;
    nstd::ListNode node;
};

struct Path {
    Mount* mnt = nullptr;
    nstd::RefPtr<Dentry> dentry;
    bool valid() const { return dentry.get() != nullptr; }
    Inode* inode() const { return dentry ? dentry->inode : nullptr; }
};

class File : public nstd::RefCounted {
public:
    File() = default;
    ~File() override;
    virtual i64 read(UBuf buf, usize n, u64* pos);
    virtual i64 write(UBuf buf, usize n, u64* pos);
    virtual i64 ioctl(u32 cmd, u64 arg);
    // Returns the ready mask; if pt is non-null registers the caller for wake-ups.
    virtual u32 poll(PollTable* pt);
    virtual i64 seek(i64 off, int whence);
    virtual i64 readdir(DirEmit emit, void* ctx);
    virtual i64 fault_page(u64 index, PageRef* out);
    virtual i64 truncate(u64 size);
    virtual i64 fsync() { return 0; }
    virtual bool is_stream() const { return false; }
    // Called when the last descriptor referring to this open file is closed.
    virtual void release() {}
    virtual bool can_mmap() const { return inode && S_ISREG(inode->mode); }

    u32 flags = 0;  // O_* access mode and status flags
    u64 pos = 0;
    Mutex pos_lock;
    Path path;
    Inode* inode = nullptr;  // referenced (may be null for anonymous files)
    nstd::String anon_name;  // for anonymous files (pipe:[..], socket:[..])
    bool readable() const { return (flags & O_ACCMODE) != O_WRONLY && !(flags & O_PATH); }
    bool writable() const { return (flags & O_ACCMODE) != O_RDONLY && !(flags & O_PATH); }
};

// Generic file over an inode (regular files and directories).
class InodeFile : public File {
public:
    i64 read(UBuf buf, usize n, u64* pos) override;
    i64 write(UBuf buf, usize n, u64* pos) override;
    i64 readdir(DirEmit emit, void* ctx) override;
    i64 fault_page(u64 index, PageRef* out) override;
    i64 truncate(u64 size) override;
    u32 poll(PollTable*) override { return POLLIN | POLLOUT | POLLRDNORM | POLLWRNORM; }
};

// ---- poll support ---------------------------------------------------------------
struct PollEntry {
    WaitQueue* wq;
    Waiter waiter;
};
struct PollTable {
    nstd::Vector<PollEntry*> entries;
    Thread* thread = nullptr;
    void add(WaitQueue& wq);
    ~PollTable();
};

// ---- file systems -----------------------------------------------------------------
struct FileSystemType {
    const char* name;
    // Creates a superblock; `source` and `data` come from mount(2).
    i64 (*mount)(const char* source, u32 flags, const char* data, SuperBlock** out);
    bool nodev;
};
void register_filesystem(const FileSystemType* fs);
const FileSystemType* find_filesystem(nstd::StringView name);

namespace vfs {
void init();
// Resolution flags
constexpr u32 LOOKUP_FOLLOW = 1;     // follow a trailing symlink
constexpr u32 LOOKUP_DIRECTORY = 2;  // result must be a directory
constexpr u32 LOOKUP_PARENT = 4;     // stop at the parent of the last component
constexpr u32 LOOKUP_NOAUTOMOUNT = 8;
constexpr u32 LOOKUP_EMPTY = 16;     // allow empty path (AT_EMPTY_PATH)

// Resolves `path` relative to `base` (or cwd/root when base is invalid).
i64 resolve(const Path& base, nstd::StringView path, u32 flags, Path* out);
// Resolves the parent directory; *last receives the final component.
i64 resolve_parent(const Path& base, nstd::StringView path, Path* parent, nstd::String* last);
// Opens a file (O_* flags). `base` is the dirfd path (invalid = cwd).
i64 open(const Path& base, nstd::StringView path, u32 flags, u32 mode, nstd::RefPtr<File>* out);
i64 open_path(const Path& p, u32 flags, nstd::RefPtr<File>* out);
// Like open_path() but skips the permission check (file just created by the caller).
i64 open_path_created(const Path& p, u32 flags, nstd::RefPtr<File>* out);
// Installs the root filesystem.
i64 set_root(SuperBlock* sb, const char* fstype);
i64 mkdir(const Path& base, nstd::StringView path, u32 mode);
i64 mknod(const Path& base, nstd::StringView path, u32 mode, u32 dev);
i64 unlink(const Path& base, nstd::StringView path);
i64 rmdir(const Path& base, nstd::StringView path);
i64 symlink(nstd::StringView target, const Path& base, nstd::StringView path);
i64 link(const Path& obase, nstd::StringView opath, const Path& nbase, nstd::StringView npath, u32 flags);
i64 rename(const Path& obase, nstd::StringView opath, const Path& nbase, nstd::StringView npath, u32 flags);
i64 readlink(const Path& base, nstd::StringView path, char* buf, usize cap);
i64 mount(nstd::StringView source, const Path& base, nstd::StringView target, nstd::StringView fstype, u32 flags,
          const char* data);
i64 umount(const Path& base, nstd::StringView target, u32 flags);
// Full path of `p` as seen from root `root` (for getcwd and /proc).
i64 path_of(const Path& p, const Path& root, nstd::String* out);
Path root_path();
// Convenience for kernel code: read a whole file.
i64 read_file(nstd::StringView path, nstd::Vector<u8>* out);
i64 write_file(nstd::StringView path, const void* data, usize n, u32 mode);
void stat_inode(Inode* ino, KStat* st);
i64 check_access(Inode* ino, u32 mask);  // mask: 4=R 2=W 1=X, using current credentials
Dentry* dentry_alloc(nstd::StringView name, const nstd::RefPtr<Dentry>& parent, Inode* inode);
extern nstd::IntrusiveList<Mount, &Mount::node> g_mounts;
extern Mutex g_mount_lock;
}  // namespace vfs

// Process filesystem context (cwd/root/umask), refcounted for CLONE_FS.
struct FsContext {
    Path root, cwd;
    u32 refs = 1;
    Spinlock lock{"fsctx"};
};

// Per-process descriptor table, refcounted for CLONE_FILES.
struct FdTable {
    struct Entry {
        nstd::RefPtr<File> file;
        bool cloexec = false;
    };
    nstd::Vector<Entry> fds;
    Mutex lock;
    u32 refs = 1;
    i64 alloc(nstd::RefPtr<File> f, bool cloexec, int min_fd = 0, int limit = 1024);
    nstd::RefPtr<File> get(int fd);
    i64 close(int fd);
    i64 dup2(int oldfd, int newfd, bool cloexec, int limit = 1024);
    FdTable* clone();
    void close_on_exec();
    void close_all();
};

// Device registry (character devices by major/minor).
using CharDevOpen = i64 (*)(Inode* ino, u32 flags, File** out);
void register_chrdev(u32 major, u32 minor_first, u32 minor_count, CharDevOpen open);
i64 open_chrdev(Inode* ino, u32 flags, File** out);

// errno values (positive; syscalls return the negation)
namespace err {
constexpr i64 EPERM = 1, ENOENT = 2, ESRCH = 3, EINTR = 4, EIO = 5, ENXIO = 6, E2BIG = 7, ENOEXEC = 8, EBADF = 9,
              ECHILD = 10, EAGAIN = 11, ENOMEM = 12, EACCES = 13, EFAULT = 14, ENOTBLK = 15, EBUSY = 16,
              EEXIST = 17, EXDEV = 18, ENODEV = 19, ENOTDIR = 20, EISDIR = 21, EINVAL = 22, ENFILE = 23,
              EMFILE = 24, ENOTTY = 25, ETXTBSY = 26, EFBIG = 27, ENOSPC = 28, ESPIPE = 29, EROFS = 30,
              EMLINK = 31, EPIPE = 32, EDOM = 33, ERANGE = 34, EDEADLK = 35, ENAMETOOLONG = 36, ENOLCK = 37,
              ENOSYS = 38, ENOTEMPTY = 39, ELOOP = 40, ENOMSG = 42, EIDRM = 43, ENOSTR = 60, ENODATA = 61,
              ETIME = 62, ENOSR = 63, EOVERFLOW = 75, EBADFD = 77, ELIBACC = 79, ELIBBAD = 80, EILSEQ = 84, ERESTART = 85, EUSERS = 87,
              ENOTSOCK = 88, EDESTADDRREQ = 89, EMSGSIZE = 90, EPROTOTYPE = 91, ENOPROTOOPT = 92,
              EPROTONOSUPPORT = 93, ESOCKTNOSUPPORT = 94, EOPNOTSUPP = 95, EPFNOSUPPORT = 96,
              EAFNOSUPPORT = 97, EADDRINUSE = 98, EADDRNOTAVAIL = 99, ENETDOWN = 100, ENETUNREACH = 101,
              ENETRESET = 102, ECONNABORTED = 103, ECONNRESET = 104, ENOBUFS = 105, EISCONN = 106,
              ENOTCONN = 107, ESHUTDOWN = 108, ETIMEDOUT = 110, ECONNREFUSED = 111, EHOSTDOWN = 112,
              EHOSTUNREACH = 113, EALREADY = 114, EINPROGRESS = 115, ESTALE = 116, EDQUOT = 122,
              ECANCELED = 125, EOWNERDEAD = 130, ENOTRECOVERABLE = 131,
              // kernel-internal: restart the system call after signal handling
              ERESTARTSYS = 512, ERESTARTNOINTR = 513, ERESTARTNOHAND = 514, ERESTART_RESTARTBLOCK = 516;
}  // namespace err
