#pragma once
// Snapshot files: one ExchangeState, so that recovery need not replay the
// whole journal. A snapshot only saves time; the journal stays the authority.
//
//   file = FileHeader, CONFIG, INSTRUMENT*, SNAP_ROWS*, SNAP_MANIFEST
//
// The manifest comes last and the file gets its name only once synced, so a
// file without a manifest is never mistaken for a snapshot.

#include <string>
#include <vector>

#include "agora/replay/directory.hpp"
#include "agora/replay/journal.hpp"
#include "agora/replay/journal_format.hpp"

namespace agora::replay {

// Bytes depend only on the arguments: equal states give equal files, whichever
// engine they came from. Throws std::invalid_argument if the state does not
// belong to `meta` (other config or instruments).
Bytes encode_snapshot(const JournalMeta& meta, const ExchangeState& state);

// Accepts exactly what encode_snapshot() writes. The result is well formed but
// not checked for sense: Exchange::restore_state() does that. `why` explains
// any status but Ok.
ReadStatus decode_snapshot(std::span<const std::uint8_t> bytes, JournalMeta& meta, ExchangeState& state,
                           std::string& why);

// Writes the snapshot under snapshot_name(). Everything it covers must already
// be synced in the journal. Repeating it for the same state is harmless.
JournalError write_snapshot(Directory& dir, const JournalMeta& meta, const ExchangeState& state);

}  // namespace agora::replay
