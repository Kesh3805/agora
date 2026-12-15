// Kills real processes that are writing a real journal, and recovers it.
//
// Claim tested: no command whose events were released is lost when the process
// writing the journal is killed, and what is recovered is exactly the start of
// what was submitted. Both durability modes that write files are tested.
//
// NOT tested: power loss. Killing a process leaves the operating system and its
// file cache running, so every completed write survives whether or not it was
// synced. If sync() did nothing at all, this program would still pass. Power
// loss is only simulated, in test_recovery.cpp.
//
// The parent starts this same executable as a child, which submits a planned
// sequence of commands and writes one line to a pipe for each release of
// events. The parent kills it once it has read a chosen number of lines. The
// child keeps running until the kill lands, so where exactly it dies varies
// from run to run; what must hold afterwards does not.

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "agora/book/pool_book.hpp"
#include "agora/core/rng.hpp"
#include "agora/replay/journaled_exchange.hpp"
#include "support/journal_run.hpp"

using namespace agora;
using namespace agora::replay;
using agora::testing::Recorded;
using agora::testing::RunSpec;
namespace fs = std::filesystem;
using Book = book::PoolSparseBook;
using Journaled = JournaledExchange<Book>;

namespace {

constexpr std::size_t kKills = 20;           // per durability mode
constexpr std::size_t kMaxLinesToKill = 10;  // lines read after the child's first one
constexpr std::size_t kBatch = 3;
constexpr std::uint64_t kChunkBytes = 8'000;  // a new chunk every few batches

// A child must not run out of commands before it is killed. Each line is padded
// to 512 bytes, so a full pipe stops the child: assuming a pipe of at most 64 KiB,
// it is never further ahead than the pipe and the parent's read buffer can hold.
constexpr std::size_t kLineBytes = 512;
constexpr std::size_t kReadBytes = 4096;
constexpr std::size_t kMaxLinesAhead = ((std::size_t{64} << 10) + kReadBytes) / kLineBytes;
constexpr std::size_t kCommandsPerKill = kBatch * (kMaxLinesToKill + kMaxLinesAhead + 2);
constexpr std::size_t kCommands = kKills * kCommandsPerKill;

// A child that is stuck ends itself, so the parent's read always returns.
constexpr int kChildSeconds = 60;

enum ChildExit : int {
  kOk = 0,
  kUsage = 2,
  kNoDirectory = 3,
  kJournalFailed = 4,
  kWrongState = 5,
  kNoPipe = 6,
  kStuck = 7,
  kNotKilled = 8,
};

// Everything the plan depends on is here, so parent and child agree on it. A
// shorter plan is the start of a longer one.
Recorded make_plan(std::uint64_t seed, DurabilityMode mode, std::size_t commands) {
  RunSpec s;
  s.seed = seed;
  s.commands = commands;
  s.mode = seed % 2 == 0 ? IdempotencyMode::Sequenced : IdempotencyMode::Exact;
  s.dedup_capacity = 2 * kCommands;
  Recorded r = agora::testing::record_run<Book>(s);
  r.meta.durability = mode;
  return r;
}

std::string utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

// Windows may release a dead process's lock a little late (LockFileEx page),
// so a refused open is tried again for about five seconds.
std::unique_ptr<Directory> open_patiently(const std::string& path, std::string& error) {
  for (int attempt = 0;; ++attempt) {
    if (auto d = open_directory(path, error)) return d;
    if (attempt == 250) return nullptr;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

// ---- child -----------------------------------------------------------------

bool write_stdout(const std::string& bytes) {
  std::size_t done = 0;
  while (done < bytes.size()) {
#if defined(_WIN32)
    DWORD wrote = 0;
    if (!::WriteFile(::GetStdHandle(STD_OUTPUT_HANDLE), bytes.data() + done, static_cast<DWORD>(bytes.size() - done),
                     &wrote, nullptr))
      return false;
    done += wrote;
#else
    const ssize_t wrote = ::write(STDOUT_FILENO, bytes.data() + done, bytes.size() - done);
    if (wrote < 0 && errno == EINTR) continue;
    if (wrote <= 0) return false;
    done += static_cast<std::size_t>(wrote);
#endif
  }
  return true;
}

bool report(Seq ingress) {
  std::string line = std::to_string(ingress);
  line.resize(kLineBytes - 1, ' ');
  line += '\n';
  return write_stdout(line);
}

int child_fails(ChildExit code, const std::string& why) {
  std::fprintf(stderr, "child: %s\n", why.c_str());
  return code;
}

// First line: the last command found in the journal. Then one line per release.
int child_main(const std::string& path, std::uint64_t seed, DurabilityMode mode, bool finish) {
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(kChildSeconds));
    std::_Exit(kStuck);
  }).detach();

  // The last child has most of the plan left: larger batches keep it short.
  const BatchLimits limits{finish ? std::size_t{256} : kBatch, std::size_t{1} << 20};
  const WriterOptions wopt{finish ? std::uint64_t{1} << 20 : kChunkBytes};

  std::string error;
  const auto dir = open_patiently(path, error);
  if (!dir) return child_fails(kNoDirectory, error);
  RecoverReport rec;
  auto x = Journaled::open(*dir, rec, {}, wopt, limits);
  if (!x && rec.error == JournalError::NoJournal) {
    x = Journaled::create(dir.get(), make_plan(seed, mode, 1).meta, rec.error, wopt, limits);
    rec.detail = "create";
  }
  if (!x) return child_fails(kJournalFailed, std::string(to_string(rec.error)) + ": " + rec.detail);

  Seq last = x->exchange().commands_processed();
  const auto from = static_cast<std::size_t>(last);
  // No more than this child can need: it is killed long before the full plan ends.
  const Recorded plan = make_plan(seed, mode, finish ? kCommands : from + kCommandsPerKill);
  if (!report(last)) return child_fails(kNoPipe, "cannot write to the pipe");
  std::vector<Event> released;
  for (std::size_t i = from; i <= plan.txns.size(); ++i) {
    if (i == plan.txns.size() && !finish) return child_fails(kNotKilled, "ran out of commands before being killed");
    const JournalError e = i < plan.txns.size() ? x->submit(plan.txns[i].command, released) : x->close(released);
    if (e != JournalError::None)
      return child_fails(kJournalFailed, "at command " + std::to_string(i + 1) + ": " + std::string(to_string(e)));
    if (released.empty()) continue;
    last = released.back().ingress_seq;
    released.clear();
    if (!report(last)) return child_fails(kNoPipe, "cannot write to the pipe");
  }
  const auto state = x->exchange().export_state();
  if (!state || !(*state == plan.final_state)) return child_fails(kWrongState, "final state is not the planned one");
  return kOk;
}

// ---- parent: one child process ---------------------------------------------

struct Ending {
  bool killed = false;  // by us, not by itself
  bool ok = false;      // exit code 0
  std::string text;
};

// Started with `cwd` as its current directory, so that the arguments can stay
// plain ASCII whatever the temporary directory is called.
class Child {
 public:
  Child(const fs::path& cwd, const std::vector<std::string>& args);
  Child(const Child&) = delete;
  Child& operator=(const Child&) = delete;
  ~Child();

  // The next reported number. False at the end of the output. An unfinished
  // last line is dropped: the child had not completed that report.
  bool next(Seq& ingress) {
    for (;;) {
      const std::size_t end = pending_.find('\n');
      if (end != std::string::npos) {
        const char* from = pending_.data();
        const auto got = std::from_chars(from, from + end, ingress);
        if (got.ec != std::errc{} || *got.ptr != ' ') throw std::runtime_error("unreadable line from the child");
        pending_.erase(0, end + 1);
        return true;
      }
      char buffer[kReadBytes];
      const std::size_t n = read_some(buffer, sizeof buffer);
      if (n == 0) return false;
      pending_.append(buffer, n);
    }
  }
  // Has no effect if the child has already ended; wait() then shows how.
  void kill();
  // Call only after kill(), or once next() has returned false.
  Ending wait();

 private:
  std::size_t read_some(char* buffer, std::size_t size);  // 0 at the end

  std::string pending_;
#if defined(_WIN32)
  HANDLE process_ = nullptr;
  HANDLE read_ = nullptr;
#else
  pid_t pid_ = -1;
  int read_ = -1;
#endif
};

#if defined(_WIN32)

constexpr UINT kKillCode = 0x4B494C4CU;  // an exit code no child uses itself

[[noreturn]] void os_fail(const char* what) {
  const auto code = static_cast<int>(::GetLastError());
  throw std::runtime_error(std::string(what) + ": " + std::system_category().message(code));
}

std::wstring own_executable() {
  std::wstring path(32'768, L'\0');
  const DWORD n = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (n == 0 || n >= path.size()) os_fail("GetModuleFileName");
  path.resize(n);
  return path;
}

Child::Child(const fs::path& cwd, const std::vector<std::string>& args) {
  const std::wstring exe = own_executable();
  std::wstring line = L"\"" + exe + L"\"";
  for (const std::string& a : args) line += L" " + std::wstring(a.begin(), a.end());  // ASCII, no spaces

  SECURITY_ATTRIBUTES inherit{};
  inherit.nLength = sizeof inherit;
  inherit.bInheritHandle = TRUE;
  HANDLE write = nullptr;
  if (!::CreatePipe(&read_, &write, &inherit, 4096)) os_fail("CreatePipe");
  // Our end must not be inherited.
  if (!::SetHandleInformation(read_, HANDLE_FLAG_INHERIT, 0)) os_fail("SetHandleInformation");
  STARTUPINFOW start{};
  start.cb = sizeof start;
  start.dwFlags = STARTF_USESTDHANDLES;
  start.hStdOutput = write;
  start.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);
  PROCESS_INFORMATION info{};
  const BOOL ok = ::CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, cwd.wstring().c_str(),
                                   &start, &info);
  const DWORD code = ::GetLastError();
  ::CloseHandle(write);  // or the pipe would never report its end
  if (!ok) {
    ::CloseHandle(read_);
    ::SetLastError(code);
    os_fail("CreateProcess");
  }
  ::CloseHandle(info.hThread);
  process_ = info.hProcess;
}

Child::~Child() {
  if (process_ != nullptr) {
    ::TerminateProcess(process_, kKillCode);
    ::WaitForSingleObject(process_, INFINITE);
    ::CloseHandle(process_);
  }
  ::CloseHandle(read_);
}

std::size_t Child::read_some(char* buffer, std::size_t size) {
  DWORD got = 0;
  if (::ReadFile(read_, buffer, static_cast<DWORD>(size), &got, nullptr)) return got;
  if (::GetLastError() != ERROR_BROKEN_PIPE) os_fail("reading from the child");
  return 0;
}

void Child::kill() { ::TerminateProcess(process_, kKillCode); }

Ending Child::wait() {
  DWORD code = 0;
  if (::WaitForSingleObject(process_, INFINITE) != WAIT_OBJECT_0 || !::GetExitCodeProcess(process_, &code))
    os_fail("waiting for the child");
  ::CloseHandle(process_);
  process_ = nullptr;
  char text[64];
  std::snprintf(text, sizeof text, "exit code %lu (0x%lX)", code, code);
  return {code == kKillCode, code == 0, text};
}

#else

[[noreturn]] void os_fail(const char* what) {
  throw std::runtime_error(std::string(what) + ": " + std::system_category().message(errno));
}

std::string own_executable() {
#if defined(__APPLE__)
  std::uint32_t size = 0;
  ::_NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  if (::_NSGetExecutablePath(path.data(), &size) != 0) throw std::runtime_error("own executable path unknown");
  return fs::canonical(path.c_str()).string();
#else
  return fs::canonical("/proc/self/exe").string();
#endif
}

Child::Child(const fs::path& cwd, const std::vector<std::string>& args) {
  // Everything that allocates happens before fork().
  std::vector<std::string> words{own_executable()};
  words.insert(words.end(), args.begin(), args.end());
  std::vector<char*> argv;
  for (std::string& w : words) argv.push_back(w.data());
  argv.push_back(nullptr);
  const std::string where = cwd.string();

  int ends[2] = {-1, -1};
  if (::pipe(ends) != 0) os_fail("pipe");
  pid_ = ::fork();
  if (pid_ == 0) {
    ::close(ends[0]);
    if (ends[1] != STDOUT_FILENO) {
      if (::dup2(ends[1], STDOUT_FILENO) < 0) ::_exit(127);
      ::close(ends[1]);
    }
    if (::chdir(where.c_str()) != 0) ::_exit(127);
    ::execv(argv[0], argv.data());
    ::_exit(127);
  }
  const int code = errno;
  ::close(ends[1]);  // or the pipe would never report its end
  read_ = ends[0];
  if (pid_ < 0) {
    ::close(read_);
    errno = code;
    os_fail("fork");
  }
}

Child::~Child() {
  if (pid_ > 0) {
    ::kill(pid_, SIGKILL);
    while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
    }
  }
  ::close(read_);
}

std::size_t Child::read_some(char* buffer, std::size_t size) {
  for (;;) {
    const ssize_t got = ::read(read_, buffer, size);
    if (got >= 0) return static_cast<std::size_t>(got);
    if (errno != EINTR) os_fail("reading from the child");
  }
}

void Child::kill() { ::kill(pid_, SIGKILL); }

Ending Child::wait() {
  int status = 0;
  while (::waitpid(pid_, &status, 0) < 0)
    if (errno != EINTR) os_fail("waiting for the child");
  pid_ = -1;
  if (WIFSIGNALED(status)) return {WTERMSIG(status) == SIGKILL, false, "signal " + std::to_string(WTERMSIG(status))};
  return {false, WEXITSTATUS(status) == 0, "exit code " + std::to_string(WEXITSTATUS(status))};
}

#endif

// ---- parent: the test ------------------------------------------------------

struct Tally {
  std::uint64_t unacked_kept = 0, tails_cut = 0, temporaries = 0;
};

// Empty if the journal holds exactly the first `last_ingress` planned transactions.
std::string compare(Directory& dir, const RecoverReport& r, const Recorded& plan) {
  if (encode_meta(r.meta) != encode_meta(plan.meta)) return "the configuration is not the one given";
  JournalSource source(dir, r.chunks);
  Transaction t;
  std::size_t n = 0;
  ReadStatus s{};
  while ((s = source.next(t)) == ReadStatus::Ok) {
    if (n >= plan.txns.size() || t.ingress_seq != n + 1 || !(t.command == plan.txns[n].command) ||
        t.events != plan.txns[n].events)
      return "transaction " + std::to_string(n + 1) + " is not the one submitted";
    ++n;
  }
  if (s != ReadStatus::End) return "the recovered journal does not read cleanly";
  return n == r.last_ingress ? "" : "last_ingress disagrees with the content";
}

// Starts a child, kills it after `lines` releases, recovers. `have` is the last
// command the journal held before, and holds after. Empty if all is well.
std::string kill_once(const fs::path& root, const std::vector<std::string>& args, const Recorded& plan,
                      std::size_t lines, Seq& have, Tally& tally) {
  Seq acked = have;
  {
    Child child(root, args);
    Seq n = 0;
    if (!child.next(n)) return "the child ended before it had a journal: " + child.wait().text;
    if (n != have) return "the child resumed after command " + std::to_string(n) + ", not " + std::to_string(have);
    for (std::size_t i = 0; i < lines; ++i) {
      if (!child.next(n)) return "the child ended by itself: " + child.wait().text;
      if (n <= acked) return "releases are not in order";
      acked = n;
    }
    child.kill();
    // What was released before the kill landed counts too.
    while (child.next(n)) acked = n;
    if (const Ending e = child.wait(); !e.killed) return "the child ended before it was killed: " + e.text;
  }

  std::string error;
  const auto dir = open_patiently(utf8(root / args[1]), error);
  if (!dir) return "cannot open the directory again: " + error;
  std::vector<std::string> names;
  if (!dir->list(names)) return "cannot list the directory";
  if (std::any_of(names.begin(), names.end(), [](const std::string& f) { return f.ends_with(".tmp"); }))
    ++tally.temporaries;

  RecoverOptions opt;
  opt.require_ingress = acked;
  const RecoverReport r = recover(*dir, opt);
  if (r.error != JournalError::None)
    return "recovery, with command " + std::to_string(acked) + " released: " + std::string(to_string(r.error)) + ": " +
           r.detail;
  if (r.last_ingress < acked) return "a released command is missing";
  tally.unacked_kept += r.last_ingress > acked;
  tally.tails_cut += r.cut_bytes > 0;
  have = r.last_ingress;
  return compare(*dir, r, plan);
}

// Lets a last child complete the plan, then checks the result from the files.
std::string finish(const fs::path& root, const std::vector<std::string>& args, const Recorded& plan, Seq have) {
  {
    Child child(root, args);
    Seq last = 0;
    if (!child.next(last)) return "the last child ended before it had a journal: " + child.wait().text;
    if (last != have) return "the last child resumed after command " + std::to_string(last);
    while (child.next(last)) {
    }
    if (const Ending e = child.wait(); !e.ok) return "the last child failed: " + e.text;
    if (last != plan.txns.size()) return "the last child released only up to command " + std::to_string(last);
  }
  std::string error;
  const auto dir = open_patiently(utf8(root / args[1]), error);
  if (!dir) return "cannot open the directory again: " + error;
  RecoverOptions opt;
  opt.require_ingress = plan.txns.size();
  const RecoverReport r = inspect(*dir, opt);
  if (r.error != JournalError::None) return std::string(to_string(r.error)) + ": " + r.detail;
  if (!r.closed) return "the finished journal is not closed";
  if (std::string e = compare(*dir, r, plan); !e.empty()) return e;

  Exchange<Book> ex(r.meta.config);
  if (register_instruments(r.meta, ex) != SpecError::None) return "cannot register the instruments";
  JournalSource source(*dir, r.chunks);
  if (const ReplayReport rep = replay_verify(source, ex); !rep.ok()) return describe(rep);
  const auto state = ex.export_state();
  return state && *state == plan.final_state ? "" : "final state differs from the uninterrupted run";
}

bool run_mode(const fs::path& root, const std::string& name, DurabilityMode mode, std::uint64_t seed) {
  const auto start = std::chrono::steady_clock::now();
  std::vector<std::string> args{"--child", name, std::to_string(seed), name};
  Rng rng(seed);
  Tally tally;
  Seq have = 0;
  std::size_t kills = 0;
  std::string problem;
  try {
    const Recorded plan = make_plan(seed, mode, kCommands);
    while (problem.empty() && kills < kKills) {
      const auto lines = static_cast<std::size_t>(rng.below(kMaxLinesToKill + 1));
      problem = kill_once(root, args, plan, lines, have, tally);
      if (problem.empty()) ++kills;
    }
    if (problem.empty()) {
      args.emplace_back("finish");
      problem = finish(root, args, plan, have);
    }
  } catch (const std::exception& e) {
    problem = e.what();
  }
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
  std::printf("[%s] %s: %zu kills survived, up to command %llu of %zu; of these, %llu left unreleased commands in the "
              "journal, %llu a cut-off tail, %llu a temporary file (%.1f s)\n",
              problem.empty() ? " OK " : "FAIL", name.c_str(), kills, u(have), kCommands, u(tally.unacked_kept),
              u(tally.tails_cut), u(tally.temporaries), secs);
  if (!problem.empty()) std::printf("  %s\n", problem.c_str());
  std::fflush(stdout);
  return problem.empty();
}

fs::path make_root() {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  for (int attempt = 0; attempt < 100; ++attempt) {
    const fs::path p =
        fs::temp_directory_path() / ("agora-kill-" + std::to_string(stamp) + "-" + std::to_string(attempt));
    if (fs::create_directory(p)) return p;  // false: somebody else has it
  }
  throw std::runtime_error("no unique temporary directory");
}

int parent_main() {
  const fs::path root = make_root();
  // One seed is odd and one even, so both idempotency modes are covered.
  bool ok = run_mode(root, "buffered", DurabilityMode::Buffered, 11);
  ok = run_mode(root, "fsync", DurabilityMode::BatchFsync, 12) && ok;
  if (!ok) {
    std::printf("journals kept for inspection in %s\n", utf8(root).c_str());
    return 1;
  }
  std::error_code error;
  fs::remove_all(root, error);
  if (error) std::printf("note: could not delete %s: %s\n", utf8(root).c_str(), error.message().c_str());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty()) return parent_main();
    const bool last = args.size() == 5 && args[4] == "finish";
    if (args[0] == "--child" && (args.size() == 4 || last) && (args[3] == "buffered" || args[3] == "fsync"))
      return child_main(args[1], std::strtoull(args[2].c_str(), nullptr, 10),
                        args[3] == "fsync" ? DurabilityMode::BatchFsync : DurabilityMode::Buffered, last);
    std::fprintf(stderr, "usage: agora_kill_tests\n       agora_kill_tests --child DIR SEED buffered|fsync [finish]\n");
    return kUsage;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "agora_kill_tests: %s\n", e.what());
    return 1;
  }
}
