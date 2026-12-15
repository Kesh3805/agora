#pragma once
// An exchange whose results are released only as far as they are safe.

#include <exception>
#include <memory>
#include <utility>
#include <vector>

#include "agora/replay/journal.hpp"
#include "agora/replay/replayer.hpp"
#include "agora/venue/exchange.hpp"

namespace agora::replay {

struct BatchLimits {  // provisional until measured (ADR-0010)
  std::size_t commands = 256;
  std::size_t bytes = std::size_t{1} << 20;
};

// Events handed out mean, by the journal's durability mode:
//   Memory     nothing: no file is written
//   Buffered   the OS has them; they survive a crash of this process
//   BatchFsync the OS reported them flushed to the device
// After any error the object is finished. The in-memory exchange is then
// ahead of the journal, so the only way on is open(), which recovers.
template <OrderBook Book>
class JournaledExchange {
 public:
  // `dir` may be null in Memory mode only, and must outlive this object.
  static std::unique_ptr<JournaledExchange> create(Directory* dir, const JournalMeta& meta, JournalError& err,
                                                   WriterOptions wopt = {}, BatchLimits limits = {}) {
    err = JournalError::BadMeta;
    if (meta_problem(meta) != nullptr || (dir == nullptr && meta.durability != DurabilityMode::Memory)) return nullptr;
    std::unique_ptr<JournaledExchange> x(new JournaledExchange(meta.config, limits));
    err = JournalError::EngineFailed;
    if (register_instruments(meta, x->exchange_) != SpecError::None) return nullptr;
    err = JournalError::None;
    if (meta.durability != DurabilityMode::Memory) {
      x->writer_ = JournalWriter::create(*dir, meta, wopt, err);
      if (!x->writer_) return nullptr;
    }
    return x;
  }

  // Recovers, then rebuilds the exchange by replaying, and checking, every
  // recorded transaction.
  static std::unique_ptr<JournaledExchange> open(Directory& dir, RecoverReport& report, RecoverOptions ropt = {},
                                                 WriterOptions wopt = {}, BatchLimits limits = {}) {
    report = recover(dir, ropt);
    if (report.error != JournalError::None) return nullptr;
    std::unique_ptr<JournaledExchange> x(new JournaledExchange(report.meta.config, limits));
    if (register_instruments(report.meta, x->exchange_) != SpecError::None) {
      report.error = JournalError::EngineFailed;
      return nullptr;
    }
    JournalSource source(dir, report.chunks);
    const ReplayReport rep = replay_verify(source, x->exchange_);
    if (!rep.ok()) {
      report.error = rep.divergence ? JournalError::Diverged : JournalError::Corrupt;
      report.detail = describe(rep);
      return nullptr;
    }
    x->writer_ = JournalWriter::resume(dir, report, wopt, report.error);
    return x->writer_ ? std::move(x) : nullptr;
  }

  // Runs one command. Appends to `released` any events that became safe,
  // which may be none yet, or those of several commands.
  [[nodiscard]] JournalError submit(const Command& cmd, std::vector<Event>& released) {
    if (stopped_) return JournalError::Stopped;
    const std::size_t first = held_.size();
    try {
      exchange_.process(cmd, held_);
    } catch (const std::exception&) {
      return stop(JournalError::EngineFailed);
    }
    if (!writer_) return release(released);
    const auto events = std::span<const Event>(held_).subspan(first);
    if (const JournalError e = writer_->append(cmd, exchange_.commands_processed(), events); e != JournalError::None)
      return stop(e);
    if (++held_commands_ >= limits_.commands || writer_->pending_bytes() >= limits_.bytes) return commit(released);
    return JournalError::None;
  }

  [[nodiscard]] JournalError commit(std::vector<Event>& released) {
    if (stopped_) return JournalError::Stopped;
    if (writer_)
      if (const JournalError e = writer_->commit(); e != JournalError::None) return stop(e);
    return release(released);
  }

  [[nodiscard]] JournalError close(std::vector<Event>& released) {
    if (stopped_) return JournalError::Stopped;
    if (writer_)
      if (const JournalError e = writer_->close(); e != JournalError::None) return stop(e);
    stopped_ = true;
    return release(released);
  }

  const Exchange<Book>& exchange() const noexcept { return exchange_; }

 private:
  JournaledExchange(const ExchangeConfig& cfg, BatchLimits limits) : exchange_(cfg), limits_(limits) {}
  JournalError stop(JournalError e) noexcept {
    stopped_ = true;
    return e;
  }
  JournalError release(std::vector<Event>& released) {
    released.insert(released.end(), held_.begin(), held_.end());
    held_.clear();
    held_commands_ = 0;
    return JournalError::None;
  }

  Exchange<Book> exchange_;
  BatchLimits limits_;
  std::unique_ptr<JournalWriter> writer_;  // null in Memory mode
  std::vector<Event> held_;                // produced, not yet safe
  std::size_t held_commands_ = 0;
  bool stopped_ = false;
};

}  // namespace agora::replay
