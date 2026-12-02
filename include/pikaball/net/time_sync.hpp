#ifndef PIKA_NET_TIME_SYNC_HPP
#define PIKA_NET_TIME_SYNC_HPP

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace pika::net {

/**
 * Keeps the two machines of a network game running at the same time.
 *
 * Both machines run at the same frame rate, but they don't start at the same instant, and a machine that misses
 * its frame time (a slow frame) falls behind for good. The machine ahead then gets the other one's inputs late:
 * it predicts more (rollback), or waits (lockstep), while the other one has inputs to spare.
 *
 * Each tick, both machines measure their input margin: how many of the other machine's inputs they hold beyond
 * the ones they need (negative when they predict). The margin of the other machine comes in its messages.
 * If this machine is k ticks ahead, its margin is about k ticks smaller, and the other machine's is k ticks larger:
 * the difference is 2k, and the latency cancels out (it shrinks both margins the same).
 *
 * The difference is averaged over a window of ticks. When this machine is at least a tick ahead, it slows down
 * a little (each frame a bit longer) until it's centered. Only the machine ahead slows down: the other one
 * measures that it's behind, and does nothing.
 *
 * When the other machine stops sending (it froze, or the network did), its last margin gets out of date, and the
 * offset is changing: the measurement in progress is dropped, and a new one starts when its messages come back.
 *
 * The margins are whole ticks, so offsets below a tick can't be told apart: centered machines measure between
 * 0 and half a tick. A tick ahead or more is always detected, and the correction aims at half a tick ahead.
 *
 * Fine sync, below a tick: the caller waits a little for the other machine's input of each tick before predicting
 * it, and reports how long it waited (on_wait). A machine that keeps waiting longer than a short target, while the
 * other one doesn't need to wait, is running a bit too early: it makes its next frames a little longer, until the
 * other machine's input arrives just after its tick starts. Like in lockstep, the machine ahead then waits about
 * the latency, and nothing is predicted unless an input is really late.
 * It looks at the last few ticks (not a single one), so the network jitter doesn't move the schedules back and
 * forth: the shortest wait of the window must be over the target, and the other machine must have had no wait on
 * at least one of those ticks. Two machines that both have to wait (a high latency) don't move at all.
 */
class TimeSync {
public:
  // Ticks averaged for each measurement
  constexpr static unsigned int window_ticks {32};
  // Smallest offset corrected (ticks)
  constexpr static double min_ticks_ahead {1.0};
  // The offset that the correction aims at (ticks): see above
  constexpr static double target_ticks_ahead {0.5};
  // Most a frame is made longer, as a fraction of a frame
  constexpr static double max_stretch {0.1};
  // From this offset on (ticks), frames can be made longer, to correct it faster
  constexpr static double far_ticks_ahead {3.0};
  constexpr static double max_stretch_far {0.2};

  /**
   * Take the margins of a tick. Call it once per tick.
   * @param local_margin This machine's input margin now (ticks)
   * @param remote_margin The other machine's input margin, from its last message (ticks).
   *        Nothing if it's unknown or out of date (no recent message): the measurement in progress restarts.
   * @return How much longer this tick's frame should be, as a fraction of a frame (0 to max_stretch_far)
   */
  double on_tick(int local_margin, std::optional<int> remote_margin);

  // Fine sync: the wait for the other machine's input that it aims at, the most a frame is made longer,
  // and the number of ticks it looks at
  constexpr static std::chrono::nanoseconds target_wait {std::chrono::milliseconds {2}};
  constexpr static std::chrono::nanoseconds max_fine_stretch {std::chrono::milliseconds {2}};
  constexpr static std::size_t wait_window_ticks {8};

  /**
   * Fine sync: take the wait for the other machine's input of the tick that's about to run. Call it once per tick.
   * @param wait How long the tick waited for the other machine's input. If it was predicted (it didn't arrive),
   *        the time waited before predicting.
   * @param remote_margin The other machine's input margin, from its last message (ticks).
   *        Nothing if it's unknown or out of date. 0 or more: it had this machine's input in time (no wait).
   * @return How much longer the next frame should be (0 to max_fine_stretch)
   */
  std::chrono::nanoseconds on_wait(std::chrono::nanoseconds wait, std::optional<int> remote_margin);

  /** @return The last measurement: ticks this machine is ahead of the other one (negative: behind) */
  [[nodiscard]] double ticks_ahead() const { return ticks_ahead_; }

private:
  // Measurement in progress: number of ticks and sum of the margin differences
  unsigned int samples_ {0};
  std::int64_t difference_sum_ {0};
  double ticks_ahead_ {0.0};
  // Correction in progress: the frames left to stretch, and how much
  unsigned int slow_frames_left_ {0};
  double stretch_ {0.0};

  // Fine sync: the waits of the last ticks, and whether the other machine had to wait on them (a ring)
  std::array<std::chrono::nanoseconds, wait_window_ticks> waits_ {};
  std::array<bool, wait_window_ticks> remote_waited_ {};
  std::size_t next_wait_ {0};
  std::size_t wait_samples_ {0};
};

} // namespace pika::net

#endif // PIKA_NET_TIME_SYNC_HPP
