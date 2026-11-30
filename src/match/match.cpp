#include <pikaball/match.hpp>

namespace pika {

namespace {

/** Gives the player input of the tick, as it is */
class TickInputController final : public PlayerController {
public:
  TickInputController(const FieldSide side, const PlayerInput& input) : PlayerController(side), input_(input) {}
  [[nodiscard]] PlayerInput on_update(const Physics&) override { return input_; }

private:
  PlayerInput input_;
};

} // namespace

Match::Match(const std::uint32_t seed, const int win_score) :
  Match(seed, MatchSettings {.speed = 0, .win_score = static_cast<std::uint8_t>(win_score)})
{}

Match::Match(const std::uint32_t seed, const MatchSettings& settings) :
  physics_(seed),
  settings_(settings),
  frame_(capture_frame())
{}

MatchEvents Match::advance(const TickInput& tick) {
  TickInputController controller_left {FieldSide::Left, tick.left};
  TickInputController controller_right {FieldSide::Right, tick.right};
  return advance(tick, controller_left, controller_right);
}

MatchEvents Match::advance(const TickInput& tick, PlayerController& controller_left,
                           PlayerController& controller_right) {
  MatchEvents events;
  // The settings can change while paused (the host's options menu)
  if (tick.settings) {
    settings_ = *tick.settings;
  }
  if (tick.pause_toggle) {
    paused_ = !paused_;
  }

  // The physics are updated before the frame is captured,
  // so the screen shows the ball and players of this tick (the same tick as the input and the sounds).
  // The rest of the update happens after, so the messages and fades
  // are drawn with the same state and frame counter as the physics they're shown with.
  // While paused, nothing changes: the screen shows the current state.
  if (paused_) {
    frame_ = capture_frame();
  } else {
    update_physics(controller_left, controller_right, events);
    frame_ = capture_frame();
    update_frame(tick, controller_left, controller_right, events);
  }

  events.sound_left = physics_.player(FieldSide::Left).sound();
  events.sound_right = physics_.player(FieldSide::Right).sound();
  events.ball_sound = physics_.ball().sound();
  physics_.reset_sound();
  return events;
}

MatchFrame Match::capture_frame() const {
  return {
    .state = state_,
    .frame_counter = frame_counter_,
    .score_left = score_left_,
    .score_right = score_right_,
    .physics = physics_,
  };
}

void Match::update_physics(PlayerController& controller_left,
                           PlayerController& controller_right,
                           MatchEvents& events) {
  switch (state_) {
  case VolleyGameState::NewGame:
  case VolleyGameState::StartRound:
    // The players and the ball wait for the round to start
    break;
  case VolleyGameState::PlayRound:
    // Update physics and check if the ball is touching the ground
    if (step_physics(controller_left, controller_right)) {
      // End of the round
      next_serve_side_ = update_score();
      frame_counter_ = 0;
      if (score_left_ >= settings_.win_score || score_right_ >= settings_.win_score) {
        // Game ended
        physics_.end_game(next_serve_side_);
        state_ = VolleyGameState::GameEnd;
        events.game_over = true;
      } else {
        // Apply end-of-round effects and start next round
        state_ = VolleyGameState::EndRound;
      }
    }
    break;
  case VolleyGameState::EndRound:
  case VolleyGameState::GameEnd:
    // Keep updating the physics, without checking the ball touching the ground
    step_physics(controller_left, controller_right);
    break;
  }
}

void Match::update_frame(const TickInput& tick, PlayerController& controller_left,
                         PlayerController& controller_right, MatchEvents& events) {
  ++frame_counter_;

  switch (state_) {
  case VolleyGameState::NewGame:
  case VolleyGameState::StartRound: {
    // The first round of the game starts after the NewGame frames, the next ones after the StartRound frames
    const unsigned int target_frames =
      (state_ == VolleyGameState::NewGame) ? new_game_frames : start_round_frames;
    if (frame_counter_ >= target_frames) {
      // When a new round starts, update the controllers
      controller_left.on_round_start(physics_);
      controller_right.on_round_start(physics_);
      state_ = VolleyGameState::PlayRound;
    }
    break;
  }
  case VolleyGameState::PlayRound:
    // The round ends when the ball touches the ground (see update_physics)
    break;
  case VolleyGameState::EndRound:
    if (frame_counter_ >= end_round_frames) {
      // Start the next round
      frame_counter_ = 0;
      physics_.init_round(next_serve_side_);
      state_ = VolleyGameState::StartRound;
    }
    break;
  case VolleyGameState::GameEnd: {
    // A player can skip the end frames (power hit key, like enter in the menus)
    const bool hit_pressed = tick.left.power_hit || tick.right.power_hit;
    const bool skip = frame_counter_ > game_end_skip_frames && hit_pressed;
    // Or, the game ends after the total animation frames
    if (skip || frame_counter_ > game_end_frames) {
      events.finished = true;
    }
    break;
  }
  }
}

bool Match::step_physics(PlayerController& controller_left, PlayerController& controller_right) {
  const PlayerInput input_left = controller_left.on_update(physics_);
  const PlayerInput input_right = controller_right.on_update(physics_);
  return physics_.update(input_left, input_right);
}

FieldSide Match::update_score() {
  if (physics_.ball().punch_effect_x() < ground_h_width) {
    ++score_right_;
    return FieldSide::Right;
  }
  ++score_left_;
  return FieldSide::Left;
}

} // namespace pika
