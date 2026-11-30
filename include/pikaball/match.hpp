#ifndef PIKA_MATCH_HPP
#define PIKA_MATCH_HPP

#include <cstdint>

#include <pikaball/controller/player_controller.hpp>
#include <pikaball/input.hpp>
#include <pikaball/physics/physics.hpp>
#include <pikaball/state_hash.hpp>

namespace pika {

/** States of a volley game */
enum class VolleyGameState {
  NewGame,
  StartRound,
  PlayRound,
  EndRound,
  GameEnd
};

/** What happened during a tick, for the presentation (sounds, music) and the game flow */
struct MatchEvents {
  PlayerSound sound_left {PlayerSound::None};
  PlayerSound sound_right {PlayerSound::None};
  BallSound ball_sound {BallSound::None};
  bool game_over {false};  // The winning point was scored: the game end animation starts
  bool finished {false};   // The game end animation is over (or skipped): the match can be closed

  bool operator==(const MatchEvents&) const = default;
};

/**
 * The state to draw for the last tick: the one right after the physics update,
 * before the frame counter and the state transitions of the tick.
 */
struct MatchFrame {
  VolleyGameState state;
  unsigned int frame_counter;
  int score_left;
  int score_right;
  Physics physics;

  bool operator==(const MatchFrame&) const = default;
};

/**
 * A volley game: the physics, the score and the round flow (new game, rounds, end of the game), and the pause.
 *
 * It holds everything the two machines of a network game must agree on, butno views, sounds or SDL.
 * It only changes in advance(), from the input of a tick.
 * It's a plain value: a copy is a complete snapshot of the game, and restoring a copy
 * and advancing it with the same inputs gives exactly the same states.
 */
class Match {
public:
  // Number of frames of each state
  constexpr static unsigned int new_game_frames = 71;
  constexpr static unsigned int start_round_frames = 30;
  constexpr static unsigned int end_round_frames = 11;
  constexpr static unsigned int game_end_frames = 211;
  // The game end animation can be skipped (power hit) after these frames
  constexpr static unsigned int game_end_skip_frames = 70;
  // After a point, the game runs in slow motion for these frames
  constexpr static unsigned int slow_motion_frames = 6;

  /**
   * @param seed Seed for the simulation's random numbers. Network games must use the same seed on both machines.
   * @param win_score Points needed to win the game
   */
  Match(std::uint32_t seed, int win_score);

  /**
   * @param seed Seed for the simulation's random numbers. Network games must use the same seed on both machines.
   * @param settings The settings at the start (they can change with the tick inputs)
   */
  Match(std::uint32_t seed, const MatchSettings& settings);

  /**
   * Run one tick with the player inputs of the tick (both players on a keyboard, or a network match).
   * See the other advance().
   * @param tick The input of this tick (the player inputs, the pause toggle)
   * @return The sounds and events of the tick
   */
  MatchEvents advance(const TickInput& tick);

  /**
   * Run one tick: apply the new settings, toggle the pause, update the physics and the round flow.
   * While paused, nothing changes (except the pause itself, and the settings).
   * @param tick The input of this tick (pause toggle; power hits to skip the game end animation)
   * @param controller_left Gives the input of the left player (e.g. a computer player, which reads the physics)
   * @param controller_right Gives the input of the right player
   * @return The sounds and events of the tick
   */
  MatchEvents advance(const TickInput& tick, PlayerController& controller_left, PlayerController& controller_right);

  /** Change the points needed to win (options menu of a local game) */
  void set_win_score(const int win_score) { settings_.win_score = static_cast<std::uint8_t>(win_score); }

  /** @return The current settings */
  [[nodiscard]] const MatchSettings& settings() const { return settings_; }

  /** @return The state to draw for the last tick */
  [[nodiscard]] const MatchFrame& frame() const { return frame_; }

  [[nodiscard]] const Physics& physics() const { return physics_; }
  [[nodiscard]] VolleyGameState state() const { return state_; }
  [[nodiscard]] unsigned int frame_counter() const { return frame_counter_; }
  [[nodiscard]] int score_left() const { return score_left_; }
  [[nodiscard]] int score_right() const { return score_right_; }
  [[nodiscard]] bool paused() const { return paused_; }
  /** @return True if the next tick runs in slow motion (the first frames after a point) */
  [[nodiscard]] bool slow_motion() const {
    return state_ == VolleyGameState::EndRound && frame_counter_ <= slow_motion_frames;
  }

  bool operator==(const Match&) const = default;

  /**
   * A hash of the state, to check that two machines have the same match (network games).
   * It covers everything operator== compares, except the frame to draw (a copy of the state, taken mid-tick).
   */
  [[nodiscard]] std::uint32_t state_hash() const {
    StateHash hash;
    physics_.add_to_hash(hash);
    hash.add(state_, frame_counter_, score_left_, score_right_, settings_.speed, settings_.win_score,
             next_serve_side_, paused_);
    return hash.value();
  }

private:
  Physics physics_;
  VolleyGameState state_ {VolleyGameState::NewGame};
  unsigned int frame_counter_ {0};
  int score_left_ {0};
  int score_right_ {0};
  MatchSettings settings_;
  FieldSide next_serve_side_ {FieldSide::Left};
  bool paused_ {false};
  MatchFrame frame_;

  /** @return The current state, to draw */
  [[nodiscard]] MatchFrame capture_frame() const;

  /**
   * First part of a tick, before the frame is captured: advance the physics,
   * and handle the ball touching the ground (score, end of the round or the game).
   */
  void update_physics(PlayerController& controller_left, PlayerController& controller_right, MatchEvents& events);

  /**
   * Second part of a tick, after the frame is captured: advance the frame counter,
   * and handle the transitions that depend on it (start of the game and the rounds, end of the game).
   */
  void update_frame(const TickInput& tick, PlayerController& controller_left, PlayerController& controller_right,
                    MatchEvents& events);

  /**
   * Query both controllers and advance the physics one step.
   * @return true if the ball touched the ground (same as Physics::update)
   */
  bool step_physics(PlayerController& controller_left, PlayerController& controller_right);

  /**
   * Update the score based on the position of the ball punch effect.
   * @return The side that won the point
   */
  FieldSide update_score();
};

} // namespace pika

#endif // PIKA_MATCH_HPP
