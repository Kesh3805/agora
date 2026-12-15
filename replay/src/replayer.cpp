#include "agora/replay/replayer.hpp"

namespace agora::replay {

std::string describe(const ReplayReport& r) {
  const std::string done = std::to_string(r.commands) + " commands, " + std::to_string(r.events) + " events equal";
  if (r.divergence) {
    const Divergence& d = *r.divergence;
    return "first divergence at ingress " + std::to_string(d.ingress_seq) + ", event " + std::to_string(d.event_seq) +
           "\n  recorded: " + (d.recorded ? format_event_full(*d.recorded) : "(none)") +
           "\n  replayed: " + (d.replayed ? format_event_full(*d.replayed) : "(none)") + "\n  before it: " + done;
  }
  if (r.stopped != ReadStatus::End) return "journal unreadable (" + std::string(to_string(r.stopped)) + ") after " + done;
  return done;
}

}  // namespace agora::replay
