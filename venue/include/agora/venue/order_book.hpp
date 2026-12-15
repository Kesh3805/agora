#pragma once
// The OrderBook concept: the contract every book variant (reference oracle,
// pool/intrusive, dense bitmap, sparse...) must satisfy so the venue layer can
// drive it. See docs/adr/0004-venue-book-split.md.
//
// Division of labour:
//   venue  : ingress sequencing, idempotency, session, field validation,
//            ownership checks, identity allocation, market-order collars.
//   book   : price-time priority matching, resting, cancel/replace mechanics,
//            and the canonical snapshot.
// Preconditions listed below are guaranteed by the venue; a book may treat a
// violation as a logic error.

#include <concepts>
#include <cstddef>
#include <optional>
#include <string>

#include "agora/core/emitter.hpp"
#include "agora/core/event.hpp"
#include "agora/core/instrument.hpp"
#include "agora/core/snapshot.hpp"
#include "agora/core/types.hpp"

namespace agora {

struct OrderView {
  OrderId id{};
  SourceId source{};
  Side side{};
  Price price{};
  Qty remaining{};
};

template <class B>
concept OrderBook = std::constructible_from<B, const InstrumentSpec&> &&
    requires(B& b, const B& cb, EventEmitter& em, OrderId id, OrderId id2, SourceId src, Side side, Price px,
             Qty qty, TimeInForce tif, CancelReason why, const InstrumentSpec& spec) {
  // Whether this variant can represent a (valid) instrument; checked at registration.
  { B::supports(spec) } -> std::same_as<SpecError>;
  { cb.resting_count() } -> std::convertible_to<std::size_t>;
  { cb.best_bid() } -> std::same_as<std::optional<Price>>;
  { cb.best_ask() } -> std::same_as<std::optional<Price>>;
  { cb.find(id) } -> std::same_as<std::optional<OrderView>>;
  // Match an accepted incoming order, then rest (GTC) or cancel the residual
  // with `why`. FOK performs an all-or-nothing preflight first.
  // Pre: id fresh; px/qty validated; if tif == GTC then resting_count() < capacity.
  { b.submit(id, src, side, px, qty, tif, why, em) } -> std::same_as<void>;
  // Pre: find(id) has a value.
  { b.cancel(id, em) } -> std::same_as<void>;
  // Remove `id`, emit OrderReplaced, then submit `id2` as GTC (may trade).
  // Pre: find(id) has a value; id2 fresh; px/qty validated.
  { b.replace(id, id2, px, qty, em) } -> std::same_as<void>;
  // Cancel every resting order, ascending OrderId, reason SessionEnd.
  { b.expire_all(em) } -> std::same_as<void>;
  { cb.snapshot() } -> std::same_as<BookSnapshot>;
  // Empty string when all internal invariants hold, else a description.
  { cb.check_invariants() } -> std::same_as<std::string>;
};

}  // namespace agora
