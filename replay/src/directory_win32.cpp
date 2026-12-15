// Directory on Windows. Compiled only there; see directory_posix.cpp for the
// rest. Page names in comments are learn.microsoft.com Win32 API pages.
//
// What the documentation does not give us: a way to make a directory entry
// durable on its own. No page read for this file describes one, so create(),
// remove() and the creation of the directory itself carry no durability claim.
// Only publish() does, through MOVEFILE_WRITE_THROUGH.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <limits>
#include <system_error>
#include <utility>

#include "agora/replay/directory.hpp"

namespace agora::replay {
namespace {

// Per-call transfer limit; WriteFile and ReadFile take a DWORD count.
constexpr std::size_t kMaxTransfer = std::size_t{1} << 30;

class Handle {
 public:
  explicit Handle(HANDLE h) noexcept : h_(h) {}
  Handle(Handle&& other) noexcept : h_(std::exchange(other.h_, INVALID_HANDLE_VALUE)) {}
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  Handle& operator=(Handle&&) = delete;
  ~Handle() {
    if (valid()) ::CloseHandle(h_);
  }
  [[nodiscard]] bool valid() const noexcept { return h_ != INVALID_HANDLE_VALUE; }
  [[nodiscard]] HANDLE get() const noexcept { return h_; }

 private:
  HANDLE h_;
};

class FindHandle {
 public:
  explicit FindHandle(HANDLE h) noexcept : h_(h) {}
  FindHandle(const FindHandle&) = delete;
  FindHandle& operator=(const FindHandle&) = delete;
  ~FindHandle() {
    if (valid()) ::FindClose(h_);
  }
  [[nodiscard]] bool valid() const noexcept { return h_ != INVALID_HANDLE_VALUE; }
  [[nodiscard]] HANDLE get() const noexcept { return h_; }

 private:
  HANDLE h_;
};

std::string describe(const char* what, DWORD code) {
  return std::string(what) + ": " + std::system_category().message(static_cast<int>(code));
}

// Both conversions refuse malformed input instead of substituting characters,
// so two different names can never be mapped to one.
bool to_wide(const std::string& in, std::wstring& out) {
  out.clear();
  if (in.empty() || in.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) return false;
  const int n = static_cast<int>(in.size());
  const int need = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, in.data(), n, nullptr, 0);
  if (need <= 0) return false;
  out.resize(static_cast<std::size_t>(need));
  return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, in.data(), n, out.data(), need) == need;
}
bool to_utf8(const std::wstring& in, std::string& out) {
  out.clear();
  if (in.empty() || in.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) return false;
  const int n = static_cast<int>(in.size());
  const int need = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, in.data(), n, nullptr, 0, nullptr, nullptr);
  if (need <= 0) return false;
  out.resize(static_cast<std::size_t>(need));
  return ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, in.data(), n, out.data(), need, nullptr, nullptr) == need;
}

// Any case: "Naming Files, Paths, and Namespaces" says not to assume case
// sensitivity, and "lock" would open the lock file.
bool is_lock_name(const std::string& name) {
  const std::string lock = "LOCK";
  return std::equal(name.begin(), name.end(), lock.begin(), lock.end(), [](char a, char b) {
    return (a >= 'a' && a <= 'z' ? static_cast<char>(a - 'a' + 'A') : a) == b;
  });
}

// A colon would name an alternate stream of another file (CreateFileW page).
bool plain_name(const std::string& name) {
  return !name.empty() && name != "." && name != ".." && !is_lock_name(name) &&
         name.find_first_of(std::string("/\\:\0", 4)) == std::string::npos;
}

// An absolute path with the \\?\ prefix. The naming page: the prefix disables
// string parsing, so MAX_PATH does not apply and a file name reaches the file
// system exactly as given ("LOCK." does not become "LOCK"). Being absolute, it
// also survives a later change of the current directory.
bool absolute_path(const std::string& path, std::wstring& out, std::string& error) {
  std::wstring wide;
  if (path.find('\0') != std::string::npos || !to_wide(path, wide)) {
    error = "directory path is empty or not valid UTF-8";
    return false;
  }
  DWORD size = ::GetFullPathNameW(wide.c_str(), 0, nullptr, nullptr);
  std::wstring full;
  while (size != 0) {
    full.resize(size);
    const DWORD got = ::GetFullPathNameW(wide.c_str(), size, full.data(), nullptr);
    if (got < size) {  // the length without the terminator, or 0 for failure
      full.resize(got);
      size = got;
      break;
    }
    size = got;  // the current directory became a longer one in between
  }
  if (size == 0) {
    error = describe("cannot resolve directory path", ::GetLastError());
    return false;
  }
  while (!full.empty() && full.back() == L'\\') full.pop_back();
  if (full.starts_with(L"\\\\?\\") || full.starts_with(L"\\\\.\\")) {
    out = full;
  } else if (full.starts_with(L"\\\\")) {
    out = L"\\\\?\\UNC\\" + full.substr(2);
  } else {
    out = L"\\\\?\\" + full;
  }
  return true;
}

// The offset is passed with each call: the WriteFile and ReadFile pages say
// that for a synchronous handle a non-null OVERLAPPED gives the start offset
// and the call still returns only when complete.
OVERLAPPED at_offset(std::uint64_t offset) {
  OVERLAPPED o{};
  o.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFU);
  o.OffsetHigh = static_cast<DWORD>(offset >> 32);
  return o;
}

bool file_size(const Handle& file, std::uint64_t& size) {
  LARGE_INTEGER n{};
  if (!::GetFileSizeEx(file.get(), &n) || n.QuadPart < 0) return false;
  size = static_cast<std::uint64_t>(n.QuadPart);
  return true;
}

// FlushFileBuffers page: writes all the buffered information for the file to
// the device, and needs GENERIC_WRITE. The CreateFileW page names it as the way
// to flush a file's metadata. Neither page promises that this call empties the
// drive's own cache.
bool flush(const Handle& file) { return ::FlushFileBuffers(file.get()) != 0; }

class Win32AppendFile final : public AppendFile {
 public:
  Win32AppendFile(Handle file, std::uint64_t size) noexcept : file_(std::move(file)), size_(size) {}

  bool append(std::span<const std::uint8_t> bytes) override {
    while (!failed_ && !bytes.empty()) {
      const DWORD want = static_cast<DWORD>(std::min(bytes.size(), kMaxTransfer));
      DWORD wrote = 0;
      OVERLAPPED at = at_offset(size_);
      if (!::WriteFile(file_.get(), bytes.data(), want, &wrote, &at) || wrote == 0) {
        failed_ = true;
        break;
      }
      size_ += wrote;
      bytes = bytes.subspan(wrote);
    }
    return !failed_;
  }

  bool sync() override {
    if (!failed_ && !flush(file_)) failed_ = true;
    return !failed_;
  }

 private:
  Handle file_;
  std::uint64_t size_;
  // Sticky: after a failed write or flush the state on disk is unknown, and a
  // later flush that succeeds would not prove the earlier data was written.
  bool failed_ = false;
};

class Win32Directory final : public Directory {
 public:
  Win32Directory(std::wstring path, Handle lock) noexcept : path_(std::move(path)), lock_(std::move(lock)) {}

  ~Win32Directory() override {
    // LockFileEx page: the system also unlocks when the file is closed or the
    // process ends, but after a time that depends on system resources, so it
    // recommends unlocking explicitly.
    OVERLAPPED at = at_offset(0);
    ::UnlockFileEx(lock_.get(), 0, 1, 0, &at);
  }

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
    std::wstring path;
    if (!file_path(name, path)) return nullptr;
    // CREATE_NEW: "only if it does not already exist" (CreateFileW page).
    Handle file = open_for_write(path, CREATE_NEW);
    if (!file.valid()) return nullptr;
    return std::make_unique<Win32AppendFile>(std::move(file), 0);
  }

  std::unique_ptr<AppendFile> open_append(const std::string& name) override {
    std::wstring path;
    if (!file_path(name, path)) return nullptr;
    Handle file = open_for_write(path, OPEN_EXISTING);
    std::uint64_t size = 0;
    if (!file.valid() || !file_size(file, size)) return nullptr;
    return std::make_unique<Win32AppendFile>(std::move(file), size);
  }

  bool publish(const std::string& from, const std::string& to) override {
    std::wstring source;
    std::wstring target;
    if (!file_path(from, source) || !file_path(to, target)) return false;
    const DWORD attributes = ::GetFileAttributesW(source.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
    // Checked first because the page does not say that moving a file onto its
    // own name, or onto one that differs only in case, is refused. Any other
    // existing target is refused by the call itself.
    if (::GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    // MoveFileExW page: with MOVEFILE_WRITE_THROUGH the function "does not
    // return until the file is actually moved on the disk". Replacing a target
    // needs MOVEFILE_REPLACE_EXISTING, and moving by copy and delete needs
    // MOVEFILE_COPY_ALLOWED; we pass neither. The page does not promise
    // atomicity.
    return ::MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
  }

  bool truncate(const std::string& name, std::uint64_t size) override {
    std::wstring path;
    if (!file_path(name, path)) return false;
    const Handle file = open_for_write(path, OPEN_EXISTING);
    std::uint64_t current = 0;
    if (!file.valid() || !file_size(file, current) || size > current) return false;
    FILE_END_OF_FILE_INFO end{};
    end.EndOfFile.QuadPart = static_cast<LONGLONG>(size);
    return ::SetFileInformationByHandle(file.get(), FileEndOfFileInfo, &end, sizeof end) != 0 && flush(file);
  }

  bool rewrite(const std::string& name, std::uint64_t offset) override {
    std::wstring path;
    std::vector<std::uint8_t> bytes;
    if (!file_path(name, path) || !read(name, bytes) || offset > bytes.size()) return false;
    Handle file = open_for_write(path, OPEN_EXISTING);
    if (!file.valid()) return false;
    Win32AppendFile out(std::move(file), offset);
    return out.append(std::span<const std::uint8_t>(bytes).subspan(static_cast<std::size_t>(offset))) && out.sync();
  }

  // DeleteFileW page: fails while another handle without FILE_SHARE_DELETE is
  // open, and says nothing about when the removal reaches the disk.
  bool remove(const std::string& name) override {
    std::wstring path;
    return file_path(name, path) && ::DeleteFileW(path.c_str()) != 0;
  }

 private:
  bool file_path(const std::string& name, std::wstring& out) const {
    std::wstring wide;
    if (!plain_name(name) || !to_wide(name, wide)) return false;
    out = path_ + L'\\' + wide;
    return true;
  }

  // Others may read while we append; a second writer is refused by the OS.
  static Handle open_for_write(const std::wstring& path, DWORD disposition) {
    return Handle(::CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, disposition,
                                FILE_ATTRIBUTE_NORMAL, nullptr));
  }

  bool list_into(std::vector<std::string>& names) const {
    WIN32_FIND_DATAW entry{};
    const FindHandle find(::FindFirstFileW((path_ + L"\\*").c_str(), &entry));
    if (!find.valid()) return false;
    do {
      if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
      std::string name;
      if (!to_utf8(entry.cFileName, name)) return false;  // never hide a file
      if (!is_lock_name(name)) names.push_back(std::move(name));
    } while (::FindNextFileW(find.get(), &entry));
    return ::GetLastError() == ERROR_NO_MORE_FILES;
  }

  bool read_into(const std::string& name, std::vector<std::uint8_t>& out) const {
    std::wstring path;
    if (!file_path(name, path)) return false;
    const Handle file(::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    std::uint64_t size = 0;
    if (!file.valid() || !file_size(file, size) || size > out.max_size()) return false;
    out.resize(static_cast<std::size_t>(size));
    for (std::size_t done = 0; done < out.size();) {
      const DWORD want = static_cast<DWORD>(std::min(out.size() - done, kMaxTransfer));
      DWORD got = 0;
      OVERLAPPED at = at_offset(done);
      // Zero bytes would mean the file shrank under us.
      if (!::ReadFile(file.get(), out.data() + done, want, &got, &at) || got == 0) return false;
      done += got;
    }
    return true;
  }

  std::wstring path_;  // absolute, \\?\ form, no trailing separator
  Handle lock_;
};

}  // namespace

std::unique_ptr<Directory> open_directory(const std::string& path, std::string& error) {
  error.clear();
  std::wstring dir;
  if (!absolute_path(path, dir, error)) return nullptr;

  // Only the last component is created; a missing parent is an error. The
  // trailing separator matters for the root of a drive.
  const std::wstring slashed = dir + L'\\';
  if (!::CreateDirectoryW(slashed.c_str(), nullptr)) {
    const DWORD code = ::GetLastError();
    const DWORD attributes = ::GetFileAttributesW(slashed.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      error = describe("cannot create directory", code);
      return nullptr;
    }
  }

  // Shared for reading and writing so that the lock below, not the open, is
  // what excludes others; not for deletion, so LOCK cannot be replaced while
  // held. The file itself is never removed.
  Handle lock(::CreateFileW((slashed + L"LOCK").c_str(), GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!lock.valid()) {
    error = describe("cannot open LOCK", ::GetLastError());
    return nullptr;
  }
  // LockFileEx page: the lock belongs to this file handle, so a second handle is
  // refused even in the same process, and locking past the end of the (empty)
  // file is not an error.
  OVERLAPPED at = at_offset(0);
  if (!::LockFileEx(lock.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) {
    error = describe("cannot lock directory (already open elsewhere?)", ::GetLastError());
    return nullptr;
  }
  return std::make_unique<Win32Directory>(std::move(dir), std::move(lock));
}

}  // namespace agora::replay
