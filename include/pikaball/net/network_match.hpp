#ifndef PIKA_NET_NETWORK_MATCH_HPP
#define PIKA_NET_NETWORK_MATCH_HPP

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <vector>

#include <pikaball/input.hpp>
#include <pikaball/match.hpp>

#include "network_session.hpp"

namespace pika::net {

/**
 * The Match of a network game, driven by the inputs of both machines, with rollback.
 *
 * Each tick runs with the inputs from the NetworkSession: the real ones, or a prediction of the remote one
 * (up to max_prediction ticks ahead). When a prediction turns out wrong, the match goes back to its snapshot
 * from before that tick and simulates again up to the current tick with the corrected inputs.
 * With max_prediction = 0, nothing is predicted: it's plain lockstep, and it never rolls back.
 *
 * It keeps a snapshot (a copy of the Match) and the events of every tick that can still change:
 * the ticks after the last confirmed one (both real inputs known). That's at most max_prediction + 1 ticks.
 *
 * Effects that can't be undone are only presented once:
 * - Sounds: each tick's sounds are played when it first runs. When it runs again after a correction,
 *   only a sound that wasn't played for it yet is played (late, with the current tick).
 *   A sound that turns out wrong can't be taken back.
 * - The end of the game and of the match: only reported once their tick is confirmed.
 *
 * Every NetworkSession::check_interval_ticks confirmed ticks, it hands the hash of the match to the session,
 * which compares it with the other machine's (state_mismatch()).
 *
 * Like the NetworkSession, it doesn't send anything: the caller moves the messages, so it can be tested without sockets.
 */
class NetworkMatch {
public:
  /**
   * @param local_side Side of the player of this machine
   * @param input_delay Ticks between reading a local input and applying it (the same on both machines)
   * @param max_prediction Ticks that can run ahead of the remote input (each machine can choose its own)
   * @param match_number Number of the match on the connection (the same on both machines)
   * @param seed Seed of the match's random numbers (the same on both machines)
   * @param settings Settings at the start (the same on both machines). Then they come with the host's inputs.
   */
  NetworkMatch(FieldSide local_side, std::uint8_t input_delay, std::uint8_t max_prediction,
               std::uint8_t match_number, std::uint32_t seed, const MatchSettings& settings);

  /** Schedule the local input. See NetworkSession::add_local_input(). */
  bool add_local_input(const SideInput& input) { return session_.add_local_input(input); }
  /** @return The Input message to send now. See NetworkSession::make_message(). */
  [[nodiscard]] std::vector<std::uint8_t> make_message() const { return session_.make_message(); }
  /** Take an Input message of the other machine. See NetworkSession::receive_message(). */
  bool receive_message(const std::span<const std::uint8_t> datagram) { return session_.receive_message(datagram); }

  /** See NetworkSession::heard_from_peer() */
  [[nodiscard]] bool heard_from_peer() const { return session_.heard_from_peer(); }

  /** @return True if the current tick can run (see NetworkSession::ready()) */
  [[nodiscard]] bool ready() const { return session_.ready(); }

  /**
   * Run the current tick, after simulating the ticks with a wrong prediction again (if any). Only if ready().
   * @return The events to present: the sounds of the tick, plus the late sounds of corrected ticks.
   *         `game_over` is true once, when the tick that ended the game is confirmed (it may be a few ticks ago).
   *         `finished` is true from when the tick that finished the match is confirmed,
   *         so both machines close the match after the same tick.
   */
  MatchEvents advance();

  /**
   * Simulate again from the earliest wrong prediction, if any (advance() does it first).
   * @return True if it rolled back
   */
  bool roll_back();

  /** See NetworkSession::has_remote_input() */
  [[nodiscard]] bool has_remote_input() const { return session_.has_remote_input(); }
  /** See NetworkSession::record_wait() */
  void record_wait(const std::chrono::nanoseconds wait) { session_.record_wait(wait); }
  /** See NetworkSession::take_frame_stretch() */
  [[nodiscard]] std::chrono::nanoseconds take_frame_stretch(const std::chrono::nanoseconds frame_duration) {
    return session_.take_frame_stretch(frame_duration);
  }
  /** See NetworkSession::ticks_ahead() */
  [[nodiscard]] double ticks_ahead() const { return session_.ticks_ahead(); }

  /** @return The match after the last tick run (it may use predicted inputs) */
  [[nodiscard]] const Match& match() const { return match_; }

  /** @return The tick to run next */
  [[nodiscard]] std::uint32_t current_tick() const { return session_.current_tick(); }
  /** @return The number of ticks with both real inputs (see NetworkSession::confirmed_ticks()) */
  [[nodiscard]] std::uint32_t confirmed_ticks() const { return session_.confirmed_ticks(); }
  /** @return The number of ticks run with a predicted input, waiting for the real one */
  [[nodiscard]] std::uint32_t predicted_ticks() const { return session_.predicted_ticks(); }

  /** See NetworkSession::state_mismatch() */
  [[nodiscard]] std::optional<std::uint32_t> state_mismatch() const { return session_.state_mismatch(); }
  /** See NetworkSession::matched_checks() */
  [[nodiscard]] std::uint32_t matched_checks() const { return session_.matched_checks(); }

  /** @return The number of rollbacks since the start of the match */
  [[nodiscard]] std::uint64_t rollbacks() const { return rollbacks_; }
  /** @return The number of ticks simulated again since the start of the match */
  [[nodiscard]] std::uint64_t resimulated_ticks() const { return resimulated_ticks_; }

private:
  /** The sounds of a tick, one per channel */
  struct Sounds {
    PlayerSound left {PlayerSound::None};
    PlayerSound right {PlayerSound::None};
    BallSound ball {BallSound::None};
  };

  /** A tick that can still change: the match before it, its events, and the sounds already played for it */
  struct TickRecord {
    Match before;
    MatchEvents events;
    Sounds played;
  };

  NetworkSession session_;
  Match match_;

  // The ticks from history_start_ to the current one (excluded)
  std::deque<TickRecord> history_;
  std::uint32_t history_start_ {0};
  // Sounds of corrected ticks, to play with the next tick
  Sounds late_sounds_;
  // A confirmed tick ended the game, not reported yet
  bool game_over_ {false};
  // A confirmed tick finished the match
  bool finished_ {false};

  std::uint64_t rollbacks_ {0};
  std::uint64_t resimulated_ticks_ {0};

  /** Run a tick (the current one, or an earlier one again) with its input from the session, and record it */
  MatchEvents run_tick(std::uint32_t tick);

  /** Forget the ticks that are confirmed: they can't change any more */
  void forget_confirmed_ticks();
};

} // namespace pika::net

#endif // PIKA_NET_NETWORK_MATCH_HPP
