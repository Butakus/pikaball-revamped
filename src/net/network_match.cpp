#include <pikaball/net/network_match.hpp>

#include <algorithm>
#include <cassert>
#include <utility>
#include <vector>

namespace pika::net {

namespace {

/**
 * A sound of a tick simulated again: play it late, unless it was already played for that tick.
 * @param sound The sound of the tick now
 * @param played The sound already played for that tick (updated)
 * @param late The late sound to play (only one per channel: the first one)
 */
template <typename Sound>
void play_once(const Sound sound, Sound& played, Sound& late) {
  if (sound != Sound::None && sound != played) {
    played = sound;
    if (late == Sound::None) {
      late = sound;
    }
  }
}

/** Play a late sound with the current tick if the channel is free; otherwise it waits for the next tick */
template <typename Sound>
void add_late(Sound& sound, Sound& late) {
  if (sound == Sound::None) {
    sound = std::exchange(late, Sound::None);
  }
}

} // namespace

NetworkMatch::NetworkMatch(const FieldSide local_side, const std::uint8_t input_delay,
                           const std::uint8_t max_prediction, const std::uint8_t match_number,
                           const std::uint32_t seed, const MatchSettings& settings) :
  session_(local_side, input_delay, max_prediction, match_number),
  match_(seed, settings)
{}

MatchEvents NetworkMatch::advance() {
  if (!session_.ready()) {
    return {};
  }
  roll_back();

  MatchEvents events = run_tick(session_.current_tick());
  history_.back().played = {
    .left = events.sound_left, .right = events.sound_right, .ball = events.ball_sound,
  };
  session_.advance();
  forget_confirmed_ticks();

  // The sounds that only appeared when a wrong prediction was corrected
  add_late(events.sound_left, late_sounds_.left);
  add_late(events.sound_right, late_sounds_.right);
  add_late(events.ball_sound, late_sounds_.ball);

  // The game ends (music) and the match closes only after a confirmed tick: a predicted one could still change
  events.game_over = std::exchange(game_over_, false);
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
  const auto first = history_.begin() + static_cast<std::ptrdiff_t>(index);
  match_ = first->before;
  std::vector<Sounds> played;
  played.reserve(history_.size() - index);
  for (auto record = first; record != history_.end(); ++record) {
    played.push_back(record->played);
  }
  history_.erase(first, history_.end());

  // A sound is played at most once per tick: a new one is played late, one that's gone can't be taken back
  for (const Sounds& before : played) {
    const MatchEvents events = run_tick(history_start_ + static_cast<std::uint32_t>(history_.size()));
    Sounds& now = history_.back().played;
    now = before;
    play_once(events.sound_left, now.left, late_sounds_.left);
    play_once(events.sound_right, now.right, late_sounds_.right);
    play_once(events.ball_sound, now.ball, late_sounds_.ball);
    ++resimulated_ticks_;
  }
  ++rollbacks_;
  return true;
}

MatchEvents NetworkMatch::run_tick(const std::uint32_t tick) {
  assert(tick == history_start_ + history_.size());
  const TickInput input = session_.input(tick);
  history_.push_back({.before = match_, .events = {}, .played = {}});
  history_.back().events = match_.advance(input);
  return history_.back().events;
}

void NetworkMatch::forget_confirmed_ticks() {
  // The ticks before both the confirmed ticks and the current one are final.
  // Later mispredictions are always at or after the confirmed ticks, so their snapshots are kept.
  const std::uint32_t final_ticks = std::min(session_.confirmed_ticks(), session_.current_tick());
  while (history_start_ < final_ticks && !history_.empty()) {
    if (history_.front().events.game_over) {
      game_over_ = true;
    }
    if (history_.front().events.finished) {
      finished_ = true;
    }
    // The state after this tick is final: check it with the other machine's every few ticks.
    // It's the snapshot before the next tick, or the match itself if this is the last tick run.
    const std::uint32_t ticks = history_start_ + 1;
    if (ticks % NetworkSession::check_interval_ticks == 0) {
      const Match& after = history_.size() > 1 ? history_[1].before : match_;
      session_.add_state_check({.ticks = ticks, .hash = after.state_hash()});
    }
    history_.pop_front();
    ++history_start_;
  }
}

} // namespace pika::net
