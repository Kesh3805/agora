#!/usr/bin/env python3
"""Mutation check: inject one known bug at a time and require a test to fail.

A passing suite only means something if it fails when the code is wrong. Each
mutant is a small textual change; a mutant no suite catches is a test gap.
Files are edited in place and restored, so this refuses to run on a dirty
tree. Intended for CI: .github/workflows/mutation.yml.

Usage: python3 scripts/mutate.py [--shard I/N] [--preset debug] [--list]
"""
from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MAP = "core/include/agora/core/fixed_hash_map.hpp"
BITS = "book/include/agora/book/hier_bitmap.hpp"
CANON = "core/src/canonical.cpp"
FRAME = "replay/src/frame.cpp"
STATE = "venue/include/agora/venue/exchange_state.hpp"
VENUE = "venue/include/agora/venue/exchange.hpp"
JRNL = "replay/src/journal_format.cpp"
JOURNAL = "replay/src/journal.cpp"
SNAP = "replay/src/snapshot.cpp"
JEX = "replay/include/agora/replay/journaled_exchange.hpp"
REPLAY = "replay/include/agora/replay/replayer.hpp"
MD = "feed/src/market_data.cpp"
MOLD = "feed/src/mold.cpp"
REBUILD = "feed/src/reconstructor.cpp"
INDEX = "feed/include/agora/feed/order_index.hpp"
LADDER = "feed/include/agora/feed/price_ladder.hpp"
HANDLER = "feed/src/handler.cpp"
ITCH = "feed/src/itch.cpp"
CRC = "core/include/agora/core/crc32c.hpp"

# (name, file, original text (must occur exactly once), replacement)
MUTANTS = [
    ("map-erase-keeps-slot", MAP, "    slots_[hole].reset();\n", ""),
    ("map-shift-boundary", MAP, "hole <= j ? (hole < h && h <= j)", "hole <= j ? (hole <= h && h <= j)"),
    ("map-shift-wraparound", MAP, ": (hole < h || h <= j);", ": (hole < h && h <= j);"),
    ("map-accepts-marker", MAP, "size_ >= max_ || !Slot::storable(v)", "size_ >= max_"),
    ("map-capacity-off-by-one", MAP, "if (size_ >= max_ ||", "if (size_ > max_ ||"),
    ("map-fibonacci-hash", MAP, "    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;\n    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;\n    return z ^ (z >> 31);",
     "    return (z * 0x9E3779B97F4A7C15ull) >> 49;"),
    ("bitmap-set-skips-parent", BITS, "if (!was_zero) return;", "if (was_zero || true) return;"),
    ("bitmap-clear-skips-parent", BITS, "if (w != 0) return;", "return;"),
    ("bitmap-next-skips-word", BITS, "pos = (pos >> 6) + 1;", "pos = (pos >> 6) + 2;"),
    ("codec-price-qty-swapped", CANON, "r.u8(tif) && r.i64(c.price) && r.i64(c.qty)", "r.u8(tif) && r.i64(c.qty) && r.i64(c.price)"),
    ("codec-normalizes-side", CANON, "  c.side = static_cast<Side>(side);", "  c.side = side > 2 ? Side{} : static_cast<Side>(side);"),
    ("codec-skips-event-check", CANON, "  if (!emittable(e)) return false;\n", "  (void)emittable(e);\n"),
    ("crc-wrong-polynomial", CRC, "0x82F63B78u", "0xEDB88320u"),
    ("frame-ignores-header-crc", FRAME, "if (!read || crc32c(rest.first(kFrameHeaderBytes - 4)) != header_crc)", "if (!read)"),
    ("frame-ignores-body-crc", FRAME, "if (crc32c(body) != body_crc) return FrameStatus::BadBody;", ""),
    ("frame-ignores-sequence", FRAME, "  if (seq != expected_seq_) return FrameStatus::BadSequence;\n", ""),
    ("frame-ignores-reserved", FRAME, " || reserved != 0", ""),
    ("frame-wrong-seq-as-cut", FRAME, "  if (seq != expected_seq_) return FrameStatus::BadSequence;\n\n  if (rest.size() - kFrameHeaderBytes < body_len) return FrameStatus::ShortBody;\n",
     "  if (rest.size() - kFrameHeaderBytes < body_len) return FrameStatus::ShortBody;\n  if (seq != expected_seq_) return FrameStatus::BadSequence;\n"),
    ("venue-accepts-order-id-0", STATE, "if (c.first_order_id == kNoOrder)", "if (false)"),
    ("restore-accepts-crossed-book", STATE, "best_bid->price >= best_ask->price", "best_bid->price > best_ask->price"),
    ("restore-forgets-exec-id", VENUE, "    next_exec_id_ = s.next_exec_id;\n", ""),
    ("restore-forgets-session", VENUE, "      v.session = in.session;\n", ""),
    ("restore-forgets-idempotency", VENUE, "      restore_dedup(s.idempotency);\n", "      dedup_entries_.clear();\n"),
    ("export-ring-wrong-phase", VENUE, "const std::size_t slot = src.base + (oldest + k) % w;", "const std::size_t slot = src.base + (oldest * 0 + k) % w;"),
    ("journal-drops-last-flag", JRNL, "events.empty() ? kFlagLast : std::uint8_t{0}", "std::uint8_t{0}"),
    ("journal-cut-txn-is-clean", JRNL, 'if (s == ReadStatus::End && part > 0) return fail(ReadStatus::CutOff, "transaction without its last part");', ""),
    ("journal-ignores-ingress-gap", JRNL, 'if (ingress != next_ingress_) return fail(ReadStatus::Invalid, "command sequence gap or repeat");', ""),
    ("journal-mark-covers-itself", JRNL, "      proven_end_ = offset;", "      proven_end_ = kFileHeaderBytes + frames_.position();"),
    ("replay-compares-count-only", REPLAY, "canonical::first_divergence(txn.events, got)", "txn.events.size() == got.size() ? -1 : 0"),
    ("writer-acks-without-sync", JOURNAL, "    if (!file_->sync()) return false;\n", ""),
    ("writer-close-before-sync", JOURNAL, "  if (!flush(true)) return false;\n  encoder_", "  if (!flush(false)) return false;\n  encoder_"),
    ("recover-skips-final-sync", JOURNAL, "if (!dir.rewrite(rep.chunk, rep.proven))", "if (const auto f = dir.open_append(rep.chunk); !f || !f->sync())"),
    ("recover-loses-the-tail", JOURNAL, "if (!write_file(dir, name, tail)) return io(\"cannot save the discarded tail\");", ""),
    ("recover-ignores-proof", JOURNAL, "if (later.proof)", "if (later.proof && false)"),
    ("recover-ignores-chunk-chain", JOURNAL, "h.prev_close_crc != prev_crc ||", ""),
    ("recover-ignores-longer-snapshot", JOURNAL, "snapshots.front() > rep.last_ingress", "false"),
    ("snapshot-before-journal-sync", JEX, "writer_->commit(true)", "writer_->commit(false)"),
    ("snapshot-believes-its-name", JEX, "state.next_ingress_seq != covered + 1", "false"),
    ("snapshot-accepts-noncanonical", SNAP, "if (!std::equal(again.begin(), again.end(), bytes.begin(), bytes.end()))", "if (again.empty())"),
    ("recover-ignores-require", JOURNAL, "if (rep.last_ingress < opt.require_ingress)", "if (false)"),
    ("mold-little-endian", MOLD, "v = (v << 8) | x;", "v = (v >> 8) | (std::uint64_t{x} << (8 * (b.size() - 1)));"),
    ("mold-accepts-trailing-bytes", MOLD, "  if (!rest.empty()) return MoldStatus::TrailingBytes;\n", ""),
    ("mold-accepts-seq-wrap", MOLD, "if (p.first_seq > std::numeric_limits<std::uint64_t>::max() - p.messages())", "if (false)"),
    ("md-accepts-longer-message", MD, "if (bytes.size() != size)", "if (bytes.size() < size)"),
    ("publish-shows-ioc-residual", MD, "if (why != CancelReason::UserRequested && why != CancelReason::SessionEnd) continue;", "(void)why;"),
    ("publish-names-the-taker", MD, "m.order = e.other_order_id;", "m.order = e.order_id;"),
    ("publish-trading-replace-as-one", MD, "if (!traded) {", "if (!traded || !events.empty()) {"),
    ("rebuild-replace-takes-old-side", REBUILD, "e.new_order, level.side, ", "e.new_order, opposite(level.side), "),
    ("rebuild-joins-front-of-queue", REBUILD, "orders_[at] = {id, qty, level.last, kNone, l};\n  (level.last == kNone ? level.first : orders_[level.last].next) = at;\n  level.last = at;",
     "orders_[at] = {id, qty, kNone, level.first, l};\n  (level.first == kNone ? level.last : orders_[level.first].prev) = at;\n  level.first = at;"),
    ("rebuild-keeps-empty-level", REBUILD, "if (level.first == kNone) {", "if (level.first == kNone && level.side == Side::Buy) {"),
    ("rebuild-loses-back-link", REBUILD, "  (o.next == kNone ? level.last : orders_[o.next].prev) = o.prev;\n", "  if (o.next == kNone) level.last = o.prev;\n"),
    ("rebuild-best-price-last", REBUILD.replace("src/reconstructor.cpp", "include/agora/feed/reconstructor.hpp"), "? price : ~price;", "? ~price : price;"),
    ("index-trusts-the-hash", INDEX, "id_of(slots_[i].at) == id)", "(id_of(slots_[i].at) == id || true))"),
    ("index-erase-leaves-a-hole", INDEX, "if (from_home < ((i - hole) & mask_)) continue;", "if (from_home <= mask_) continue;"),
    ("index-erase-ignores-home", INDEX, "if (from_home < ((i - hole) & mask_)) continue;", "if (from_home > mask_) continue;"),
    ("ladder-first-start-stays", LADDER, "    if (key < starts_[p.block]) starts_[p.block] = key;\n", ""),
    ("ladder-split-wrong-half", LADDER, "if (key >= starts_[p.block + 1]) {", "if (key > starts_[p.block + 1] + 1) {"),
    ("rebuild-ignores-excess-qty", REBUILD, "if (e.qty > open) return ApplyError::TooMuchQty;\n    take(book->second, at, e.qty);", "take(book->second, at, e.qty > open ? open : e.qty);"),
    ("rebuild-forgets-level-total", REBUILD, "  level.total -= qty;\n", ""),
    ("rebuild-ignores-instrument", REBUILD, "if (level.instrument != e.instrument) return ApplyError::WrongInstrument;", ""),
    ("rebuild-trusts-snapshot-total", REBUILD, "levels_[level].total != l.total_qty)", "levels_[level].total < 0)"),
    ("handler-skips-the-gap", HANDLER, "  if (p.first_seq > next_) {", "  if (p.first_seq > next_) next_ = p.first_seq;\n  if (p.first_seq > next_) {"),
    ("handler-live-with-known-loss", HANDLER, "if (highest_ >= next_) return state_ = FeedState::Gapped;", ""),
    ("handler-applies-repeats", HANDLER, "seq < after && seq < next_ &&", "seq < after && seq + 1 < next_ &&"),
    ("handler-goes-on-when-invalid", HANDLER, "  if (state_ == FeedState::Invalid) return state_;\n", ""),
    ("handler-accepts-old-snapshot", HANDLER, "if (covered_seq + 1 < next_) return false;", ""),
    ("handler-hides-coverage-hole", HANDLER, "if (covered_seq + 1 != next_) new_range_ = true;", ""),
    ("handler-restarts-any-decoder", HANDLER, "if (!decoder_->can_restart()) return false;", ""),
    ("handler-believes-no-effect-always", HANDLER, "return d.status == MdDecode::Ok || d.status == MdDecode::NoEffect;", "return d.status != MdDecode::Length;"),
    ("rebuild-list-resets-session", REBUILD, "books_.try_emplace(e.instrument); is_new)", "books_.try_emplace(e.instrument); is_new || true)"),
    ("itch-little-endian", ITCH, "v = v << 8 | b[at + i];", "v |= std::uint64_t{b[at + i]} << (8 * i);"),
    ("itch-accepts-longer-message", ITCH, "if (b.size() != length)", "if (b.size() < length)"),
    ("itch-accepts-next-day", ITCH, "if (m.time >= kItchNsPerDay)", "if (m.time > kItchNsPerDay)"),
    ("itch-max-price-off-by-one", ITCH, "return m.price <= kItchMaxPrice;", "return m.price < kItchMaxPrice;"),
    ("itch-text-after-padding", ITCH, "(padding && c != ' ')", "(padding && c == 0)"),
    ("itch-wrong-offset-replace-price", ITCH, "if (!price(31)) return bad(31);", "if (!price(30)) return bad(31);"),
    ("itch-ignores-printable", ITCH, "e.printable = m.printable == 'Y';", ""),
    ("itch-ignores-operational-halt", ITCH, "stock->second.trading && !stock->second.operational ?", "stock->second.trading ?"),
    ("itch-halts-for-other-markets", ITCH, "if (m.market != 'Q') return {MdDecode::NoEffect, kNoOffset};", ""),
    ("itch-symbol-moves", ITCH, "if (locates_.contains(m.stock)) return bad(1);", ""),
    ("itch-ignores-symbol", ITCH, "stock == stocks_.end() || stock->second.symbol != m.stock)", "stock == stocks_.end())"),
    ("itch-goes-on-after-the-end", ITCH, "if (ended_) return bad(0);", ""),
    ("itch-empty-cross-is-a-trade", ITCH, "if (m.shares == 0) return {MdDecode::NoEffect, kNoOffset};", ""),
]
SUITES = ["agora_unit_tests", "agora_oracle_tests", "agora_property_tests", "agora_replay_tests", "agora_feed_tests"]


def run_suite(exe: Path) -> str:
    try:
        rc = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, timeout=300).returncode
    except subprocess.TimeoutExpired:
        return "HANG"
    return "pass" if rc == 0 else "FAIL"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--shard", default="1/1")
    ap.add_argument("--preset", default="debug")
    ap.add_argument("--list", action="store_true", help="check that every mutant still applies, then stop")
    args = ap.parse_args()

    texts = {}
    for name, file, old, _ in MUTANTS:
        texts.setdefault(file, (ROOT / file).read_bytes())
        n = texts[file].decode().replace("\r\n", "\n").count(old)
        if n != 1:
            sys.exit(f"{name}: original text occurs {n} times in {file}; update the mutant")
    if args.list:
        print(f"{len(MUTANTS)} mutants apply")
        return 0
    if subprocess.run(["git", "status", "--porcelain", "-uno"], cwd=ROOT, capture_output=True, text=True).stdout.strip():
        sys.exit("refusing to run: the working tree has uncommitted changes")

    i, n = (int(x) for x in args.shard.split("/"))
    build = ["cmake", "--build", "--preset", args.preset]
    tests = ROOT / "build" / args.preset / "tests"
    subprocess.run(build, cwd=ROOT, check=True, capture_output=True)
    clean = {s: run_suite(tests / s) for s in SUITES}
    print("unmodified code:", clean, flush=True)
    if set(clean.values()) != {"pass"}:
        sys.exit("the unmodified code must pass first")

    bad = []
    for name, file, old, new in MUTANTS[i - 1::n]:
        path = ROOT / file
        try:
            path.write_bytes(texts[file].decode().replace("\r\n", "\n").replace(old, new).encode())
            built = subprocess.run(build, cwd=ROOT, capture_output=True, text=True)
            if built.returncode != 0:
                print(f"INVALID   {name}: does not compile\n{built.stdout[-1500:]}", flush=True)
                bad.append(name)
                continue
            got = {s: run_suite(tests / s) for s in SUITES}
        finally:
            path.write_bytes(texts[file])
        caught = [s.removeprefix("agora_").removesuffix("_tests") + (" (hang)" if r == "HANG" else "") for s, r in got.items() if r != "pass"]
        print(f"{'caught   ' if caught else 'SURVIVED '} {name}: {', '.join(caught) or 'no suite failed'}", flush=True)
        if not caught:
            bad.append(name)
    print(f"{len(MUTANTS[i - 1::n]) - len(bad)} of {len(MUTANTS[i - 1::n])} caught; not caught: {bad or 'none'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
