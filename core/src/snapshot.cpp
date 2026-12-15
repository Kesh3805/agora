#include "agora/core/snapshot.hpp"

#include <iomanip>
#include <sstream>

namespace agora {

std::string format_ladder(const BookSnapshot& s) {
  std::ostringstream os;
  os << "        BID qty |   price   | ASK qty   queue (FIFO, front first)\n";
  // Asks printed worst-to-best so the best prices meet in the middle.
  for (auto it = s.asks.rbegin(); it != s.asks.rend(); ++it) {
    os << "                | " << std::setw(9) << it->price << " | " << std::left << std::setw(9) << it->total_qty
       << std::right << " ";
    for (const auto& o : it->orders) os << " o" << o.id << ':' << o.qty;
    os << '\n';
  }
  os << "  -------------- + --------- + ---------\n";
  for (const auto& l : s.bids) {
    os << "  " << std::setw(13) << l.total_qty << " | " << std::setw(9) << l.price << " |           ";
    for (const auto& o : l.orders) os << " o" << o.id << ':' << o.qty;
    os << '\n';
  }
  if (s.bids.empty() && s.asks.empty()) os << "  (empty book)\n";
  return os.str();
}

}  // namespace agora
