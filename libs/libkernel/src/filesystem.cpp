// libkernel: files and directories (sceKernelOpen / Read / Write / Stat / Getdirentries ...).
//
// Guest paths are absolute PS4 paths. A mount table maps their first component to a host
// folder: /app0 (the title's own files, read-only; ps4_start mounts the folder the relinker
// was given with --app0) and the writable /temp0, /download0, /data (folders next to the
// running .exe). "." and ".." are resolved inside the guest path, so no guest path reaches
// outside its mount. Paths under a mount we do not model fail loudly.
//
// Descriptors 1 and 2 are the host's stdout and stderr (titles log through them); reading
// descriptor 0 is not modelled. POSIX-named functions (_read, _write) return -1 and set the
// calling thread's errno, which guest code reads through __error().
//
// Binary layouts are the FreeBSD 9 ones the PS4 uses: struct stat (120 bytes) and struct
// dirent {u32 fileno, u16 reclen, u8 type, u8 namlen, name}. Open flags and errno values are
// FreeBSD's. sce functions return a negative 0x80020000 | errno on failure.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "ps4/guest_watch.h"
#include "ps4/libkernel.h"

#if defined(_WIN32)
#  include <fcntl.h>
#  include <io.h>
#  include <sys/stat.h>
#else
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace ps4::libkernel {
namespace {

constexpr int32_t kEROFS = 30, kEEXIST = 17, kENOTDIR = 20, kEISDIR = 21, kEMFILE = 24,
                  kENOSPC = 28, kENOTEMPTY = 66, kENAMETOOLONG = 63, kEIO = 5, kEACCES = 13;

int64_t sce(int32_t err) { return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(err)); }

/// FreeBSD errno for a host error.
int32_t freebsd_errno(const std::error_code& ec) {
    if (ec == std::errc::no_such_file_or_directory) return kENOENT;
    if (ec == std::errc::file_exists) return kEEXIST;
    if (ec == std::errc::not_a_directory) return kENOTDIR;
    if (ec == std::errc::is_a_directory) return kEISDIR;
    if (ec == std::errc::directory_not_empty) return kENOTEMPTY;
    if (ec == std::errc::permission_denied) return kEACCES;
    if (ec == std::errc::no_space_on_device) return kENOSPC;
    if (ec == std::errc::filename_too_long) return kENAMETOOLONG;
    if (ec == std::errc::too_many_files_open) return kEMFILE;
    if (ec == std::errc::invalid_argument) return kEINVAL;
    if (ec == std::errc::bad_file_descriptor) return kEBADF;
    return kEIO;
}
int32_t freebsd_errno_from_host_errno(int e) { return freebsd_errno(std::error_code(e, std::generic_category())); }

// ---- mounts ---------------------------------------------------------------------------------
struct Mount {
    fs::path host;
    bool read_only;
};

struct Resolved {
    fs::path host;
    bool read_only = false;
};

std::mutex g_mount_lock;
std::map<std::string, Mount> g_mounts;  // "/app0" -> host folder

Resolved resolve(const char* guest) {
    if (guest == nullptr) throw std::invalid_argument("null path");
    const std::string p = guest;
    if (p.empty() || p[0] != '/') throw std::invalid_argument("relative path '" + p + "' (no working directory model)");
    std::vector<std::string> parts;
    std::size_t i = 1;
    while (i <= p.size()) {
        const std::size_t j = std::min(p.find('/', i), p.size());
        const std::string part = p.substr(i, j - i);
        if (part == "..") {
            if (parts.size() > 1) parts.pop_back();  // never above the mount point
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        i = j + 1;
    }
    if (parts.empty()) throw std::runtime_error("path '" + p + "': the root directory is not modelled");
    Mount m;
    {
        const std::lock_guard<std::mutex> guard(g_mount_lock);
        const auto it = g_mounts.find("/" + parts[0]);
        if (it == g_mounts.end()) {
            throw std::runtime_error("path '" + p + "': mount /" + parts[0] +
                                     (parts[0] == "app0" ? " is not set (relink with --app0 <dump folder>)"
                                                         : " is not modelled yet"));
        }
        m = it->second;
    }
    fs::path host = m.host;
    for (std::size_t k = 1; k < parts.size(); ++k) {
        host /= fs::path(std::u8string(reinterpret_cast<const char8_t*>(parts[k].data()), parts[k].size()));
    }
    return {host, m.read_only};
}

// ---- descriptors ------------------------------------------------------------------------------
struct DirEntry {
    std::string name;
    uint8_t type;  // DT_DIR / DT_REG
    uint32_t fileno;
};

struct OpenFile {
    std::mutex lock;
    int host_fd = -1;  // -1 for directories
    bool is_dir = false;
    bool append = false;
    bool read_only = false;
    fs::path host_path;
    std::vector<DirEntry> entries;  // directories: snapshot taken at open
    std::size_t next_entry = 0;
};

constexpr int kFirstFd = 3;  // 0..2 are the standard streams
std::mutex g_fd_lock;
std::map<int, std::shared_ptr<OpenFile>> g_files;

std::shared_ptr<OpenFile> file_for(int fd) {
    const std::lock_guard<std::mutex> guard(g_fd_lock);
    const auto it = g_files.find(fd);
    return it == g_files.end() ? nullptr : it->second;
}

int add_file(std::shared_ptr<OpenFile> f) {
    const std::lock_guard<std::mutex> guard(g_fd_lock);
    int fd = kFirstFd;
    for (const auto& [used, _] : g_files) {
        if (used != fd) break;
        ++fd;
    }
    g_files[fd] = std::move(f);
    return fd;
}

uint32_t fileno_of(const fs::path& p) {
    return static_cast<uint32_t>(std::hash<std::string>{}(p.generic_string())) | 1u;  // never 0
}

// ---- host file primitives -----------------------------------------------------------------------
#if defined(_WIN32)
int host_open(const fs::path& p, int flags) { return _wopen(p.c_str(), flags | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE); }
int64_t host_read(int fd, void* buf, uint64_t n) {
    // The OS writes the buffer in kernel mode, where a watched (read-only) page fails the read
    // instead of faulting: the watch lets go of it first, and keeps off it until the read is
    // over (ps4/guest_watch.h) - the renderer watches memory from another thread meanwhile.
    struct Writing {
        uint64_t begin, end;
        Writing(uint64_t b, uint64_t e) : begin(b), end(e) { guest_watch::begin_write(begin, end); }
        ~Writing() { guest_watch::end_write(begin, end); }
    } writing(reinterpret_cast<uint64_t>(buf), reinterpret_cast<uint64_t>(buf) + n);
    uint64_t done = 0;
    while (done < n) {
        const unsigned chunk = static_cast<unsigned>(std::min<uint64_t>(n - done, 0x40000000));
        const int r = _read(fd, static_cast<char*>(buf) + done, chunk);
        if (r < 0) return -1;
        if (r == 0) break;
        done += static_cast<uint64_t>(r);
    }
    return static_cast<int64_t>(done);
}
int64_t host_write(int fd, const void* buf, uint64_t n) {
    uint64_t done = 0;
    while (done < n) {
        const unsigned chunk = static_cast<unsigned>(std::min<uint64_t>(n - done, 0x40000000));
        const int r = _write(fd, static_cast<const char*>(buf) + done, chunk);
        if (r < 0) return -1;
        done += static_cast<uint64_t>(r);
    }
    return static_cast<int64_t>(done);
}
int64_t host_seek(int fd, int64_t off, int whence) { return _lseeki64(fd, off, whence); }
int host_truncate(int fd, int64_t len) { return _chsize_s(fd, len) == 0 ? 0 : -1; }
int host_sync(int fd) { return _commit(fd); }
void host_close(int fd) { _close(fd); }
constexpr int kHostRdOnly = _O_RDONLY, kHostWrOnly = _O_WRONLY, kHostRdWr = _O_RDWR, kHostCreat = _O_CREAT,
              kHostTrunc = _O_TRUNC, kHostExcl = _O_EXCL, kHostAppend = _O_APPEND;
#else
int host_open(const fs::path& p, int flags) { return ::open(p.c_str(), flags | O_CLOEXEC, 0666); }
int64_t host_read(int fd, void* buf, uint64_t n) { return ::read(fd, buf, n); }
int64_t host_write(int fd, const void* buf, uint64_t n) { return ::write(fd, buf, n); }
int64_t host_seek(int fd, int64_t off, int whence) { return ::lseek(fd, off, whence); }
int host_truncate(int fd, int64_t len) { return ::ftruncate(fd, len); }
int host_sync(int fd) { return ::fsync(fd); }
void host_close(int fd) { ::close(fd); }
constexpr int kHostRdOnly = O_RDONLY, kHostWrOnly = O_WRONLY, kHostRdWr = O_RDWR, kHostCreat = O_CREAT,
              kHostTrunc = O_TRUNC, kHostExcl = O_EXCL, kHostAppend = O_APPEND;
#endif

void fill_stat(const fs::path& p, bool read_only, KernelStat* st, std::error_code& ec) {
    const auto status = fs::status(p, ec);
    if (ec) return;
    std::memset(st, 0, sizeof *st);
    const bool dir = fs::is_directory(status);
    st->st_ino = fileno_of(p);
    const uint16_t perms = static_cast<uint16_t>((read_only ? 0555 : 0777) & (dir ? 0777 : 0666));
    st->st_mode = static_cast<uint16_t>((dir ? kStatModeDir : kStatModeReg) | perms);
    st->st_nlink = 1;
    st->st_blksize = 0x10000;
    if (!dir) {
        const auto size = fs::file_size(p, ec);
        if (ec) return;
        st->st_size = static_cast<int64_t>(size);
        st->st_blocks = static_cast<int64_t>((size + 511) / 512);
    }
    const auto mtime = fs::last_write_time(p, ec);
    if (ec) return;
    const auto sys = std::chrono::clock_cast<std::chrono::system_clock>(mtime);
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(sys.time_since_epoch()).count();
    KernelTimespec t{ns / 1000000000, ns % 1000000000};
    st->st_atim = st->st_mtim = st->st_ctim = st->st_birthtim = t;
}

}  // namespace

// ---- errno -----------------------------------------------------------------------------------------
namespace {
thread_local int32_t t_errno = 0;

/// POSIX result from an sce result: -1 with errno set, or the value itself.
int64_t posix_result(int64_t sce_result) {
    if (sce_result >= 0) return sce_result;
    t_errno = static_cast<int32_t>(static_cast<uint32_t>(sce_result) & 0xFFFFu);
    return -1;
}

bool is_std_stream(int32_t fd) { return fd == 1 || fd == 2; }
}  // namespace

int32_t* errno_location() { return &t_errno; }

// ---- mount table (native API) --------------------------------------------------------------------
void mount(const std::string& guest_root, const fs::path& host, bool read_only) {
    if (guest_root.size() < 2 || guest_root[0] != '/' || guest_root.find('/', 1) != std::string::npos) {
        throw std::invalid_argument("mount point must look like /name, got '" + guest_root + "'");
    }
    const std::lock_guard<std::mutex> guard(g_mount_lock);
    g_mounts[guest_root] = {host, read_only};
}

void unmount_all() {
    const std::lock_guard<std::mutex> guard(g_mount_lock);
    g_mounts.clear();
}

bool unmount(const std::string& guest_root) {
    const std::lock_guard<std::mutex> guard(g_mount_lock);
    return g_mounts.erase(guest_root) != 0;
}

fs::path translate_path(const char* guest) { return resolve(guest).host; }

// ---- files ----------------------------------------------------------------------------------------
int32_t sceKernelOpen(const char* path, int32_t flags, uint16_t /*mode*/) {
    const Resolved r = resolve(path);
    const int32_t access = flags & kOpenAccessMode;
    const bool writes = access != kOpenReadOnly || (flags & (kOpenCreate | kOpenTruncate | kOpenAppend)) != 0;
    std::error_code ec;
    const bool is_dir = fs::is_directory(r.host, ec);
    if (is_dir || (flags & kOpenDirectory)) {
        if (!is_dir) return static_cast<int32_t>(sce(fs::exists(r.host, ec) ? kENOTDIR : kENOENT));
        if (writes) return static_cast<int32_t>(sce(kEISDIR));
        auto f = std::make_shared<OpenFile>();
        f->is_dir = true;
        f->read_only = r.read_only;
        f->host_path = r.host;
        f->entries.push_back({".", kDirentDir, fileno_of(r.host)});
        f->entries.push_back({"..", kDirentDir, fileno_of(r.host.parent_path())});
        for (const auto& e : fs::directory_iterator(r.host, ec)) {
            const auto u8 = e.path().filename().u8string();
            f->entries.push_back({std::string(reinterpret_cast<const char*>(u8.data()), u8.size()),
                                  static_cast<uint8_t>(e.is_directory() ? kDirentDir : kDirentReg), fileno_of(e.path())});
        }
        if (ec) return static_cast<int32_t>(sce(freebsd_errno(ec)));
        return add_file(std::move(f));
    }
    if (writes && r.read_only) return static_cast<int32_t>(sce(kEROFS));
    int hf = access == kOpenWriteOnly ? kHostWrOnly : access == kOpenReadWrite ? kHostRdWr : kHostRdOnly;
    if (flags & kOpenCreate) hf |= kHostCreat;
    if (flags & kOpenTruncate) hf |= kHostTrunc;
    if (flags & kOpenExclusive) hf |= kHostExcl;
    if (flags & kOpenAppend) hf |= kHostAppend;
    const int fd = host_open(r.host, hf);
    if (fd < 0) return static_cast<int32_t>(sce(freebsd_errno_from_host_errno(errno)));
    auto f = std::make_shared<OpenFile>();
    f->host_fd = fd;
    f->read_only = r.read_only;
    f->host_path = r.host;
    f->append = (flags & kOpenAppend) != 0;
    return add_file(std::move(f));
}

int32_t sceKernelClose(int32_t fd) {
    std::shared_ptr<OpenFile> f;
    {
        const std::lock_guard<std::mutex> guard(g_fd_lock);
        const auto it = g_files.find(fd);
        if (it == g_files.end()) return static_cast<int32_t>(sce(kEBADF));
        f = std::move(it->second);
        g_files.erase(it);
    }
    const std::lock_guard<std::mutex> guard(f->lock);
    if (f->host_fd >= 0) host_close(f->host_fd);
    f->host_fd = -1;
    return PS4_OK;
}

int64_t sceKernelRead(int32_t fd, void* buf, uint64_t n) {
    if (fd == 0) throw std::runtime_error("reading standard input (descriptor 0) is not modelled");
    const auto f = file_for(fd);
    if (f == nullptr) return sce(kEBADF);
    if (f->is_dir) return sce(kEISDIR);
    const std::lock_guard<std::mutex> guard(f->lock);
    const int64_t r = host_read(f->host_fd, buf, n);
    return r < 0 ? sce(freebsd_errno_from_host_errno(errno)) : r;
}

int64_t sceKernelWrite(int32_t fd, const void* buf, uint64_t n) {
    if (is_std_stream(fd)) {
        if (n != 0 && buf == nullptr) return sce(kEINVAL);
        std::FILE* out = fd == 1 ? stdout : stderr;
        const std::size_t written = std::fwrite(buf, 1, static_cast<std::size_t>(n), out);
        std::fflush(out);
        return static_cast<int64_t>(written);
    }
    const auto f = file_for(fd);
    if (f == nullptr) return sce(kEBADF);
    if (f->is_dir) return sce(kEISDIR);
    const std::lock_guard<std::mutex> guard(f->lock);
    const int64_t r = host_write(f->host_fd, buf, n);
    return r < 0 ? sce(freebsd_errno_from_host_errno(errno)) : r;
}

int64_t sceKernelPread(int32_t fd, void* buf, uint64_t n, int64_t offset) {
    const auto f = file_for(fd);
    if (f == nullptr) return sce(kEBADF);
    if (f->is_dir) return sce(kEISDIR);
    if (offset < 0) return sce(kEINVAL);
    const std::lock_guard<std::mutex> guard(f->lock);  // the file position is restored below
    const int64_t saved = host_seek(f->host_fd, 0, 1);
    if (host_seek(f->host_fd, offset, 0) < 0) return sce(freebsd_errno_from_host_errno(errno));
    const int64_t r = host_read(f->host_fd, buf, n);
    const int err = errno;
    host_seek(f->host_fd, saved, 0);
    return r < 0 ? sce(freebsd_errno_from_host_errno(err)) : r;
}

int64_t sceKernelPwrite(int32_t fd, const void* buf, uint64_t n, int64_t offset) {
    const auto f = file_for(fd);
    if (f == nullptr) return sce(kEBADF);
    if (f->is_dir) return sce(kEISDIR);
    if (offset < 0) return sce(kEINVAL);
    const std::lock_guard<std::mutex> guard(f->lock);
    const int64_t saved = host_seek(f->host_fd, 0, 1);
    if (host_seek(f->host_fd, offset, 0) < 0) return sce(freebsd_errno_from_host_errno(errno));
    const int64_t r = host_write(f->host_fd, buf, n);
    const int err = errno;
    host_seek(f->host_fd, saved, 0);
    return r < 0 ? sce(freebsd_errno_from_host_errno(err)) : r;
}

int64_t sceKernelLseek(int32_t fd, int64_t offset, int32_t whence) {
    const auto f = file_for(fd);
    if (f == nullptr) return sce(kEBADF);
    if (whence < 0 || whence > 2) return sce(kEINVAL);
    const std::lock_guard<std::mutex> guard(f->lock);
    if (f->is_dir) {
        if (whence != 0 || offset < 0) return sce(kEINVAL);
        f->next_entry = static_cast<std::size_t>(offset);  // directory position = entry index
        return offset;
    }
    const int64_t r = host_seek(f->host_fd, offset, whence);
    return r < 0 ? sce(freebsd_errno_from_host_errno(errno)) : r;
}

int32_t sceKernelFsync(int32_t fd) {
    const auto f = file_for(fd);
    if (f == nullptr) return static_cast<int32_t>(sce(kEBADF));
    if (f->is_dir) return PS4_OK;  // nothing buffered for a directory listing
    const std::lock_guard<std::mutex> guard(f->lock);
    return host_sync(f->host_fd) == 0 ? PS4_OK : static_cast<int32_t>(sce(freebsd_errno_from_host_errno(errno)));
}

int32_t sceKernelFtruncate(int32_t fd, int64_t length) {
    const auto f = file_for(fd);
    if (f == nullptr) return static_cast<int32_t>(sce(kEBADF));
    if (f->is_dir) return static_cast<int32_t>(sce(kEISDIR));
    if (length < 0) return static_cast<int32_t>(sce(kEINVAL));
    const std::lock_guard<std::mutex> guard(f->lock);
    return host_truncate(f->host_fd, length) == 0 ? PS4_OK
                                                   : static_cast<int32_t>(sce(freebsd_errno_from_host_errno(errno)));
}

int32_t sceKernelFstat(int32_t fd, KernelStat* st) {
    const auto f = file_for(fd);
    if (f == nullptr) return static_cast<int32_t>(sce(kEBADF));
    if (st == nullptr) return static_cast<int32_t>(sce(kEINVAL));
    std::error_code ec;
    fill_stat(f->host_path, f->read_only, st, ec);
    return ec ? static_cast<int32_t>(sce(freebsd_errno(ec))) : PS4_OK;
}

int32_t sceKernelGetdirentries(int32_t fd, char* buf, int32_t nbytes, int64_t* basep) {
    const auto f = file_for(fd);
    if (f == nullptr) return static_cast<int32_t>(sce(kEBADF));
    if (!f->is_dir) return static_cast<int32_t>(sce(kENOTDIR));
    if (buf == nullptr || nbytes < 0) return static_cast<int32_t>(sce(kEINVAL));
    const std::lock_guard<std::mutex> guard(f->lock);
    if (basep != nullptr) *basep = static_cast<int64_t>(f->next_entry);
    int32_t used = 0;
    while (f->next_entry < f->entries.size()) {
        const DirEntry& e = f->entries[f->next_entry];
        const std::size_t namlen = std::min<std::size_t>(e.name.size(), 255);
        const auto reclen = static_cast<uint16_t>((8 + namlen + 1 + 3) & ~std::size_t{3});
        if (used + reclen > nbytes) {
            if (used == 0) return static_cast<int32_t>(sce(kEINVAL));  // buffer too small for one entry
            break;
        }
        char* rec = buf + used;
        std::memset(rec, 0, reclen);
        std::memcpy(rec + 0, &e.fileno, 4);
        std::memcpy(rec + 4, &reclen, 2);
        rec[6] = static_cast<char>(e.type);
        rec[7] = static_cast<char>(namlen);
        std::memcpy(rec + 8, e.name.data(), namlen);
        used += reclen;
        ++f->next_entry;
    }
    return used;
}

// ---- paths --------------------------------------------------------------------------------------
int32_t sceKernelStat(const char* path, KernelStat* st) {
    if (st == nullptr) return static_cast<int32_t>(sce(kEINVAL));
    const Resolved r = resolve(path);
    std::error_code ec;
    fill_stat(r.host, r.read_only, st, ec);
    return ec ? static_cast<int32_t>(sce(freebsd_errno(ec))) : PS4_OK;
}

int32_t sceKernelMkdir(const char* path, uint16_t /*mode*/) {
    const Resolved r = resolve(path);
    if (r.read_only) return static_cast<int32_t>(sce(kEROFS));
    std::error_code ec;
    if (fs::exists(r.host, ec)) return static_cast<int32_t>(sce(kEEXIST));
    if (!fs::is_directory(r.host.parent_path(), ec)) return static_cast<int32_t>(sce(kENOENT));
    fs::create_directory(r.host, ec);
    return ec ? static_cast<int32_t>(sce(freebsd_errno(ec))) : PS4_OK;
}

int32_t sceKernelRmdir(const char* path) {
    const Resolved r = resolve(path);
    if (r.read_only) return static_cast<int32_t>(sce(kEROFS));
    std::error_code ec;
    if (!fs::exists(r.host, ec)) return static_cast<int32_t>(sce(kENOENT));
    if (!fs::is_directory(r.host, ec)) return static_cast<int32_t>(sce(kENOTDIR));
    if (!fs::is_empty(r.host, ec)) return static_cast<int32_t>(sce(kENOTEMPTY));
    fs::remove(r.host, ec);
    return ec ? static_cast<int32_t>(sce(freebsd_errno(ec))) : PS4_OK;
}

int32_t sceKernelUnlink(const char* path) {
    const Resolved r = resolve(path);
    if (r.read_only) return static_cast<int32_t>(sce(kEROFS));
    std::error_code ec;
    if (!fs::exists(r.host, ec)) return static_cast<int32_t>(sce(kENOENT));
    if (fs::is_directory(r.host, ec)) return static_cast<int32_t>(sce(kEPERM));  // FreeBSD: unlink(dir)
    fs::remove(r.host, ec);
    return ec ? static_cast<int32_t>(sce(freebsd_errno(ec))) : PS4_OK;
}

int32_t sceKernelRename(const char* from, const char* to) {
    const Resolved a = resolve(from), b = resolve(to);
    if (a.read_only || b.read_only) return static_cast<int32_t>(sce(kEROFS));
    std::error_code ec;
    if (!fs::exists(a.host, ec)) return static_cast<int32_t>(sce(kENOENT));
    fs::rename(a.host, b.host, ec);
    return ec ? static_cast<int32_t>(sce(freebsd_errno(ec))) : PS4_OK;
}

int32_t sceKernelTruncate(const char* path, int64_t length) {
    const Resolved r = resolve(path);
    if (r.read_only) return static_cast<int32_t>(sce(kEROFS));
    if (length < 0) return static_cast<int32_t>(sce(kEINVAL));
    std::error_code ec;
    if (fs::is_directory(r.host, ec)) return static_cast<int32_t>(sce(kEISDIR));
    fs::resize_file(r.host, static_cast<std::uintmax_t>(length), ec);
    return ec ? static_cast<int32_t>(sce(freebsd_errno(ec))) : PS4_OK;
}

int64_t posix_read(int32_t fd, void* buf, uint64_t n) { return posix_result(sceKernelRead(fd, buf, n)); }
int64_t posix_write(int32_t fd, const void* buf, uint64_t n) { return posix_result(sceKernelWrite(fd, buf, n)); }
int32_t posix_stat(const char* path, KernelStat* st) {
    return static_cast<int32_t>(posix_result(sceKernelStat(path, st)));
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------------------------
namespace k = ps4::libkernel;

extern "C" {

PS4_API int32_t* PS4_SYSV_ABI ps4___error(void) { return ps4::guest_call<&k::errno_location>("__error"); }
PS4_REGISTER_NID("9BcDykPmo1I", "__error", ps4___error);

PS4_API int64_t PS4_SYSV_ABI ps4__read(int32_t fd, void* buf, uint64_t n) {
    return ps4::guest_call<&k::posix_read>("_read", fd, buf, n);
}
PS4_REGISTER_NID("DRuBt2pvICk", "_read", ps4__read);

PS4_API int64_t PS4_SYSV_ABI ps4__write(int32_t fd, const void* buf, uint64_t n) {
    return ps4::guest_call<&k::posix_write>("_write", fd, buf, n);
}
PS4_REGISTER_NID("FxVZqBAA7ks", "_write", ps4__write);

PS4_API int32_t PS4_SYSV_ABI ps4_stat(const char* path, k::KernelStat* st) {
    return ps4::guest_call<&k::posix_stat>("stat", path, st);
}
PS4_REGISTER_NID("E6ao34wPw+U", "stat", ps4_stat);

PS4_API int32_t PS4_SYSV_ABI sceKernelOpen(const char* path, int32_t flags, uint16_t mode) {
    return ps4::guest_call<&k::sceKernelOpen>("sceKernelOpen", path, flags, mode);
}
PS4_REGISTER_NID("1G3lF1Gg1k8", "sceKernelOpen", sceKernelOpen);

PS4_API int32_t PS4_SYSV_ABI sceKernelClose(int32_t fd) { return ps4::guest_call<&k::sceKernelClose>("sceKernelClose", fd); }
PS4_REGISTER_NID("UK2Tl2DWUns", "sceKernelClose", sceKernelClose);

PS4_API int64_t PS4_SYSV_ABI sceKernelRead(int32_t fd, void* buf, uint64_t n) {
    return ps4::guest_call<&k::sceKernelRead>("sceKernelRead", fd, buf, n);
}
PS4_REGISTER_NID("Cg4srZ6TKbU", "sceKernelRead", sceKernelRead);

PS4_API int64_t PS4_SYSV_ABI sceKernelWrite(int32_t fd, const void* buf, uint64_t n) {
    return ps4::guest_call<&k::sceKernelWrite>("sceKernelWrite", fd, buf, n);
}
PS4_REGISTER_NID("4wSze92BhLI", "sceKernelWrite", sceKernelWrite);

PS4_API int64_t PS4_SYSV_ABI sceKernelPread(int32_t fd, void* buf, uint64_t n, int64_t offset) {
    return ps4::guest_call<&k::sceKernelPread>("sceKernelPread", fd, buf, n, offset);
}
PS4_REGISTER_NID("+r3rMFwItV4", "sceKernelPread", sceKernelPread);

PS4_API int64_t PS4_SYSV_ABI sceKernelPwrite(int32_t fd, const void* buf, uint64_t n, int64_t offset) {
    return ps4::guest_call<&k::sceKernelPwrite>("sceKernelPwrite", fd, buf, n, offset);
}
PS4_REGISTER_NID("nKWi-N2HBV4", "sceKernelPwrite", sceKernelPwrite);

PS4_API int64_t PS4_SYSV_ABI sceKernelLseek(int32_t fd, int64_t offset, int32_t whence) {
    return ps4::guest_call<&k::sceKernelLseek>("sceKernelLseek", fd, offset, whence);
}
PS4_REGISTER_NID("oib76F-12fk", "sceKernelLseek", sceKernelLseek);

PS4_API int32_t PS4_SYSV_ABI sceKernelFsync(int32_t fd) { return ps4::guest_call<&k::sceKernelFsync>("sceKernelFsync", fd); }
PS4_REGISTER_NID("fTx66l5iWIA", "sceKernelFsync", sceKernelFsync);

PS4_API int32_t PS4_SYSV_ABI sceKernelFtruncate(int32_t fd, int64_t length) {
    return ps4::guest_call<&k::sceKernelFtruncate>("sceKernelFtruncate", fd, length);
}
PS4_REGISTER_NID("VW3TVZiM4-E", "sceKernelFtruncate", sceKernelFtruncate);

PS4_API int32_t PS4_SYSV_ABI sceKernelFstat(int32_t fd, k::KernelStat* st) {
    return ps4::guest_call<&k::sceKernelFstat>("sceKernelFstat", fd, st);
}
PS4_REGISTER_NID("kBwCPsYX-m4", "sceKernelFstat", sceKernelFstat);

PS4_API int32_t PS4_SYSV_ABI sceKernelGetdirentries(int32_t fd, char* buf, int32_t nbytes, int64_t* basep) {
    return ps4::guest_call<&k::sceKernelGetdirentries>("sceKernelGetdirentries", fd, buf, nbytes, basep);
}
PS4_REGISTER_NID("taRWhTJFTgE", "sceKernelGetdirentries", sceKernelGetdirentries);

PS4_API int32_t PS4_SYSV_ABI sceKernelStat(const char* path, k::KernelStat* st) {
    return ps4::guest_call<&k::sceKernelStat>("sceKernelStat", path, st);
}
PS4_REGISTER_NID("eV9wAD2riIA", "sceKernelStat", sceKernelStat);

PS4_API int32_t PS4_SYSV_ABI sceKernelMkdir(const char* path, uint16_t mode) {
    return ps4::guest_call<&k::sceKernelMkdir>("sceKernelMkdir", path, mode);
}
PS4_REGISTER_NID("1-LFLmRFxxM", "sceKernelMkdir", sceKernelMkdir);

PS4_API int32_t PS4_SYSV_ABI sceKernelRmdir(const char* path) {
    return ps4::guest_call<&k::sceKernelRmdir>("sceKernelRmdir", path);
}
PS4_REGISTER_NID("naInUjYt3so", "sceKernelRmdir", sceKernelRmdir);

PS4_API int32_t PS4_SYSV_ABI sceKernelUnlink(const char* path) {
    return ps4::guest_call<&k::sceKernelUnlink>("sceKernelUnlink", path);
}
PS4_REGISTER_NID("AUXVxWeJU-A", "sceKernelUnlink", sceKernelUnlink);

PS4_API int32_t PS4_SYSV_ABI sceKernelRename(const char* from, const char* to) {
    return ps4::guest_call<&k::sceKernelRename>("sceKernelRename", from, to);
}
PS4_REGISTER_NID("52NcYU9+lEo", "sceKernelRename", sceKernelRename);

PS4_API int32_t PS4_SYSV_ABI sceKernelTruncate(const char* path, int64_t length) {
    return ps4::guest_call<&k::sceKernelTruncate>("sceKernelTruncate", path, length);
}
PS4_REGISTER_NID("WlyEA-sLDf0", "sceKernelTruncate", sceKernelTruncate);

}  // extern "C"
