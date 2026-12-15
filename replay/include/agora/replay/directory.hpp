#pragma once
// The file operations a journal needs, and nothing more. One Directory is one
// journal. Implementations: the operating system (open_directory) and a
// fault-injecting simulation (tests/support/sim_directory.hpp).
//
// Every call reports failure by returning false or null; none throws for an
// I/O error. After any failure the caller must assume the operation may have
// happened partly.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace agora::replay {

class AppendFile {
 public:
  virtual ~AppendFile() = default;
  // Writes all the bytes at the end of the file, or fails.
  [[nodiscard]] virtual bool append(std::span<const std::uint8_t> bytes) = 0;
  // Returns true only once the OS reports the file's data, and the size needed
  // to read it, flushed to the device.
  [[nodiscard]] virtual bool sync() = 0;
};

class Directory {
 public:
  virtual ~Directory() = default;
  [[nodiscard]] virtual bool list(std::vector<std::string>& names) = 0;  // files only, sorted
  [[nodiscard]] virtual bool read(const std::string& name, std::vector<std::uint8_t>& out) = 0;
  // A new empty file. Fails if the name exists.
  [[nodiscard]] virtual std::unique_ptr<AppendFile> create(const std::string& name) = 0;
  // An existing file, positioned at its end.
  [[nodiscard]] virtual std::unique_ptr<AppendFile> open_append(const std::string& name) = 0;
  // Gives a finished, synced and closed file its final name, and makes the
  // name itself durable where the platform offers a way. Fails if `to` exists.
  [[nodiscard]] virtual bool publish(const std::string& from, const std::string& to) = 0;
  // Shortens the file and syncs it.
  [[nodiscard]] virtual bool truncate(const std::string& name, std::uint64_t size) = 0;
  // Writes the bytes from `offset` on again, unchanged, and syncs. After a
  // failed sync an OS may keep data readable yet consider it written, so that
  // a later sync succeeds without it. Writing it again makes that sync real.
  // A crash part way is harmless: old and new bytes are the same.
  [[nodiscard]] virtual bool rewrite(const std::string& name, std::uint64_t offset) = 0;
  [[nodiscard]] virtual bool remove(const std::string& name) = 0;
};

// Opens (creating if needed) a directory on disk and locks it: a second open
// of the same directory, from this or any process, fails until this one is
// destroyed or its process ends. Null on failure, with the reason in `error`.
[[nodiscard]] std::unique_ptr<Directory> open_directory(const std::string& path, std::string& error);

}  // namespace agora::replay
