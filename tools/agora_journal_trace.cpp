// Shows what a journal contains and what recovery decides about damage to it.
// Usage: agora_journal_trace <directory that does not exist yet> [cut|flip <offset>]
// With the last two arguments it also tries your own damage: the file cut to
// that length, or the lowest bit of that byte flipped.
// Walked through in OWNER_GUIDE.md, lesson 3.

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "agora/reference/ref_book.hpp"
#include "agora/replay/journaled_exchange.hpp"

using namespace agora;
using namespace agora::replay;
namespace fs = std::filesystem;
using Journaled = JournaledExchange<reference::RefBook>;

namespace {

constexpr std::size_t kBatch = 2;

void need(bool ok, const std::string& what) {
  if (!ok) throw std::runtime_error(what);
}

std::unique_ptr<Directory> dir_at(const fs::path& p) {
  std::string error;
  auto d = open_directory(p.string(), error);
  need(d != nullptr, "cannot open the directory: " + error);
  return d;
}

const char* name(RecordType t) {
  switch (t) {
    case RecordType::Config: return "CONFIG";
    case RecordType::Instrument: return "INSTRUMENT";
    case RecordType::Txn: return "TXN";
    case RecordType::DurableMark: return "DURABLE_MARK";
    case RecordType::Close: return "CLOSE";
    default: return "?";
  }
}

// Returns the offset of every record, and the file size last.
std::vector<std::size_t> dump(const Bytes& file) {
  std::vector<std::size_t> starts;
  std::printf("  offset  bytes  record\n  %6d  %5zu  file header\n", 0, kFileHeaderBytes);
  FrameReader r(std::span<const std::uint8_t>(file).subspan(kFileHeaderBytes), 1);
  Frame f;
  for (std::size_t at = kFileHeaderBytes; r.next(f) == FrameStatus::Ok; at = kFileHeaderBytes + r.position()) {
    starts.push_back(at);
    std::printf("  %6zu  %5zu  #%llu %s\n", at, kFrameHeaderBytes + f.body.size(),
                static_cast<unsigned long long>(f.record_seq), name(f.type));
  }
  starts.push_back(file.size());
  return starts;
}

void submit(Journaled& x, const Command& c, const char* what) {
  std::vector<Event> released;
  need(x.submit(c, released) == JournalError::None, "submit failed");
  std::printf(">>> %s\n    released now: %zu event(s)\n", what, released.size());
  for (const Event& e : released) std::printf("    %s\n", format_event(e).c_str());
}

void try_recover(const fs::path& at, const Bytes& bytes, const char* what, Seq require = 0) {
  fs::create_directory(at);
  {
    std::ofstream f(at / chunk_name(1), std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    need(f.good(), "cannot write the copy");
  }
  auto d = dir_at(at);
  RecoverOptions opt;
  opt.require_ingress = require;
  const RecoverReport r = recover(*d, opt);
  if (r.error == JournalError::None)
    std::printf("%s\n    -> recovered up to command %llu; %llu byte(s) saved aside and cut\n", what,
                static_cast<unsigned long long>(r.last_ingress), static_cast<unsigned long long>(r.cut_bytes));
  else
    std::printf("%s\n    -> refused: %s; the file is unchanged\n", what, std::string(to_string(r.error)).c_str());
  if (!r.detail.empty()) std::printf("    -> %s\n", r.detail.c_str());
}

void run(const fs::path& root, std::string_view damage, std::size_t offset) {
  need(fs::create_directory(root), "the directory exists already, or its parent does not");
  fs::create_directory(root / "live");

  JournalMeta meta;
  meta.run_id[0] = 3;
  meta.durability = DurabilityMode::BatchFsync;
  meta.config.dedup_capacity = 1024;
  meta.engine = "reference";
  meta.instruments = {make_test_instrument(1, 16)};

  const Command last = Command::limit(1, 2, 2, Side::Buy, 99, 2);
  Bytes file;
  std::printf("--- 1. Two batches of two commands, one sync per batch\n");
  {
    auto d = dir_at(root / "live");
    JournalError err{};
    auto x = Journaled::create(d.get(), meta, err, {}, BatchLimits{kBatch, std::size_t{1} << 20});
    need(x != nullptr, "create failed");
    submit(*x, Command::limit(1, 1, 1, Side::Sell, 101, 5), "command 1: src1 SELL 5 @ 101");
    submit(*x, Command::limit(1, 2, 1, Side::Buy, 101, 3), "command 2: src2 BUY 3 @ 101");
    submit(*x, Command::limit(1, 1, 2, Side::Sell, 102, 4), "command 3: src1 SELL 4 @ 102");
    submit(*x, last, "command 4: src2 BUY 2 @ 99");
    // No close(): the object goes away as if the process had died here.
  }

  std::printf("\n--- 2. What is in %s\n", chunk_name(1).c_str());
  {
    auto d = dir_at(root / "live");
    need(d->read(chunk_name(1), file), "read failed");
  }
  const std::vector<std::size_t> at = dump(file);
  need(at.size() == 8, "unexpected layout");

  std::printf("\n--- 3. Restart, and the client retries command 4\n");
  {
    auto d = dir_at(root / "live");
    RecoverReport rep;
    auto x = Journaled::open(*d, rep);
    need(x != nullptr, "open failed: " + rep.detail);
    std::vector<Event> released;
    need(x->submit(last, released) == JournalError::None && x->commit(released) == JournalError::None, "retry failed");
    for (const Event& e : released) std::printf("    %s\n", format_event(e).c_str());
  }

  std::printf("\n--- 4. Damage to copies of the file from step 2\n");
  const Bytes cut(file.begin(), file.end() - 10);
  try_recover(root / "cut", cut, "a) the last 10 bytes are missing");
  try_recover(root / "cut-known", cut, "b) the same, but the caller knows command 4 was acknowledged", 4);
  Bytes late = file;
  late[at[6] + kFrameHeaderBytes + 30] ^= 1;
  try_recover(root / "late", late, "c) one bit flipped in the last transaction");
  Bytes early = file;
  early[at[2] + kFrameHeaderBytes + 30] ^= 1;
  try_recover(root / "early", early, "d) one bit flipped in the first transaction");

  if (damage.empty()) return;
  need(offset < file.size(), "the offset is past the end of the file");
  std::printf("\n--- 5. Your own damage: %s at %zu\n", std::string(damage).c_str(), offset);
  Bytes own = file;
  if (damage == "cut") own.resize(offset);
  else own[offset] ^= 1;
  try_recover(root / "own", own, "e) your copy");
}

}  // namespace

int main(int argc, char** argv) {
  const std::string_view damage = argc == 4 ? argv[2] : "";
  std::size_t offset = 0;
  bool ok = argc == 2 || damage == "cut" || damage == "flip";
  if (ok && argc == 4) {
    const std::string_view n = argv[3];
    const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), offset);
    ok = ec == std::errc{} && end == n.data() + n.size();
  }
  if (!ok) {
    std::fprintf(stderr, "usage: agora_journal_trace <directory that does not exist yet> [cut|flip <offset>]\n");
    return 2;
  }
  try {
    run(argv[1], damage, offset);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
  }
}
