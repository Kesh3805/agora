#pragma once
// Records a random run into an in-memory journal chunk, for replay tests.

#include <stdexcept>
#include <string>
#include <vector>

#include "agora/replay/journal_format.hpp"
#include "agora/venue/exchange.hpp"
#include "random_flow.hpp"

namespace agora::testing {

struct RunSpec {
  std::uint64_t seed = 1;
  std::size_t commands = 1000;
  IdempotencyMode mode = IdempotencyMode::Exact;
  std::uint32_t capacity = 64;
  std::size_t dedup_capacity = 1u << 12;
  std::size_t retry_window = 32;
};

inline replay::JournalMeta meta_for(const RunSpec& s) {
  replay::JournalMeta m;
  m.run_id[0] = static_cast<std::uint8_t>(s.seed);
  m.venue_id = 7;
  m.durability = replay::DurabilityMode::Memory;
  m.config.idempotency = s.mode;
  m.config.dedup_capacity = s.dedup_capacity;
  m.config.max_sources = 8;
  m.config.retry_window = s.retry_window;
  m.engine = "test";
  m.instruments = {make_test_instrument(1, s.capacity), make_test_instrument(2, s.capacity)};
  return m;
}

struct Recorded {
  replay::JournalMeta meta;
  replay::Bytes bytes;
  std::vector<std::size_t> txn_starts;  // offset of each transaction
  std::size_t body_start = 0;           // end of the configuration records
  std::vector<replay::Transaction> txns;
  ExchangeState final_state;
};

// `mark_every` > 0 writes a DURABLE_MARK before every n-th transaction.
template <OrderBook Book>
Recorded record_run(const RunSpec& spec, std::size_t mark_every = 0, bool close = true) {
  Recorded r;
  r.meta = meta_for(spec);
  replay::JournalEncoder enc(r.meta);
  Exchange<Book> ex(r.meta.config);
  for (const InstrumentSpec& s : r.meta.instruments)
    if (ex.add_instrument(s) != SpecError::None) throw std::runtime_error("record_run: bad instrument");
  RandomFlow flow(FlowConfig{spec.seed, {1, 2}, 1000, 4});
  enc.begin_chunk(r.bytes);
  r.body_start = r.bytes.size();
  for (std::size_t i = 0; i < spec.commands; ++i) {
    replay::Transaction t;
    t.command = flow.next();
    t.ingress_seq = ex.commands_processed() + 1;
    ex.process(t.command, t.events);
    for (const Event& e : t.events) flow.observe(e);
    if (mark_every > 0 && i > 0 && i % mark_every == 0) enc.durable_mark(r.bytes);
    r.txn_starts.push_back(r.bytes.size());
    if (!enc.append(t.command, t.ingress_seq, t.events, r.bytes)) throw std::runtime_error("record_run: append refused");
    r.txns.push_back(std::move(t));
  }
  if (close) enc.close_chunk(r.bytes);
  auto state = ex.export_state();
  if (!state) throw std::runtime_error("record_run: export refused");
  r.final_state = std::move(*state);
  return r;
}

}  // namespace agora::testing
