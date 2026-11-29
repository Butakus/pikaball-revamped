#include <pikaball/net/network_match.hpp>

#include <algorithm>
#include <cassert>

namespace pika::net {

NetworkMatch::NetworkMatch(const FieldSide local_side, const std::uint8_t input_delay,
                           const std::uint8_t max_prediction, const std::uint32_t seed, const int win_score) :
  session_(local_side, input_delay, max_prediction),
  match_(seed, win_score)
{}

MatchEvents NetworkMatch::advance() {
  if (!session_.ready()) {
    return {};
  }
  roll_back();

  MatchEvents events = run_tick(session_.current_tick());
  session_.advance();
  forget_confirmed_ticks();

  // The match only ends after a confirmed tick: a predicted one could still change
  events.finished = finished_;
  return events;
}

bool NetworkMatch::roll_back() {
  const auto wrong = session_.take_misprediction();
  if (!wrong) {
    return false;
  }
  // The earliest wrong tick is never confirmed before it's reported, so its snapshot is still here
  assert(*wrong >= history_start_ && *wrong < history_start_ + history_.size());
  const std::size_t index = *wrong - history_start_;
  match_ = history_[index].before;
  history_.erase(history_.begin() + static_cast<std::ptrdiff_t>(index), history_.end());

  for (std::uint32_t tick = *wrong; tick < session_.current_tick(); ++tick) {
    run_tick(tick);
    ++resimulated_ticks_;
  }
  ++rollbacks_;
  return true;
}

MatchEvents NetworkMatch::run_tick(const std::uint32_t tick) {
  assert(tick == history_start_ + history_.size());
  const TickInput input = session_.input(tick);
  history_.push_back({.before = match_, .events = {}});
  history_.back().events = match_.advance(input);
  return history_.back().events;
}

void NetworkMatch::forget_confirmed_ticks() {
  // The ticks before both the confirmed ticks and the current one are final.
  // Later mispredictions are always at or after the confirmed ticks, so their snapshots are kept.
  const std::uint32_t final_ticks = std::min(session_.confirmed_ticks(), session_.current_tick());
  while (history_start_ < final_ticks && !history_.empty()) {
    if (history_.front().events.finished) {
      finished_ = true;
    }
    history_.pop_front();
    ++history_start_;
  }
}

} // namespace pika::net
