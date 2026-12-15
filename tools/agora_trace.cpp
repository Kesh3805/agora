// agora_trace: run a small built-in scenario through the reference exchange and
// print every event with its envelope, plus the depth ladder after each step.
// Used by OWNER_GUIDE.md lessons; output is real program output.
//
// Usage: agora_trace [sweep|replace|session]

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "agora/reference/ref_book.hpp"
#include "agora/venue/exchange.hpp"

using namespace agora;

namespace {

struct Step {
  const char* label;
  Command cmd;
};

void run(const std::vector<Step>& steps) {
  Exchange<reference::RefBook> ex;
  ex.add_instrument(make_test_instrument(1));
  std::vector<Event> out;
  for (const Step& s : steps) {
    out.clear();
    ex.process(s.cmd, out);
    std::printf("\n>>> %s\n", s.label);
    for (const Event& e : out) std::printf("    %s\n", format_event_full(e).c_str());
    std::printf("%s", format_ladder(ex.book(1)->snapshot()).c_str());
    const std::string inv = ex.book(1)->check_invariants();
    std::printf("    invariants: %s\n", inv.empty() ? "ok" : inv.c_str());
  }
}

}  // namespace

int main(int argc, char** argv) {
  const char* which = argc > 1 ? argv[1] : "sweep";
  LogicalTimeNs t = 0;
  if (std::strcmp(which, "sweep") == 0) {
    run({
        {"src1 SELL 3 @ 100 GTC", Command::limit(1, 1, 1, Side::Sell, 100, 3, TimeInForce::GTC, t += 1000)},
        {"src1 SELL 4 @ 101 GTC", Command::limit(1, 1, 2, Side::Sell, 101, 4, TimeInForce::GTC, t += 1000)},
        {"src2 SELL 5 @ 102 GTC", Command::limit(1, 2, 1, Side::Sell, 102, 5, TimeInForce::GTC, t += 1000)},
        {"src2 BUY 2 @ 98 GTC", Command::limit(1, 2, 2, Side::Buy, 98, 2, TimeInForce::GTC, t += 1000)},
        {"src3 BUY 15 @ 102 GTC (marketable: sweeps three levels)",
         Command::limit(1, 3, 1, Side::Buy, 102, 15, TimeInForce::GTC, t += 1000)},
    });
  } else if (std::strcmp(which, "replace") == 0) {
    run({
        {"src1 SELL 5 @ 100", Command::limit(1, 1, 1, Side::Sell, 100, 5, TimeInForce::GTC, t += 1000)},
        {"src2 SELL 5 @ 100", Command::limit(1, 2, 1, Side::Sell, 100, 5, TimeInForce::GTC, t += 1000)},
        {"src1 REPLACE o1 -> 5 @ 100 (same terms, loses priority)",
         Command::replace(1, 1, 2, 1, 100, 5, t += 1000)},
        {"src3 BUY 5 @ 100", Command::limit(1, 3, 1, Side::Buy, 100, 5, TimeInForce::GTC, t += 1000)},
        {"src3 retries the same command (idempotent)",
         Command::limit(1, 3, 1, Side::Buy, 100, 5, TimeInForce::GTC, t += 1000)},
    });
  } else if (std::strcmp(which, "session") == 0) {
    run({
        {"src1 BUY 1 @ 100", Command::limit(1, 1, 1, Side::Buy, 100, 1, TimeInForce::GTC, t += 1000)},
        {"src2 SELL 2 @ 105", Command::limit(1, 2, 1, Side::Sell, 105, 2, TimeInForce::GTC, t += 1000)},
        {"close session", Command::set_session(1, 99, 1, SessionState::Closed, t += 1000)},
        {"src1 BUY 1 @ 100 while closed", Command::limit(1, 1, 2, Side::Buy, 100, 1, TimeInForce::GTC, t += 1000)},
    });
  } else {
    std::fprintf(stderr, "unknown scenario '%s' (sweep|replace|session)\n", which);
    return 2;
  }
  return 0;
}
