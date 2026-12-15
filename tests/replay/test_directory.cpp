// The operating-system Directory: naming, appending, publishing, locking.
//
// These tests check what the calls do to a running system. They cannot show that
// anything survives a power loss: if sync() did nothing at all, every test here
// would still pass. Power loss can only be simulated, not tested here.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "agora/replay/directory.hpp"
#include "../framework/test.hpp"

using namespace agora::replay;
using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

namespace {

std::string utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

// A directory of our own under the system's temporary one, removed at the end.
// Declare it before anything that keeps a file or the lock open inside it.
class TempDir {
 public:
  TempDir() {
    static std::atomic<unsigned> counter{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 100; ++attempt) {
      path_ = fs::temp_directory_path() / ("agora-dir-" + std::to_string(stamp) + "-" + std::to_string(counter++));
      if (fs::create_directory(path_)) return;  // false: somebody else has it
    }
    throw std::runtime_error("no unique temporary directory");
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  ~TempDir() {
    std::error_code ignored;
    fs::remove_all(path_, ignored);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

std::unique_ptr<Directory> open_ok(const fs::path& path) {
  std::string error;
  auto dir = open_directory(utf8(path), error);
  if (!dir) FAIL("open_directory: " + error);
  REQUIRE(dir != nullptr);
  CHECK(error.empty());
  return dir;
}

Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }

void write_file(Directory& dir, const std::string& name, const Bytes& content) {
  const auto file = dir.create(name);
  REQUIRE(file != nullptr);
  REQUIRE(file->append(content));
  REQUIRE(file->sync());
}

Bytes read_file(Directory& dir, const std::string& name) {
  Bytes out;
  REQUIRE(dir.read(name, out));
  return out;
}

std::vector<std::string> names_in(Directory& dir) {
  std::vector<std::string> names;
  REQUIRE(dir.list(names));
  return names;
}

}  // namespace

TEST_CASE("directory: appended bytes are read back, also while the file is open") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  // Bytes that a text-mode stream would change or stop at.
  const Bytes tricky{0x00, 0x0A, 0x0D, 0x0A, 0x1A, 0xFF, 0x0D};
  const auto file = dir->create("a");
  REQUIRE(file != nullptr);
  CHECK(read_file(*dir, "a").empty());
  CHECK(file->append(tricky));
  CHECK(file->append({}));
  CHECK(file->append(text("tail")));
  CHECK(file->sync());
  Bytes expected = tricky;
  for (const std::uint8_t b : text("tail")) expected.push_back(b);
  CHECK(read_file(*dir, "a") == expected);
}

TEST_CASE("directory: create refuses an existing name and leaves it alone") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  write_file(*dir, "a", text("first"));
  CHECK(dir->create("a") == nullptr);
  CHECK(read_file(*dir, "a") == text("first"));
}

TEST_CASE("directory: open_append continues at the end") {
  const TempDir tmp;
  {
    const auto dir = open_ok(tmp.path() / "j");
    write_file(*dir, "a", text("one"));
  }
  const auto dir = open_ok(tmp.path() / "j");
  const auto file = dir->open_append("a");
  REQUIRE(file != nullptr);
  CHECK(file->append(text("two")));
  CHECK(file->append(text("three")));
  CHECK(file->sync());
  CHECK(read_file(*dir, "a") == text("onetwothree"));
}

TEST_CASE("directory: publish moves the content to the new name") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  write_file(*dir, "a.tmp", text("content"));
  CHECK(dir->publish("a.tmp", "a"));
  CHECK(names_in(*dir) == std::vector<std::string>{"a"});
  CHECK(read_file(*dir, "a") == text("content"));
}

TEST_CASE("directory: publish never overwrites") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  write_file(*dir, "a", text("old"));
  write_file(*dir, "a.tmp", text("new"));
  CHECK(!dir->publish("a.tmp", "a"));
  CHECK(!dir->publish("a", "a"));  // `to` exists here too
  CHECK((names_in(*dir) == std::vector<std::string>{"a", "a.tmp"}));
  CHECK(read_file(*dir, "a") == text("old"));
  CHECK(read_file(*dir, "a.tmp") == text("new"));
}

TEST_CASE("directory: truncate shortens, and only shortens") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  write_file(*dir, "a", text("0123456789"));
  CHECK(dir->truncate("a", 4));
  CHECK(read_file(*dir, "a") == text("0123"));
  CHECK(!dir->truncate("a", 5));
  CHECK(read_file(*dir, "a") == text("0123"));
  {
    const auto file = dir->open_append("a");
    REQUIRE(file != nullptr);
    CHECK(file->append(text("x")));
  }
  CHECK(read_file(*dir, "a") == text("0123x"));
  CHECK(dir->truncate("a", 0));
  CHECK(read_file(*dir, "a").empty());
}

TEST_CASE("directory: rewrite keeps the content, from any offset within the file") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  write_file(*dir, "a", text("0123456789"));
  for (const std::uint64_t from : {0u, 4u, 10u}) {
    CHECK(dir->rewrite("a", from));
    CHECK(read_file(*dir, "a") == text("0123456789"));
  }
  CHECK(!dir->rewrite("a", 11));
  CHECK(!dir->rewrite("none", 0));
}

TEST_CASE("directory: a removed name is gone and can be used again") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  write_file(*dir, "a", text("x"));
  CHECK(dir->remove("a"));
  CHECK(names_in(*dir).empty());
  CHECK(!dir->remove("a"));
  write_file(*dir, "a", text("y"));
  CHECK(read_file(*dir, "a") == text("y"));
}

TEST_CASE("directory: list is sorted, files only, without LOCK") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  CHECK(names_in(*dir).empty());
  for (const char* name : {"c", "a", "b.tmp", "B", "\xC3\xA9"}) write_file(*dir, name, {});
  fs::create_directory(tmp.path() / "j" / "subdir");
  CHECK(fs::exists(tmp.path() / "j" / "LOCK"));
  std::vector<std::string> names{"stale"};
  CHECK(dir->list(names));
  CHECK((names == std::vector<std::string>{"B", "a", "b.tmp", "c", "\xC3\xA9"}));
}

TEST_CASE("directory: a second open fails until the first is destroyed") {
  const TempDir tmp;
  const fs::path path = tmp.path() / "j";
  auto first = open_ok(path);
  std::string error;
  CHECK(open_directory(utf8(path), error) == nullptr);
  CHECK(!error.empty());
  // The same directory by another spelling.
  CHECK(open_directory(utf8(path / ".." / "j"), error) == nullptr);
  // The failed attempts must not have released the first lock.
  CHECK(open_directory(utf8(path), error) == nullptr);
  write_file(*first, "a", text("still works"));
  first.reset();
  const auto second = open_ok(path);
  CHECK(read_file(*second, "a") == text("still works"));
}

TEST_CASE("directory: names that are not plain file names are refused") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  write_file(*dir, "good", text("x"));
  fs::create_directory(tmp.path() / "j" / "sub");
  const std::vector<std::string> bad{"",       ".",         "..",   "LOCK",        "lock",
                                     "sub/a",  "sub\\a",    "/abs", "../escape",   "..\\escape",
                                     std::string("a\0b", 3)};
  for (const std::string& name : bad) {
    Bytes out;
    CHECK(dir->create(name) == nullptr);
    CHECK(dir->open_append(name) == nullptr);
    CHECK(!dir->read(name, out));
    CHECK(!dir->truncate(name, 0));
    CHECK(!dir->remove(name));
    CHECK(!dir->publish("good", name));
    CHECK(!dir->publish(name, "other"));
  }
  CHECK(names_in(*dir) == std::vector<std::string>{"good"});
  CHECK(fs::exists(tmp.path() / "j" / "LOCK"));
  CHECK(!fs::exists(tmp.path() / "escape"));
}

TEST_CASE("directory: one append of several megabytes") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  Bytes big((std::size_t{5} << 20) + 3);
  std::uint32_t x = 1;
  for (std::uint8_t& b : big) {
    x = x * 1664525U + 1013904223U;
    b = static_cast<std::uint8_t>(x >> 24);
  }
  write_file(*dir, "big", big);
  CHECK(read_file(*dir, "big") == big);
  CHECK_EQ(fs::file_size(tmp.path() / "j" / "big"), big.size());
}

TEST_CASE("directory: non-ASCII path") {
  const TempDir tmp;
  // Escapes keep the test independent of the compiler's source encoding.
  const fs::path path = tmp.path() / fs::path(u8"журнал-é-日本");
  {
    const auto dir = open_ok(path);
    write_file(*dir, "a", text("x"));
  }
  // Seen under that exact name by an independent route, not merely by us.
  CHECK(fs::is_regular_file(path / "a"));
  const auto again = open_ok(path);
  CHECK(read_file(*again, "a") == text("x"));
}

TEST_CASE("directory: missing files are reported") {
  const TempDir tmp;
  const auto dir = open_ok(tmp.path() / "j");
  Bytes out = text("stale");
  CHECK(!dir->read("none", out));
  CHECK(out.empty());
  CHECK(dir->open_append("none") == nullptr);
  CHECK(!dir->truncate("none", 0));
  CHECK(!dir->remove("none"));
  CHECK(!dir->publish("none", "other"));
  CHECK(names_in(*dir).empty());  // nothing was created by asking
}

TEST_CASE("directory: a path that cannot be a directory is reported") {
  const TempDir tmp;
  std::string error;
  CHECK(open_directory("", error) == nullptr);
  CHECK(!error.empty());
  CHECK(open_directory(utf8(tmp.path() / "no" / "such"), error) == nullptr);  // parent missing
  CHECK(!error.empty());
  std::ofstream(tmp.path() / "file") << "x";
  CHECK(open_directory(utf8(tmp.path() / "file"), error) == nullptr);
  CHECK(!error.empty());
}
