#pragma once
// Replay: run a journal's commands through a fresh exchange and require the
// same events. Exact equality, field by field; hashes are not consulted.

#include <cstdint>
#include <optional>
#include <string>

#include "agora/core/canonical.hpp"
#include "agora/replay/journal_format.hpp"
#include "agora/venue/exchange.hpp"

namespace agora::replay {

// Registers the journal's instruments. The error names why this book variant
// cannot replay this journal (a dense book may not hold a wide price band).
template <OrderBook Book>
SpecError register_instruments(const JournalMeta& meta, Exchange<Book>& ex) {
  for (const InstrumentSpec& s : meta.instruments)
    if (const SpecError e = ex.add_instrument(s); e != SpecError::None) return e;
  return SpecError::None;
}

struct Divergence {
  Seq ingress_seq = 0;
  Seq event_seq = 0;              // of the first event that differs
  std::optional<Event> recorded;  // empty: replay produced an extra event
  std::optional<Event> replayed;  // empty: replay produced too few
};

struct ReplayReport {
  ReadStatus stopped = ReadStatus::End;  // End: the whole source was read
  std::uint64_t commands = 0;            // replayed and equal
  std::uint64_t events = 0;
  std::optional<Divergence> divergence;
  bool ok() const noexcept { return stopped == ReadStatus::End && !divergence; }
};

std::string describe(const ReplayReport& r);

// `source` provides ReadStatus next(Transaction&). `ex` must be in the state
// the journal starts from. Stops at the first difference: everything after it
// would differ for the same cause.
template <class Source, OrderBook Book>
ReplayReport replay_verify(Source& source, Exchange<Book>& ex) {
  ReplayReport rep;
  Transaction txn;
  std::vector<Event> got;
  while ((rep.stopped = source.next(txn)) == ReadStatus::Ok) {
    got.clear();
    ex.process(txn.command, got);
    const std::int64_t at = canonical::first_divergence(txn.events, got);
    if (at >= 0) {
      const auto i = static_cast<std::size_t>(at);
      Divergence d;
      d.ingress_seq = txn.ingress_seq;
      if (i < txn.events.size()) d.recorded = txn.events[i];
      if (i < got.size()) d.replayed = got[i];
      d.event_seq = d.recorded ? d.recorded->event_seq : d.replayed->event_seq;
      rep.divergence = d;
      return rep;
    }
    ++rep.commands;
    rep.events += got.size();
  }
  return rep;
}

}  // namespace agora::replay
