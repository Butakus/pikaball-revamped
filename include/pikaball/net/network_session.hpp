#ifndef PIKA_NET_NETWORK_SESSION_HPP
#define PIKA_NET_NETWORK_SESSION_HPP

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <pikaball/input.hpp>
#include <pikaball/physics/physics_common.hpp>

#include "protocol.hpp"
#include "time_sync.hpp"

namespace pika::net {

/**
 * Input exchange of a network game, using deterministic lockstep.
 *
 * Both machines run the same simulation, and only exchange their players' inputs.
 * A tick (a simulated frame) can only run once both inputs for it are known, and both machines
 * then apply exactly the same TickInput, so the games stay identical.
 *
 * Input delay: the local input read at tick t is applied at tick t + input_delay (on both machines),
 * so it has input_delay frames to reach the other machine before it's needed. Ticks 0 to input_delay - 1
 * have idle inputs, known by both machines without any message.
 *
 * Messages: each Input message carries all the local inputs that the other machine hasn't acknowledged yet
 * (up to max_inputs_per_message), plus the acknowledgement of the inputs received from it.
 * A lost or reordered datagram is repaired by the next one, without resend timers.
 *
 * Prediction (for rollback): with max_prediction > 0, a tick can also run before the remote input arrives,
 * up to max_prediction ticks ahead of the last remote input received. The remote player is predicted to keep
 * the directions of their last known input, without pressing power hit or pause. The session keeps the
 * predictions it handed out, and when the real input arrives and differs, it reports the earliest wrong tick
 * (take_misprediction): the caller must then restore its state before that tick and simulate again.
 * With max_prediction = 0, it's plain lockstep: a tick only runs with both real inputs.
 *
 * Time sync: each scheduled local input also measures how far this machine is ahead of the other one
 * (see TimeSync), from the inputs held and the other machine's messages. And with rollback, the caller reports how
 * long each tick waited for the remote input before running (record_wait), for the fine sync below a tick.
 * When it's ahead, take_frame_stretch() tells the caller to make its frames a bit longer.
 *
 * State checks: every check_interval_ticks confirmed ticks, the caller hands a hash of its match
 * (add_state_check). Each message carries the newest one, and the session compares the other machine's checks
 * with its own: if they differ, the matches differ (a bug, or builds that don't compute the same), and
 * state_mismatch() reports it. It only detects it: nothing is repaired.
 *
 * This class only holds the logic, it doesn't send anything: the caller moves the messages
 * (make_message / receive_message), so it can be tested without sockets.
 *
 * The inputs of the whole match are kept in memory: 2 bytes per tick and player (about 400 KB per hour).
 */
class NetworkSession {
public:
  /**
   * @param local_side Side of the player of this machine
   * @param input_delay Ticks between reading a local input and applying it.
   *        With 0, each tick waits for the other machine's input of that same tick: only fine on a LAN.
   * @param max_prediction Ticks that can run ahead of the remote input, with a predicted one.
   *        0 (lockstep): every tick waits for the real remote input.
   * @param match_number Number of the match on the connection: the messages of other matches are ignored
   */
  NetworkSession(FieldSide local_side, std::uint8_t input_delay, std::uint8_t max_prediction = 0,
                 std::uint8_t match_number = 0);

  /**
   * Schedule the local input for tick current_tick() + input_delay.
   * Call it at least once per tick. Only the first call for a tick is scheduled: the power hit and pause
   * presses of later calls (e.g. while waiting for the other machine) are kept for the next tick, so they're not lost.
   * @return True if the input was scheduled (a new input to send), false if it was only kept for the next tick
   */
  bool add_local_input(const SideInput& input);

  /**
   * @return True if the current tick can be simulated: the local input is known, and the remote one is known
   *         or can be predicted (no more than max_prediction ticks ahead of the last one received)
   */
  [[nodiscard]] bool ready() const;

  /** @return The input for the current tick. Only valid if ready(). Same as input(current_tick()). */
  [[nodiscard]] TickInput current_input() { return input(current_tick_); }

  /**
   * The input to simulate a tick with: the real inputs, or the local one and a prediction of the remote one.
   * The settings come from whichever input has them (the host's).
   * The prediction is recorded: when the real input arrives, it's compared with it.
   * Use it for the current tick (if ready()), and to simulate the earlier ticks again after a misprediction.
   * @param tick A tick up to the current one, from the earliest misprediction (or the current tick) on
   */
  [[nodiscard]] TickInput input(std::uint32_t tick);

  /** Move to the next tick, after simulating the current one. Only if ready(). */
  void advance();

  /** @return The tick to simulate next (0 at the start of the match) */
  [[nodiscard]] std::uint32_t current_tick() const { return current_tick_; }

  /**
   * @return The number of ticks with both real inputs: ticks before it are final (never simulated again).
   *         It can be past the current tick (inputs known, but not simulated yet).
   */
  [[nodiscard]] std::uint32_t confirmed_ticks() const;

  /** @return The number of simulated ticks that used a predicted remote input, still waiting for the real one */
  [[nodiscard]] std::uint32_t predicted_ticks() const { return static_cast<std::uint32_t>(predictions_.size()); }

  /**
   * The earliest simulated tick whose prediction was wrong, since the last call.
   * The caller must restore its state before that tick, and simulate again from it up to the current tick
   * (with input()). It's never more than max_prediction ticks before the current one.
   * @return The tick, or nothing if all the predictions were right
   */
  [[nodiscard]] std::optional<std::uint32_t> take_misprediction();

  /** @return True if the remote input of the current tick has arrived (it doesn't need a prediction) */
  [[nodiscard]] bool has_remote_input() const { return current_tick_ < remote_inputs_.size(); }

  /**
   * Report how long the current tick waited for the remote input before running (fine time sync).
   * Call it once per tick, before running it.
   * @param wait The time from the start of the tick's step until the remote input arrived,
   *        or until the tick ran with a prediction
   */
  void record_wait(std::chrono::nanoseconds wait);

  /**
   * How much longer the frame of the tick run last should be, to stay in time with the other machine.
   * @param frame_duration The duration of that frame, without the stretch
   * @return The time to add (0 if not ahead). Once per tick: later calls return 0.
   */
  [[nodiscard]] std::chrono::nanoseconds take_frame_stretch(std::chrono::nanoseconds frame_duration);

  /** @return The last measurement of the ticks this machine is ahead of the other one (negative: behind) */
  [[nodiscard]] double ticks_ahead() const { return time_sync_.ticks_ahead(); }

  /** @return True once a message of this match has arrived from the other machine (it's playing it too) */
  [[nodiscard]] bool heard_from_peer() const { return heard_from_peer_; }

  // Ticks between state checks
  constexpr static std::uint32_t check_interval_ticks {16};
  // Local checks kept to compare with the other machine's (it may be behind)
  constexpr static std::size_t kept_checks {32};

  /**
   * Hand the hash of the match after a number of confirmed ticks (a multiple of check_interval_ticks),
   * to send and to compare with the other machine's. In order: each one after the previous one.
   */
  void add_state_check(const StateCheck& check);

  /** @return The first state check where the two machines differ (its ticks), or nothing if none did */
  [[nodiscard]] std::optional<std::uint32_t> state_mismatch() const { return state_mismatch_; }
  /** @return The number of state checks compared that matched */
  [[nodiscard]] std::uint32_t matched_checks() const { return matched_checks_; }

  /** @return The Input message to send now: the unacknowledged local inputs and our ack */
  [[nodiscard]] std::vector<std::uint8_t> make_message() const;

  /**
   * Take the inputs and ack from an Input message of the other machine.
   * Duplicated, old and reordered messages are fine. Messages of another match are ignored.
   * @return False if the datagram is not a valid Input message (it's ignored)
   */
  bool receive_message(std::span<const std::uint8_t> datagram);

private:
  FieldSide local_side_;
  std::uint8_t input_delay_;
  std::uint8_t max_prediction_;
  std::uint8_t match_number_;
  std::uint32_t current_tick_ {0};
  bool heard_from_peer_ {false};

  // Inputs of each player, indexed by tick. Always contiguous from tick 0.
  std::vector<SideInput> local_inputs_;
  std::vector<SideInput> remote_inputs_;
  // Number of local inputs the other machine has acknowledged (it holds all ticks below this one)
  std::uint32_t remote_received_ {0};
  // Power hit and pause presses that arrived after the input for the tick was scheduled
  SideInput carried_presses_ {};
  // Remote inputs predicted for the ticks after the last one received (the first is for tick remote_inputs_.size())
  std::deque<SideInput> predictions_;
  // Earliest tick whose prediction was wrong, not taken yet
  std::optional<std::uint32_t> misprediction_;

  TimeSync time_sync_;
  // Input margin of the other machine, from its newest message (none before the first one)
  std::optional<int> remote_margin_;
  // Inputs the other machine had sent in its newest message (older, reordered messages are ignored)
  std::uint32_t remote_sent_ {0};
  // Local inputs scheduled since the other machine's last message with a new input
  unsigned int ticks_without_message_ {0};
  // After this many, its margin is out of date: it (or the network) has stalled
  constexpr static unsigned int stall_ticks {3};
  // Stretch of the frame of the tick scheduled last, not taken yet: from the whole-tick sync (a fraction of
  // a frame), and from the fine sync
  double frame_stretch_ {0.0};
  std::chrono::nanoseconds fine_stretch_ {0};

  /** @return The other machine's input margin, if its messages are recent */
  [[nodiscard]] std::optional<int> recent_remote_margin() const;

  // Margins are clamped to this (a broken peer can't overflow the measurement)
  constexpr static int max_margin {1000};

  /** @return The input margin with these numbers of inputs (see TimeSync) */
  [[nodiscard]] int input_margin(std::uint64_t remote_inputs, std::uint64_t local_inputs) const;

  /** @return The prediction of the remote input after the last one received */
  [[nodiscard]] SideInput predict_remote() const;

  // Our newest state checks (the oldest first)
  std::deque<StateCheck> local_checks_;
  // The other machine's newest check not compared yet (we don't have ours for it yet)
  std::optional<StateCheck> remote_check_;
  // Ticks of the newest check compared: older ones of the other machine are ignored (they're resent)
  std::uint32_t compared_ticks_ {0};
  std::optional<std::uint32_t> state_mismatch_;
  std::uint32_t matched_checks_ {0};

  /** Compare the other machine's pending check with ours, if we have it */
  void compare_checks();
};

} // namespace pika::net

#endif // PIKA_NET_NETWORK_SESSION_HPP
