#pragma once
// Test harness: drives an Exchange<Book>, and after EVERY command runs the
// book's internal invariant check and feeds events to the independent
// EventAuditor, so each handwritten test is also a conservation test.

#include <initializer_list>
#include <string>
#include <vector>

#include "agora/core/auditor.hpp"
#include "agora/core/command.hpp"
#include "agora/core/event.hpp"
#include "agora/venue/exchange.hpp"
#include "../framework/test.hpp"

namespace agora::testing {

template <OrderBook Book>
class Harness {
 public:
  explicit Harness(std::vector<InstrumentSpec> specs = {make_test_instrument(1)}, ExchangeConfig cfg = {})
      : ex(cfg) {
    for (const auto& s : specs) {
      const SpecError e = ex.add_instrument(s);
      if (e != SpecError::None) throw std::runtime_error("bad test spec: " + std::string(to_string(e)));
    }
  }

  // Process one command; return compact event strings.
  std::vector<std::string> run(const Command& c) {
    last.clear();
    ex.process(c, last);
    std::vector<std::string> out;
    for (const Event& e : last) {
      auditor.on_event(e);
      all.push_back(e);
      out.push_back(format_event(e));
    }
    for (InstrumentId id : ex.instruments()) {
      const std::string inv = ex.book(id)->check_invariants();
      if (!inv.empty()) problems.push_back("after ingress " + std::to_string(ex.commands_processed()) + ": " + inv);
    }
    return out;
  }

  // Convenience builders with automatically unique client ids.
  Command limit(SourceId src, Side side, Price px, Qty qty, TimeInForce tif = TimeInForce::GTC,
                InstrumentId inst = 1) {
    return Command::limit(inst, src, next_cid++, side, px, qty, tif);
  }
  Command market(SourceId src, Side side, Qty qty, InstrumentId inst = 1) {
    return Command::market(inst, src, next_cid++, side, qty);
  }
  Command cancel(SourceId src, OrderId id, InstrumentId inst = 1) {
    return Command::cancel(inst, src, next_cid++, id);
  }
  Command replace(SourceId src, OrderId id, Price px, Qty qty, InstrumentId inst = 1) {
    return Command::replace(inst, src, next_cid++, id, px, qty);
  }
  Command session(SessionState st, InstrumentId inst = 1) {
    return Command::set_session(inst, 99, next_cid++, st);
  }

  // Final whole-run verification: auditor vs every book's snapshot.
  bool verify() {
    for (InstrumentId id : ex.instruments()) auditor.verify_snapshot(id, ex.book(id)->snapshot());
    auditor.verify_terminal_conservation();
    return auditor.ok() && problems.empty();
  }
  std::string diagnostics() const {
    std::string s;
    for (const auto& p : problems) s += "  invariant: " + p + "\n";
    for (const auto& e : auditor.errors()) s += "  auditor: " + e + "\n";
    return s;
  }

  Exchange<Book> ex;
  EventAuditor auditor;
  std::vector<Event> last;
  std::vector<Event> all;
  std::vector<std::string> problems;
  ClientCmdId next_cid = 1;
};

inline bool trace_equal(const std::vector<std::string>& actual, std::initializer_list<const char*> expected,
                        const char* file, int line) {
  std::vector<std::string> exp(expected.begin(), expected.end());
  if (actual == exp) return true;
  std::string msg = "trace mismatch\n    expected:\n";
  for (const auto& s : exp) msg += "      " + s + "\n";
  msg += "    actual:\n";
  for (const auto& s : actual) msg += "      " + s + "\n";
  ::agora::test::report(file, line, msg);
  return false;
}

}  // namespace agora::testing

#define EXPECT_TRACE(actual, ...) ::agora::testing::trace_equal((actual), __VA_ARGS__, __FILE__, __LINE__)

#define EXPECT_CLEAN(h)                                                             \
  do {                                                                              \
    if (!(h).verify()) FAIL("harness verification failed:\n" + (h).diagnostics()); \
  } while (0)
