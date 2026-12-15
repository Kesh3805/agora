#pragma once
// A directory in memory that can fail or "lose power" at any operation.
//
// It models what a real file system promises and no more: synced bytes stay;
// of the unsynced bytes, any subset of 512-byte sectors may have reached the
// disk, in any order, and the file length may have grown ahead of the data.
// After a failed sync, later syncs succeed without writing what that one lost,
// unless the data is written again (Linux page cache behaviour).
// A name from create() may or may not survive; publish() makes it durable.
// It cannot model hardware that lies about a flush.

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "agora/core/rng.hpp"
#include "agora/replay/directory.hpp"

namespace agora::testing {

struct SimCrash {};  // thrown at the chosen operation

class SimDirectory : public replay::Directory {
 public:
  static constexpr std::uint64_t kNever = ~std::uint64_t{0};
  std::uint64_t crash_at = kNever;  // 0-based index of the operation that crashes
  std::uint64_t fail_at = kNever;   // ... or that reports an error, having partly happened
  std::uint64_t ops = 0;

  explicit SimDirectory(std::uint64_t seed = 1) : rng_(seed) {}

  enum class Loss { ProcessOnly, Power };
  // What a new process could find after the crash.
  std::unique_ptr<SimDirectory> after_crash(Loss loss, std::uint64_t seed) const {
    auto d = std::make_unique<SimDirectory>(seed);
    Rng rng(seed);
    for (const auto& [name, f] : files_) {
      if (loss == Loss::Power && !f->name_durable && rng.chance(1, 2)) continue;
      auto g = std::make_shared<File>(*f);
      if (loss == Loss::Power) lose_unsynced(*g, rng);
      if (loss == Loss::Power) g->lost_from = g->lost_to = 0;
      g->synced = loss == Loss::Power ? g->data.size() : f->synced;
      g->name_durable = loss == Loss::Power || f->name_durable;
      d->files_[name] = std::move(g);
    }
    return d;
  }

  std::map<std::string, std::vector<std::uint8_t>> contents() const {
    std::map<std::string, std::vector<std::uint8_t>> m;
    for (const auto& [n, f] : files_) m[n] = f->data;
    return m;
  }
  void set_contents(const std::map<std::string, std::vector<std::uint8_t>>& m) {
    files_.clear();
    for (const auto& [n, b] : m) files_[n] = std::make_shared<File>(File{b, b.size(), true, 0, 0});
  }

  bool list(std::vector<std::string>& names) override {
    if (step()) return false;
    names.clear();
    for (const auto& [n, f] : files_) names.push_back(n);
    return true;
  }
  bool read(const std::string& name, std::vector<std::uint8_t>& out) override {
    if (step()) return false;
    const auto it = files_.find(name);
    if (it == files_.end()) return false;
    out = it->second->data;
    return true;
  }
  std::unique_ptr<replay::AppendFile> create(const std::string& name) override {
    const bool bad = partly([&] { if (files_.count(name) == 0) files_[name] = std::make_shared<File>(); },
                            files_.count(name) != 0);
    return bad ? nullptr : std::make_unique<Handle>(*this, files_[name]);
  }
  std::unique_ptr<replay::AppendFile> open_append(const std::string& name) override {
    if (step() || files_.count(name) == 0) return nullptr;
    return std::make_unique<Handle>(*this, files_[name]);
  }
  bool publish(const std::string& from, const std::string& to) override {
    return !partly(
        [&] {
          files_[to] = files_[from];
          files_[to]->name_durable = true;
          files_.erase(from);
        },
        files_.count(from) == 0 || files_.count(to) != 0);
  }
  bool truncate(const std::string& name, std::uint64_t size) override {
    return !partly(
        [&] {
          File& f = *files_[name];
          f.data.resize(static_cast<std::size_t>(size));
          f.synced = f.data.size();
          f.lost_to = std::min(f.lost_to, f.data.size());
        },
        files_.count(name) == 0 || files_[name]->data.size() < size);
  }
  bool rewrite(const std::string& name, std::uint64_t offset) override {
    return !partly(
        [&] {
          File& f = *files_[name];
          f.synced = f.data.size();
          if (offset <= f.lost_from) f.lost_from = f.lost_to = 0;
        },
        files_.count(name) == 0 || files_[name]->data.size() < offset);
  }
  bool remove(const std::string& name) override {
    return !partly([&] { files_.erase(name); }, files_.count(name) == 0);
  }

 private:
  struct File {
    std::vector<std::uint8_t> data;
    std::size_t synced = 0;
    bool name_durable = false;
    std::size_t lost_from = 0, lost_to = 0;  // readable, believed written, not on disk
  };
  class Handle : public replay::AppendFile {
   public:
    Handle(SimDirectory& d, std::shared_ptr<File> f) : d_(d), f_(std::move(f)) {}
    bool append(std::span<const std::uint8_t> b) override {
      const std::uint64_t i = d_.ops++;
      const bool crash = i == d_.crash_at, fail = i == d_.fail_at;
      const std::size_t n = crash || fail ? static_cast<std::size_t>(d_.rng_.below(b.size() + 1)) : b.size();
      f_->data.insert(f_->data.end(), b.begin(), b.begin() + static_cast<std::ptrdiff_t>(n));
      if (crash) throw SimCrash{};
      return !fail;
    }
    bool sync() override {
      const std::uint64_t i = d_.ops++;
      if (i == d_.fail_at) {
        f_->lost_from = f_->synced;
        f_->lost_to = f_->data.size();
        return false;
      }
      if (i == d_.crash_at) {
        if (d_.rng_.chance(1, 2)) f_->synced = f_->data.size();
        throw SimCrash{};
      }
      f_->synced = f_->data.size();
      return true;
    }

   private:
    SimDirectory& d_;
    std::shared_ptr<File> f_;
  };

  bool step() {
    const std::uint64_t i = ops++;
    if (i == crash_at) throw SimCrash{};
    return i == fail_at;
  }
  // For all-or-nothing operations: a crash or error leaves either outcome.
  template <class Effect>
  bool partly(Effect effect, bool refused) {
    const std::uint64_t i = ops++;
    const bool crash = i == crash_at, fail = i == fail_at;
    if (!refused && (!(crash || fail) || rng_.chance(1, 2))) effect();
    if (crash) throw SimCrash{};
    return refused || fail;
  }

  static void lose_unsynced(File& f, Rng& rng) {
    for (std::size_t i = f.lost_from; i < std::min(f.lost_to, f.data.size()); ++i) f.data[i] = 0;
    const std::size_t tail = f.data.size() - f.synced;
    if (tail == 0) return;
    const std::uint64_t how = rng.below(4);
    if (how == 0) f.data.resize(f.synced);  // nothing arrived
    if (how == 1) return;                   // everything did
    // Half of the torn cases keep the full length: the end arrived, the middle did not.
    if (how == 2 || rng.chance(1, 2)) f.data.resize(f.synced + static_cast<std::size_t>(rng.below(tail + 1)));
    if (how == 3)  // the length grew, some sectors were never written
      for (std::size_t at = f.synced; at < f.data.size();) {
        const std::size_t end = std::min(f.data.size(), (at / 512 + 1) * 512);
        if (rng.chance(1, 3)) std::fill(f.data.begin() + static_cast<std::ptrdiff_t>(at), f.data.begin() + static_cast<std::ptrdiff_t>(end), std::uint8_t{0});
        at = end;
      }
  }

  std::map<std::string, std::shared_ptr<File>> files_;
  Rng rng_;
};

}  // namespace agora::testing
