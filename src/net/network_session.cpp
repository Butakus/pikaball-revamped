#include <pikaball/net/network_session.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <utility>

namespace pika::net {

NetworkSession::NetworkSession(const FieldSide local_side, const std::uint8_t input_delay,
                               const std::uint8_t max_prediction, const std::uint8_t match_number) :
  local_side_(local_side),
  input_delay_(input_delay),
  max_prediction_(max_prediction),
  match_number_(match_number),
  // The first input_delay ticks are idle for both players, and both machines know it
  local_inputs_(input_delay_),
  remote_inputs_(input_delay_),
  remote_received_(input_delay_)
{}

bool NetworkSession::add_local_input(const SideInput& input) {
  if (local_inputs_.size() > current_tick_ + input_delay_) {
    // The input for this tick is already scheduled: keep the presses for the next one
    carried_presses_.player.power_hit |= input.player.power_hit;
    carried_presses_.pause_toggle |= input.pause_toggle;
    return false;
  }
  SideInput scheduled = input;
  scheduled.player.power_hit |= carried_presses_.player.power_hit;
  scheduled.pause_toggle |= carried_presses_.pause_toggle;
  carried_presses_ = {};
  local_inputs_.push_back(scheduled);

  // Measure the time offset, once per tick (not while the other machine's margin is out of date)
  const std::optional<int> remote_margin = recent_remote_margin();
  ++ticks_without_message_;
  frame_stretch_ = time_sync_.on_tick(input_margin(remote_inputs_.size(), local_inputs_.size()), remote_margin);
  return true;
}

void NetworkSession::record_wait(const std::chrono::nanoseconds wait) {
  fine_stretch_ = time_sync_.on_wait(wait, recent_remote_margin());
}

std::chrono::nanoseconds NetworkSession::take_frame_stretch(const std::chrono::nanoseconds frame_duration) {
  // When both ask for a longer frame, the larger one
  const std::chrono::nanoseconds whole_tick {
    std::llround(std::exchange(frame_stretch_, 0.0) * static_cast<double>(frame_duration.count()))};
  return std::max(whole_tick, std::exchange(fine_stretch_, std::chrono::nanoseconds::zero()));
}

std::optional<int> NetworkSession::recent_remote_margin() const {
  return ticks_without_message_ < stall_ticks ? remote_margin_ : std::nullopt;
}

bool NetworkSession::ready() const {
  return current_tick_ < local_inputs_.size() &&
         current_tick_ < remote_inputs_.size() + std::size_t {max_prediction_};
}

TickInput NetworkSession::input(const std::uint32_t tick) {
  assert(tick <= current_tick_ && tick < local_inputs_.size());
  const SideInput& local = local_inputs_[tick];
  SideInput remote;
  if (tick < remote_inputs_.size()) {
    remote = remote_inputs_[tick];
  } else {
    // Predict it, and keep the prediction to check it when the real input arrives.
    // The ticks after the last remote input are simulated in order, so the predictions stay contiguous.
    const std::size_t index = tick - remote_inputs_.size();
    assert(index <= predictions_.size());
    remote = predict_remote();
    if (index == predictions_.size()) {
      predictions_.push_back(remote);
    } else {
      predictions_[index] = remote;
    }
  }
  const bool local_is_left = local_side_ == FieldSide::Left;
  return {
    .left = local_is_left ? local.player : remote.player,
    .right = local_is_left ? remote.player : local.player,
    .pause_toggle = local.pause_toggle || remote.pause_toggle,
    .settings = local.settings ? local.settings : remote.settings,
  };
}

void NetworkSession::advance() {
  if (ready()) {
    ++current_tick_;
  }
}

std::uint32_t NetworkSession::confirmed_ticks() const {
  return static_cast<std::uint32_t>(std::min(local_inputs_.size(), remote_inputs_.size()));
}

std::optional<std::uint32_t> NetworkSession::take_misprediction() {
  return std::exchange(misprediction_, std::nullopt);
}

int NetworkSession::input_margin(const std::uint64_t remote_inputs, const std::uint64_t local_inputs) const {
  // The remote inputs held beyond the ones needed: the local tick runs input_delay ticks before its input's tick
  return static_cast<int>(std::clamp<std::int64_t>(
    static_cast<std::int64_t>(remote_inputs) - static_cast<std::int64_t>(local_inputs) + input_delay_,
    -max_margin, max_margin));
}

SideInput NetworkSession::predict_remote() const {
  // The remote player keeps the same directions. Power hit and pause are single presses: predict none.
  SideInput prediction = remote_inputs_.empty() ? SideInput {} : remote_inputs_.back();
  prediction.player.power_hit = false;
  prediction.pause_toggle = false;
  return prediction;
}

std::vector<std::uint8_t> NetworkSession::make_message() const {
  // Send the oldest unacknowledged inputs first: the other machine needs them before the newer ones
  const std::size_t first = std::min<std::size_t>(remote_received_, local_inputs_.size());
  const std::size_t count = std::min(local_inputs_.size() - first, max_inputs_per_message);
  const auto window_begin = local_inputs_.begin() + static_cast<std::ptrdiff_t>(first);
  return encode_input({
    .match = match_number_,
    .received = static_cast<std::uint32_t>(remote_inputs_.size()),
    .first_tick = static_cast<std::uint32_t>(first),
    .inputs = {window_begin, window_begin + static_cast<std::ptrdiff_t>(count)},
    .check = local_checks_.empty() ? std::nullopt : std::optional {local_checks_.back()},
  });
}

void NetworkSession::add_state_check(const StateCheck& check) {
  assert(check.ticks % check_interval_ticks == 0);
  assert(local_checks_.empty() || check.ticks > local_checks_.back().ticks);
  local_checks_.push_back(check);
  if (local_checks_.size() > kept_checks) {
    local_checks_.pop_front();
  }
  compare_checks();
}

void NetworkSession::compare_checks() {
  if (!remote_check_) {
    return;
  }
  const auto local = std::ranges::find(local_checks_, remote_check_->ticks, &StateCheck::ticks);
  if (local == local_checks_.end()) {
    if (!local_checks_.empty() && remote_check_->ticks < local_checks_.front().ticks) {
      remote_check_.reset();  // Too old: ours is gone (a newer one of the other machine will come)
    }
    return;  // Otherwise ours is still to come
  }
  if (local->hash == remote_check_->hash) {
    ++matched_checks_;
  } else if (!state_mismatch_) {
    state_mismatch_ = local->ticks;
  }
  compared_ticks_ = remote_check_->ticks;
  remote_check_.reset();
}

bool NetworkSession::receive_message(const std::span<const std::uint8_t> datagram) {
  const auto message = decode_input(datagram);
  if (!message) {
    return false;
  }
  if (message->match != match_number_) {
    return true;  // Valid, but of another match (a late one of the previous match)
  }
  heard_from_peer_ = true;
  // Only a newer check than the ones compared or waiting (the same one comes in every message until the next)
  if (message->check && message->check->ticks > compared_ticks_ &&
      (!remote_check_ || message->check->ticks > remote_check_->ticks)) {
    remote_check_ = message->check;
    compare_checks();
  }
  // The ack only grows (an old, reordered message can carry a smaller one).
  // It can't be larger than the inputs we have sent.
  remote_received_ = std::clamp<std::uint32_t>(
    message->received, remote_received_, static_cast<std::uint32_t>(local_inputs_.size()));

  // The other machine's input margin when it sent the message (the same measure as ours, from its side):
  // the inputs it held from us, and its own inputs. Only from its newest message, and only if the window
  // wasn't cut (the cut window doesn't show all its inputs).
  const std::uint64_t sent = std::uint64_t {message->first_tick} + message->inputs.size();
  if (sent > remote_sent_) {
    ticks_without_message_ = 0;
  }
  if (message->inputs.size() < max_inputs_per_message && sent >= remote_sent_) {
    remote_sent_ = static_cast<std::uint32_t>(sent);
    remote_margin_ = input_margin(message->received, sent);
  }

  // Append the inputs that continue our list. Older ones are duplicates.
  // A gap can't happen with a well-behaved peer (it sends from our ack), so ignore it.
  for (std::size_t i = 0; i < message->inputs.size(); ++i) {
    const std::uint64_t tick = static_cast<std::uint64_t>(message->first_tick) + i;
    if (tick == remote_inputs_.size()) {
      const SideInput& real = message->inputs[i];
      // If this tick was simulated with a prediction, check it
      if (!predictions_.empty()) {
        if (predictions_.front() != real && !misprediction_) {
          misprediction_ = static_cast<std::uint32_t>(tick);
        }
        predictions_.pop_front();
      }
      remote_inputs_.push_back(real);
    }
  }
  return true;
}

} // namespace pika::net
