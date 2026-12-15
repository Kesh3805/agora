#pragma once
// Frozen synthetic workloads for M2 benchmarking (PRD §9 W0-W4).
//
// A workload is generated ONCE, outside any timed region, by driving the
// reference exchange. The generator learns order state from emitted events and
// reads only the reference book's top of book (to place aggressive limits);
// it keeps resting depth near a target with an explicit controller, and records:
//   * the command stream (for the `exchange` boundary), and
//   * the exact book-level operations the venue performed for each command
//     (for the `book` boundary), with venue-allocated ids.
// Because every engine is event-for-event equivalent to the reference (M2
// gate), the recorded ids are valid for every engine.
//
// Workload definitions are versioned: changing any parameter or the
// generator logic must bump kWorkloadVersion.

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "agora/core/command.hpp"
#include "agora/core/rng.hpp"
#include "agora/reference/ref_book.hpp"
#include "agora/venue/exchange.hpp"

namespace agora::bench {

inline constexpr int kWorkloadVersion = 1;

// `mix` is NOMINAL: the depth controller converts adds to cancels (or the
// reverse) to hold depth within +/-2% of target, so the REALIZED mix differs.
// Every benchmark result reports the realized mix; quote that, not this.

struct Mix {  // per mille, sums to 1000
  int new_passive;
  int cancel;
  int replace;
  int aggressive;
};

struct WorkloadDef {
  std::string name;
  std::string description;
  bool crossing_pairs = false;  // W0 special case
  Price band_min = 1, band_max = 100'000, mid = 50'000;
  Price passive_min_off = 1, passive_max_off = 200;  // passive prices: mid -/+ offset (never cross)
  std::size_t depth = 10'000;                         // target resting orders
  std::size_t ops = 500'000;                          // measured commands
  Mix mix{500, 250, 150, 100};
  Qty qty_min = 1, qty_max = 100;
  Qty aggr_qty_min = 1, aggr_qty_max = 300;
  Price aggr_reach = 3;        // aggressive limit = opposite best +/- [0, reach-1] ticks; also the market collar
  int hot_cancel_permille = 0; // cancels/replaces aimed at the 64 most recently rested orders
};

inline std::vector<WorkloadDef> all_workloads() {
  std::vector<WorkloadDef> w;
  WorkloadDef w0;
  w0.name = "w0";
  w0.description = "alternating BUY/SELL 1 lot at one price; <=1 resting order (educational control)";
  w0.crossing_pairs = true;
  w0.depth = 0;
  w0.ops = 1'000'000;
  w.push_back(w0);

  WorkloadDef w1a;
  w1a.name = "w1-10k";
  w1a.description = "dense balanced: ~10k resting orders, passive prices uniform within 200 ticks of mid; nominal mix 50/25/15/10";
  w1a.depth = 10'000;
  w.push_back(w1a);

  WorkloadDef w1b = w1a;
  w1b.name = "w1-100k";
  w1b.description = "dense balanced: ~100k resting orders, passive prices uniform within 1000 ticks of mid; nominal mix 50/25/15/10";
  w1b.depth = 100'000;
  w1b.passive_max_off = 1000;
  w.push_back(w1b);

  WorkloadDef w2 = w1b;
  w2.name = "w2-100k";
  w2.description = "sparse wide band: ~100k resting orders uniform over 2x1.5M possible prices (band 4M ticks); nominal mix 50/25/15/10";
  w2.band_min = 1;
  w2.band_max = 4'000'000;
  w2.mid = 2'000'000;
  w2.passive_max_off = 1'500'000;
  w2.aggr_reach = 60;  // ~2 occupied levels at ~30-tick average spacing
  w.push_back(w2);

  WorkloadDef w3 = w1a;
  w3.name = "w3-10k";
  w3.description = "cancel/replace heavy, hot ids: nominal mix 20/45/30/5; 80% of cancels/replaces target the 64 most recently rested orders";
  w3.mix = {200, 450, 300, 50};
  w3.hot_cancel_permille = 800;
  w.push_back(w3);

  WorkloadDef w4 = w1a;
  w4.name = "w4-10k";
  w4.description = "sweep heavy: nominal mix 40/20/10/30; aggressive qty 100-2000 reaching up to 20 ticks past the opposite best";
  w4.mix = {400, 200, 100, 300};
  w4.aggr_reach = 20;
  w4.aggr_qty_min = 100;
  w4.aggr_qty_max = 2'000;
  w.push_back(w4);
  return w;
}

enum class OpKind : std::uint8_t { Submit, Cancel, Replace, None };

struct BookOp {
  OpKind kind = OpKind::None;
  OrderId id = 0;
  OrderId id2 = 0;
  SourceId src = 0;
  Side side = Side::Buy;
  Price px = 0;
  Qty qty = 0;
  TimeInForce tif = TimeInForce::GTC;
  CancelReason residual = CancelReason::None;
};

struct WorkloadStats {
  std::uint64_t cmd_new_passive = 0, cmd_cancel = 0, cmd_replace = 0, cmd_aggressive = 0;
  std::uint64_t aggr_ioc = 0, aggr_fok = 0, aggr_market = 0;
  std::uint64_t events = 0, trades = 0, rejects = 0, fok_unfillable = 0;
  std::uint64_t occ_min = 0, occ_p50 = 0, occ_max = 0;  // resting orders, sampled every 1024 measured ops
  std::uint64_t end_bid_levels = 0, end_ask_levels = 0, end_resting = 0;
  double trades_per_aggressive = 0;
};

struct Workload {
  WorkloadDef def;
  std::uint64_t seed = 0;
  InstrumentSpec spec;
  ExchangeConfig cfg;
  std::size_t prefill = 0;           // leading commands executed untimed
  std::vector<Command> commands;     // prefill + measured
  std::vector<BookOp> book_ops;      // one per command (None for rejections)
  WorkloadStats stats;
};

class Generator {
 public:
  Generator(const WorkloadDef& d, std::uint64_t seed) : d_(d), rng_(seed) {
    w_.def = d;
    w_.seed = seed;
    w_.spec = make_test_instrument(1, static_cast<std::uint32_t>(d.depth + d.depth / 4 + 1024));
    w_.spec.min_price = d.band_min;
    w_.spec.max_price = d.band_max;
    w_.spec.max_order_qty = 1'000'000;
    w_.spec.market_collar_ticks = d.aggr_reach;
    w_.cfg.dedup_capacity = d.depth + d.ops + 16;
    ex_ = std::make_unique<Exchange<reference::RefBook>>(w_.cfg);
    if (ex_->add_instrument(w_.spec) != SpecError::None) throw std::runtime_error("bad workload spec");
  }

  Workload build() {
    for (std::size_t i = 0; i < d_.depth; ++i) emit(new_passive(), false);  // prefill to target depth
    w_.prefill = w_.commands.size();
    std::vector<std::uint64_t> occ;
    for (std::size_t i = 0; i < d_.ops; ++i) {
      emit(d_.crossing_pairs ? crossing_pair(i) : next_measured(), true);
      if (i % 1024 == 0) occ.push_back(live_.size());
    }
    std::sort(occ.begin(), occ.end());
    if (!occ.empty()) {
      w_.stats.occ_min = occ.front();
      w_.stats.occ_p50 = occ[occ.size() / 2];
      w_.stats.occ_max = occ.back();
    }
    const auto snap = ex_->book(1)->snapshot();
    w_.stats.end_bid_levels = snap.bids.size();
    w_.stats.end_ask_levels = snap.asks.size();
    w_.stats.end_resting = ex_->book(1)->resting_count();
    if (w_.stats.cmd_aggressive)
      w_.stats.trades_per_aggressive = static_cast<double>(w_.stats.trades) / static_cast<double>(w_.stats.cmd_aggressive);
    ex_.reset();
    return std::move(w_);
  }

 private:
  struct Live {
    SourceId src;
    Side side;
  };

  Command crossing_pair(std::size_t i) {
    return Command::limit(1, 1, ++cid_, i % 2 == 0 ? Side::Buy : Side::Sell, d_.mid, 1);
  }
  SourceId src() { return static_cast<SourceId>(rng_.between(1, 8)); }
  Price passive_price(Side s) {
    const Price off = rng_.between(d_.passive_min_off, d_.passive_max_off);
    return s == Side::Buy ? d_.mid - off : d_.mid + off;
  }
  Command new_passive() {
    const SourceId s = src();
    const Side side = rng_.chance(1, 2) ? Side::Buy : Side::Sell;
    const Price px = passive_price(side);
    const Qty q = rng_.between(d_.qty_min, d_.qty_max);
    ++kind_new_;
    return Command::limit(1, s, ++cid_, side, px, q);
  }
  std::pair<OrderId, Live> pick_target() {
    if (d_.hot_cancel_permille > 0 && !recent_.empty() &&
        rng_.below(1000) < static_cast<std::uint64_t>(d_.hot_cancel_permille)) {
      for (int tries = 0; tries < 8; ++tries) {
        const OrderId id = recent_[rng_.below(recent_.size())];
        if (auto it = pos_.find(id); it != pos_.end()) return live_[it->second];
      }
    }
    return live_[rng_.below(live_.size())];
  }
  Command next_measured() {
    const double fill = d_.depth ? static_cast<double>(live_.size()) / static_cast<double>(d_.depth) : 1.0;
    std::uint64_t r = rng_.below(1000);
    // Depth controller: keep resting orders within +/-2% of target.
    const auto& m = d_.mix;
    const std::uint64_t n_new = static_cast<std::uint64_t>(m.new_passive);
    const std::uint64_t n_cancel = n_new + static_cast<std::uint64_t>(m.cancel);
    const std::uint64_t n_replace = n_cancel + static_cast<std::uint64_t>(m.replace);
    if (fill < 0.98 && r >= n_new) r = 0;                               // too thin: add
    if (fill > 1.02 && r < n_new) r = n_new;                            // too thick: cancel
    if (live_.empty() && r >= n_new && r < n_replace) r = 0;            // nothing to cancel/replace
    if (r < n_new) return new_passive();
    if (r < n_cancel) {
      const auto [id, l] = pick_target();
      ++kind_cancel_;
      return Command::cancel(1, l.src, ++cid_, id);
    }
    if (r < n_replace) {
      const auto [id, l] = pick_target();
      const Price px = passive_price(l.side);
      const Qty q = rng_.between(d_.qty_min, d_.qty_max);
      ++kind_replace_;
      return Command::replace(1, l.src, ++cid_, id, px, q);
    }
    const SourceId s = src();
    const Side side = rng_.chance(1, 2) ? Side::Buy : Side::Sell;
    const Qty q = rng_.between(d_.aggr_qty_min, d_.aggr_qty_max);
    const std::uint64_t t = rng_.below(100);
    ++kind_aggr_;
    if (t < 15) {
      ++w_.stats.aggr_market;
      return Command::market(1, s, ++cid_, side, q);
    }
    // Limit relative to the CURRENT opposite best, so aggressors keep reaching
    // the touch even as fills hollow it out (a fixed mid-relative limit made
    // almost every FOK unfillable in a first draft).
    const Price reach = rng_.between(0, d_.aggr_reach - 1);
    const auto* bk = ex_->book(1);
    const std::optional<Price> opp = side == Side::Buy ? bk->best_ask() : bk->best_bid();
    const Price anchor = opp ? *opp : d_.mid;
    const Price limit = std::clamp(side == Side::Buy ? anchor + reach : anchor - reach, d_.band_min, d_.band_max);
    if (t < 40) {
      ++w_.stats.aggr_fok;
      return Command::limit(1, s, ++cid_, side, limit, q, TimeInForce::FOK);
    }
    ++w_.stats.aggr_ioc;
    return Command::limit(1, s, ++cid_, side, limit, q, TimeInForce::IOC);
  }

  void emit(const Command& c, bool measured) {
    out_.clear();
    ex_->process(c, out_);
    w_.commands.push_back(c);
    BookOp op;
    for (const Event& e : out_) {
      switch (e.type) {
        case EventType::OrderAccepted:
          op.kind = OpKind::Submit;
          op.id = e.order_id;
          op.src = c.source;
          op.side = e.side;
          op.px = e.price;
          op.qty = e.qty;
          op.tif = e.tif;
          op.residual = c.order_type == OrderType::Market ? CancelReason::MarketResidual
                        : c.tif == TimeInForce::IOC       ? CancelReason::IocResidual
                        : c.tif == TimeInForce::FOK       ? CancelReason::FokUnfillable
                                                          : CancelReason::None;
          break;
        case EventType::OrderReplaced:
          op.kind = OpKind::Replace;
          op.id = e.order_id;
          op.id2 = e.other_order_id;
          op.src = c.source;
          op.px = e.price;
          op.qty = e.qty2;
          remove(e.order_id);
          break;
        case EventType::OrderCanceled:
          if (static_cast<CancelReason>(e.reason) == CancelReason::UserRequested) {
            op.kind = OpKind::Cancel;
            op.id = e.order_id;
            op.src = c.source;
          }
          if (static_cast<CancelReason>(e.reason) == CancelReason::FokUnfillable && measured) ++w_.stats.fok_unfillable;
          remove(e.order_id);
          break;
        case EventType::OrderRested:
          add(e.order_id, Live{c.source, e.side});
          break;
        case EventType::OrderFilled:
          remove(e.order_id);
          break;
        case EventType::TradeExecuted:
          if (measured) ++w_.stats.trades;
          break;
        case EventType::OrderRejected:
          if (measured) ++w_.stats.rejects;
          break;
        default:
          break;
      }
    }
    if (measured) {
      w_.stats.events += out_.size();
      w_.stats.cmd_new_passive += kind_new_;
      w_.stats.cmd_cancel += kind_cancel_;
      w_.stats.cmd_replace += kind_replace_;
      w_.stats.cmd_aggressive += kind_aggr_;
    }
    kind_new_ = kind_cancel_ = kind_replace_ = kind_aggr_ = 0;
    w_.book_ops.push_back(op);
  }

  void add(OrderId id, Live l) {
    pos_[id] = live_.size();
    live_.emplace_back(id, l);
    recent_[recent_next_++ % recent_.size()] = id;
  }
  void remove(OrderId id) {
    auto it = pos_.find(id);
    if (it == pos_.end()) return;
    const std::size_t i = it->second;
    pos_.erase(it);
    if (i + 1 != live_.size()) {
      live_[i] = live_.back();
      pos_[live_[i].first] = i;
    }
    live_.pop_back();
  }

  WorkloadDef d_;
  Rng rng_;
  Workload w_;
  std::unique_ptr<Exchange<reference::RefBook>> ex_;
  std::vector<Event> out_;
  std::vector<std::pair<OrderId, Live>> live_;
  std::unordered_map<OrderId, std::size_t> pos_;
  std::vector<OrderId> recent_ = std::vector<OrderId>(64, 0);
  std::size_t recent_next_ = 0;
  ClientCmdId cid_ = 0;
  std::uint64_t kind_new_ = 0, kind_cancel_ = 0, kind_replace_ = 0, kind_aggr_ = 0;
};

}  // namespace agora::bench
