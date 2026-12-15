// Directory on Linux and macOS. Compiled only there; see directory_win32.cpp.
// Page names in comments are man pages: man7.org for Linux, Apple's for macOS.
//
// EINTR: a call is repeated only where repeating it cannot do harm. Reads and
// writes carry an explicit offset, so a repeat covers the same bytes. A sync is
// never repeated, not even after EINTR (fsync(2) lists it without saying what
// was flushed), so a signal handler that interrupts one makes it fail.

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <system_error>
#include <utility>

#include "agora/replay/directory.hpp"

namespace agora::replay {
namespace {

static_assert(sizeof(off_t) == 8, "journal files need 64-bit offsets");

// Per-call transfer limit: Linux write(2) moves at most 0x7ffff000 bytes, and
// Apple's write(2) fails outright above INT_MAX.
constexpr std::size_t kMaxTransfer = std::size_t{1} << 30;

class Fd {
 public:
  explicit Fd(int fd) noexcept : fd_(fd) {}
  Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  Fd& operator=(Fd&&) = delete;
  ~Fd() {
    if (fd_ >= 0) ::close(fd_);
  }
  [[nodiscard]] bool valid() const noexcept { return fd_ >= 0; }
  [[nodiscard]] int get() const noexcept { return fd_; }
  void release() noexcept { fd_ = -1; }

 private:
  int fd_;
};

class DirStream {
 public:
  explicit DirStream(DIR* d) noexcept : d_(d) {}
  DirStream(const DirStream&) = delete;
  DirStream& operator=(const DirStream&) = delete;
  ~DirStream() {
    if (d_ != nullptr) ::closedir(d_);
  }
  [[nodiscard]] bool valid() const noexcept { return d_ != nullptr; }
  [[nodiscard]] DIR* get() const noexcept { return d_; }

 private:
  DIR* d_;
};

std::string describe(const char* what, int code) {
  return std::string(what) + ": " + std::system_category().message(code);
}

// Any case, because a file system may ignore case (macOS volumes often do) and
// "lock" would then open the lock file. The same rule on every platform.
bool is_lock_name(const std::string& name) {
  const std::string lock = "LOCK";
  return std::equal(name.begin(), name.end(), lock.begin(), lock.end(), [](char a, char b) {
    return (a >= 'a' && a <= 'z' ? static_cast<char>(a - 'a' + 'A') : a) == b;
  });
}

// A backslash is legal here, but it is a separator on Windows; refusing it
// keeps a journal usable on both.
bool plain_name(const std::string& name) {
  return !name.empty() && name != "." && name != ".." && !is_lock_name(name) &&
         name.find_first_of(std::string("/\\\0", 3)) == std::string::npos;
}

// Flushes a file's data and the size needed to read it.
//
// Linux, fsync(2): fdatasync also flushes the metadata needed to read the data
// back, a changed size included. fsync is described as "writing through or
// flushing a disk cache if present"; old kernels and lesser-used file systems
// may not do so.
//
// macOS, fsync(2): after fsync the drive may still hold the data in its cache
// and write it out of order; fcntl(F_FULLFSYNC) asks the drive to flush too.
// fcntl(2) lists the file systems that implement it. If it fails, so do we:
// falling back to fsync would report more than was done.
bool flush_data(const Fd& file) {
#if defined(__APPLE__)
  return ::fcntl(file.get(), F_FULLFSYNC, 0) != -1;
#else
  return ::fdatasync(file.get()) == 0;
#endif
}

// Flushes a directory's entries. Linux fsync(2): syncing a file does not
// necessarily put its directory entry on disk; that needs an fsync on a
// descriptor for the directory. Apple's fsync(2) and fcntl(2) do not mention
// directories, so on macOS this is a best effort, not a documented promise.
bool flush_directory(const Fd& dir) {
#if defined(__APPLE__)
  return ::fcntl(dir.get(), F_FULLFSYNC, 0) != -1;
#else
  return ::fsync(dir.get()) == 0;
#endif
}

// Repeating open after EINTR is safe: at worst an exclusive create then reports
// that the file exists. Callers pass O_NONBLOCK for files: it has no effect on
// a regular file (open(2)) and keeps a FIFO of that name from blocking us.
Fd open_at(int dir, const char* name, int flags, int mode = 0) {
  int fd = -1;
  do {
    fd = ::openat(dir, name, flags | O_CLOEXEC, mode);
  } while (fd < 0 && errno == EINTR);
  return Fd(fd);
}

bool regular_size(const Fd& file, std::uint64_t& size) {
  struct stat st {};
  if (::fstat(file.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) return false;
  size = static_cast<std::uint64_t>(st.st_size);
  return true;
}

class PosixAppendFile final : public AppendFile {
 public:
  PosixAppendFile(Fd file, std::uint64_t size) noexcept : file_(std::move(file)), size_(size) {}

  // pwrite at a tracked offset rather than O_APPEND: Apple's write(2) says only
  // that EINTR means the write was interrupted "before it could be completed",
  // so a repeated O_APPEND write might duplicate bytes. This one overwrites
  // them. (The file must not be opened with O_APPEND: the BUGS section of
  // pwrite(2) says Linux then ignores the offset.)
  bool append(std::span<const std::uint8_t> bytes) override {
    while (!failed_ && !bytes.empty()) {
      const std::size_t want = std::min(bytes.size(), kMaxTransfer);
      if (size_ > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) - want) {
        failed_ = true;
        break;
      }
      const ssize_t wrote = ::pwrite(file_.get(), bytes.data(), want, static_cast<off_t>(size_));
      if (wrote < 0 && errno == EINTR) continue;
      if (wrote <= 0) {
        failed_ = true;
        break;
      }
      size_ += static_cast<std::uint64_t>(wrote);
      bytes = bytes.subspan(static_cast<std::size_t>(wrote));
    }
    return !failed_;
  }

  bool sync() override {
    if (!failed_ && !flush_data(file_)) failed_ = true;
    return !failed_;
  }

 private:
  Fd file_;
  std::uint64_t size_;
  // Sticky: after a failed write or sync the state on disk is unknown, and a
  // later sync that succeeds would not prove the earlier data was written.
  bool failed_ = false;
};

class PosixDirectory final : public Directory {
 public:
  // Closing the last descriptor for the lock's open file releases it (flock(2)).
  PosixDirectory(Fd dir, Fd lock) noexcept : dir_(std::move(dir)), lock_(std::move(lock)) {}

  bool list(std::vector<std::string>& names) override {
    names.clear();
    if (!list_into(names)) {
      names.clear();
      return false;
    }
    std::sort(names.begin(), names.end());
    return true;
  }

  bool read(const std::string& name, std::vector<std::uint8_t>& out) override {
    out.clear();
    if (!read_into(name, out)) {
      out.clear();
      return false;
    }
    return true;
  }

  std::unique_ptr<AppendFile> create(const std::string& name) override {
    if (!plain_name(name)) return nullptr;
    // open(2): with O_CREAT, O_EXCL fails if the name exists.
    Fd file = open_at(dir_.get(), name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NONBLOCK, 0644);
    if (!file.valid() || !flush_directory(dir_)) return nullptr;
    return std::make_unique<PosixAppendFile>(std::move(file), 0);
  }

  std::unique_ptr<AppendFile> open_append(const std::string& name) override {
    if (!plain_name(name)) return nullptr;
    Fd file = open_at(dir_.get(), name.c_str(), O_WRONLY | O_NONBLOCK);
    std::uint64_t size = 0;
    if (!file.valid() || !regular_size(file, size)) return nullptr;
    return std::make_unique<PosixAppendFile>(std::move(file), size);
  }

  bool publish(const std::string& from, const std::string& to) override {
    if (!plain_name(from) || !plain_name(to)) return false;
    struct stat st {};
    if (::fstatat(dir_.get(), from.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) return false;
    return move_without_overwrite(from.c_str(), to.c_str()) && flush_directory(dir_);
  }

  bool truncate(const std::string& name, std::uint64_t size) override {
    if (!plain_name(name)) return false;
    const Fd file = open_at(dir_.get(), name.c_str(), O_WRONLY | O_NONBLOCK);
    std::uint64_t current = 0;
    if (!file.valid() || !regular_size(file, current) || size > current) return false;
    int rc = 0;
    do {  // repeating with the same size is harmless
      rc = ::ftruncate(file.get(), static_cast<off_t>(size));
    } while (rc != 0 && errno == EINTR);
    return rc == 0 && flush_data(file);
  }

  bool rewrite(const std::string& name, std::uint64_t offset) override {
    std::vector<std::uint8_t> bytes;
    if (!read_into(name, bytes) || offset > bytes.size()) return false;
    Fd file = open_at(dir_.get(), name.c_str(), O_WRONLY | O_NONBLOCK);
    if (!file.valid()) return false;
    PosixAppendFile out(std::move(file), offset);
    return out.append(std::span<const std::uint8_t>(bytes).subspan(static_cast<std::size_t>(offset))) && out.sync();
  }

  bool remove(const std::string& name) override {
    return plain_name(name) && ::unlinkat(dir_.get(), name.c_str(), 0) == 0 && flush_directory(dir_);
  }

 private:
  // Plain rename is not usable: it replaces an existing target (rename(2)).
  bool move_without_overwrite(const char* from, const char* to) const {
#if defined(__linux__)
    // rename(2): RENAME_NOREPLACE fails with EEXIST if the target exists, and
    // with EINVAL where the file system does not support the flag. ENOSYS is a
    // kernel without the call. Only those two mean "try the other way".
    if (::renameat2(dir_.get(), from, dir_.get(), to, RENAME_NOREPLACE) == 0) return true;
    if (errno != EINVAL && errno != ENOSYS) return false;
#endif
    // link(2) never overwrites. Between the two calls, and after a crash there,
    // the same file has both names. A file system without hard links makes this
    // fail. The flag changes nothing for `from`, which is no symbolic link, but
    // Apple's link(2) says some file systems refuse linkat without it.
    return ::linkat(dir_.get(), from, dir_.get(), to, AT_SYMLINK_FOLLOW) == 0 && ::unlinkat(dir_.get(), from, 0) == 0;
  }

  // Reports everything that is not a directory, so that an unexpected entry is
  // seen by the caller (and refused when opened) instead of silently missing.
  bool list_into(std::vector<std::string>& names) const {
    // A fresh open, because duplicates of dir_ would share one read position.
    Fd fd = open_at(dir_.get(), ".", O_RDONLY | O_DIRECTORY);
    if (!fd.valid()) return false;
    const DirStream stream(::fdopendir(fd.get()));
    if (!stream.valid()) return false;
    fd.release();  // now owned by the stream
    for (;;) {
      errno = 0;  // readdir(3): the only way to tell an error from the end
      const struct dirent* entry = ::readdir(stream.get());
      if (entry == nullptr) return errno == 0;
      std::string name = entry->d_name;
      if (name == "." || name == ".." || is_lock_name(name)) continue;
      struct stat st {};
      if (::fstatat(dir_.get(), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return false;
      if (!S_ISDIR(st.st_mode)) names.push_back(std::move(name));
    }
  }

  bool read_into(const std::string& name, std::vector<std::uint8_t>& out) const {
    if (!plain_name(name)) return false;
    const Fd file = open_at(dir_.get(), name.c_str(), O_RDONLY | O_NONBLOCK);
    std::uint64_t size = 0;
    if (!file.valid() || !regular_size(file, size) || size > out.max_size()) return false;
    out.resize(static_cast<std::size_t>(size));
    for (std::size_t done = 0; done < out.size();) {
      const std::size_t want = std::min(out.size() - done, kMaxTransfer);
      const ssize_t got = ::pread(file.get(), out.data() + done, want, static_cast<off_t>(done));
      if (got < 0 && errno == EINTR) continue;
      if (got <= 0) return false;  // zero: the file shrank under us
      done += static_cast<std::size_t>(got);
    }
    return true;
  }

  Fd dir_;  // every name is resolved against this, not against a path
  Fd lock_;
};

// Makes the directory's own name durable. ".." is asked of the directory itself,
// which is right for relative paths and symbolic links too. A mount point is
// skipped: its name is not an entry that its file system could lose.
bool flush_parent(const Fd& dir) {
  const Fd parent = open_at(dir.get(), "..", O_RDONLY | O_DIRECTORY);
  struct stat here {};
  struct stat above {};
  if (!parent.valid() || ::fstat(dir.get(), &here) != 0 || ::fstat(parent.get(), &above) != 0) return false;
  return here.st_dev != above.st_dev || flush_directory(parent);
}

}  // namespace

std::unique_ptr<Directory> open_directory(const std::string& path, std::string& error) {
  error.clear();
  if (path.empty() || path.find('\0') != std::string::npos) {
    error = "directory path is empty or contains a null character";
    return nullptr;
  }
  // Only the last component is created; a missing parent is an error.
  if (::mkdir(path.c_str(), 0755) != 0 && errno != EEXIST) {
    error = describe("cannot create directory", errno);
    return nullptr;
  }
  Fd dir = open_at(AT_FDCWD, path.c_str(), O_RDONLY | O_DIRECTORY);
  if (!dir.valid()) {
    error = describe("cannot open directory", errno);
    return nullptr;
  }

  // Opened for writing because flock(2) requires that for an exclusive lock over
  // NFS. Never removed: a later opener must find the same file.
  Fd lock = open_at(dir.get(), "LOCK", O_RDWR | O_CREAT | O_NONBLOCK, 0644);
  if (!lock.valid()) {
    error = describe("cannot open LOCK", errno);
    return nullptr;
  }
  // flock(2): the lock belongs to this open of the file, so a second open is
  // refused even in the same process, and it goes when the last descriptor is
  // closed. A forked child shares the descriptor until it execs or exits, and
  // so keeps the lock that long.
  if (::flock(lock.get(), LOCK_EX | LOCK_NB) != 0) {
    error = describe("cannot lock directory (already open elsewhere?)", errno);
    return nullptr;
  }

  // On every open, not only after mkdir: an earlier process may have died
  // between changing a name and syncing it. We would see that name and build on
  // it, although a power loss could still take it away.
  if (!flush_directory(dir) || !flush_parent(dir)) {
    error = describe("cannot sync directory", errno);
    return nullptr;
  }
  return std::make_unique<PosixDirectory>(std::move(dir), std::move(lock));
}

}  // namespace agora::replay
