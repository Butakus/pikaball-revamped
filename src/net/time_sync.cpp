#include <pikaball/net/time_sync.hpp>

#include <algorithm>
#include <cmath>

namespace pika::net {

double TimeSync::on_tick(const int local_margin, const std::optional<int> remote_margin) {
  if (!remote_margin) {
    // The samples so far don't tell the offset any more
    samples_ = 0;
    difference_sum_ = 0;
  }
  if (slow_frames_left_ > 0) {
    // The margins change while slowing down: measure again after it
    --slow_frames_left_;
    return stretch_;
  }
  if (!remote_margin) {
    return 0.0;
  }

  difference_sum_ += *remote_margin - local_margin;
  ++samples_;
  if (samples_ < window_ticks) {
    return 0.0;
  }
  ticks_ahead_ = static_cast<double>(difference_sum_) / (2.0 * window_ticks);
  samples_ = 0;
  difference_sum_ = 0;

  if (ticks_ahead_ >= min_ticks_ahead) {
    // Give back the extra ticks over the next frames, each one a little longer (more when far ahead)
    const double correction = ticks_ahead_ - target_ticks_ahead;
    const double limit = ticks_ahead_ >= far_ticks_ahead ? max_stretch_far : max_stretch;
    slow_frames_left_ = static_cast<unsigned int>(std::ceil(correction / limit));
    stretch_ = correction / slow_frames_left_;
  }
  return 0.0;
}

std::chrono::nanoseconds TimeSync::on_wait(const std::chrono::nanoseconds wait,
                                           const std::optional<int> remote_margin) {
  waits_[next_wait_] = wait;
  remote_waited_[next_wait_] = !remote_margin || *remote_margin < 0;
  next_wait_ = (next_wait_ + 1) % wait_window_ticks;
  wait_samples_ = std::min(wait_samples_ + 1, wait_window_ticks);
  if (wait_samples_ < wait_window_ticks) {
    return std::chrono::nanoseconds::zero();
  }

  // Always waiting more than the target, and the other machine didn't need to wait (at least once): too early
  const std::chrono::nanoseconds shortest = *std::ranges::min_element(waits_);
  const bool remote_always_waited = std::ranges::all_of(remote_waited_, [](const bool waited) { return waited; });
  if (shortest <= target_wait || remote_always_waited) {
    return std::chrono::nanoseconds::zero();
  }
  const std::chrono::nanoseconds stretch = std::min(shortest - target_wait, max_fine_stretch);
  // The next ticks start that much later: the waits of the window would have been that much shorter
  for (std::chrono::nanoseconds& past_wait : waits_) {
    past_wait = std::max(past_wait - stretch, std::chrono::nanoseconds::zero());
  }
  return stretch;
}

} // namespace pika::net
