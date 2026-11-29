#include "game.hpp"
#include "SDL3/SDL.h"

#include <algorithm>
#include <chrono>
#include <random>
#include <utility>

#include <pikaball/controller/computer_controller.hpp>
#include <pikaball/controller/keyboard_controller.hpp>

namespace pika {

namespace keys {
/**
 * Default keyboard codes used for each action. Defined here to be easily
 * changed.
 * TODO: Future feature: Allow remapping of keys
 */

constexpr int p1_hit = SDL_SCANCODE_Z;
constexpr int p1_hit_alt = SDL_SCANCODE_SPACE;
constexpr int p2_hit = SDL_SCANCODE_RETURN;
constexpr int p2_hit_alt = SDL_SCANCODE_KP_ENTER;

constexpr int p1_left = SDL_SCANCODE_D;
constexpr int p1_right = SDL_SCANCODE_G;
constexpr int p1_up = SDL_SCANCODE_R;
constexpr int p1_down = SDL_SCANCODE_F;

constexpr int p2_left = SDL_SCANCODE_LEFT;
constexpr int p2_right = SDL_SCANCODE_RIGHT;
constexpr int p2_up = SDL_SCANCODE_UP;
constexpr int p2_down = SDL_SCANCODE_DOWN;

constexpr int menu_toggle = SDL_SCANCODE_ESCAPE;
constexpr int fps_toggle = SDL_SCANCODE_F3;

} // namespace pika::keys

namespace {

/*
 * Helpers for the options menu enums (game_state.hpp).
 */

/** Move an option value by delta, stopping at the first and last values */
template <typename E>
constexpr E step_option(const E value, const int delta) {
  static_assert(option_count<E> > 0, "Not an options menu enum");
  return static_cast<E>(std::clamp(std::to_underlying(value) + delta, 0, option_count<E> - 1));
}

/** Move an option by delta, wrapping around after the last one */
template <typename E>
constexpr E cycle_option(const E value, const int delta) {
  static_assert(option_count<E> > 0, "Not an options menu enum");
  constexpr int count = option_count<E>;
  return static_cast<E>(((std::to_underlying(value) + delta) % count + count) % count);
}

} // namespace


Game::Game(const std::optional<net::NetConfig>& net_config) {
  physics_ = std::make_unique<Physics>(),
  intro_view_ = std::make_unique<view::IntroView>(
    sdl_sys_.get_renderer(), sdl_sys_.get_sprite_sheet());
  menu_view_ = std::make_unique<view::MenuView>(
    sdl_sys_.get_renderer(), sdl_sys_.get_sprite_sheet());
  volley_view_ = std::make_unique<view::VolleyView>(
    sdl_sys_.get_renderer(), sdl_sys_.get_sprite_sheet());
  options_view_ = std::make_unique<view::OptionsView>(
    sdl_sys_.get_renderer(),
    sdl_sys_.get_sprite_sheet(),
    sdl_sys_.get_font()
  );
  fps_view_ = std::make_unique<view::FPSView>(
    sdl_sys_.get_renderer(),
    sdl_sys_.get_sprite_sheet(),
    sdl_sys_.get_font()
  );
  // Initialize default option values
  options_view_->select_option(option_menu_select_);
  options_view_->select_speed(speed_opt_select_);
  options_view_->select_points(points_opt_select_);
  options_view_->select_music(music_opt_select_);

  // By default, both players are controlled by the keyboard
  controller_right_ = std::make_unique<KeyboardController>(FieldSide::Right);
  controller_left_ = std::make_unique<KeyboardController>(FieldSide::Left);

  // Initialize frame time and FPS
  last_frame_timestamp_ = SDL_GetTicksNS();

  if (net_config) {
    if (net_config->role == net::NetConfig::Role::Host) {
      const net::MatchSetup setup {
        .seed = std::random_device{}(),
        .input_delay = net_config->input_delay,
        .speed = static_cast<std::uint8_t>(std::to_underlying(speed_opt_select_)),
        .points = static_cast<std::uint8_t>(std::to_underlying(points_opt_select_)),
        .host_side = net_config->host_side,
      };
      connection_ = net::Connection::host(net_config->port, setup);
      SDL_Log("Hosting a network game on UDP port %u", connection_->local_port());
    } else {
      connection_ = net::Connection::join(net_config->address, net_config->port);
      SDL_Log("Joining the network game at %s:%u", net_config->address.c_str(), net_config->port);
    }
    // Skip the intro and menu, and wait for the other machine
    state_ = GameState::NetworkWaiting;
  }
}

Game::~Game() {
  if (connection_) {
    connection_->send_bye();
  }
}

void Game::step() {
  // Update network connection state
  update_network();

  // Compile and process events
  TickInput tick = compile_events();
  // In a network match, the simulation input comes from both machines
  waiting_for_peer_ = false;
  if (session_) {
    const auto network_tick = exchange_network_input(tick);
    if (!network_tick) {
      // The other machine's input for this tick hasn't arrived yet: don't simulate or draw, retry at once
      waiting_for_peer_ = true;
      return;
    }
    tick = *network_tick;
  }
  // Then apply the simulation input of this frame
  apply_tick_input(tick);

  switch (state_) {
  case GameState::Intro:
    intro_state();
    break;
  case GameState::Menu:
    menu_state();
    break;
  case GameState::VolleyGame: {
    volley_state();

    // Check physics state and play sounds accordingly
    handle_sound();

    // Check if the view needs slow motion and change the FPS
    // Slow motion is ignored while paused, so the options menu runs at normal speed.
    const unsigned int fps = (slow_motion_ && !pause_) ? slow_motion_fps_ : target_fps_;
    target_frame_duration_ = ns_per_second / fps;
    break;
  }
  case GameState::NetworkWaiting:
    network_waiting_state();
    break;
  }

  // Always enter the menu state. If the game is not paused, it will return immediately.
  menu_options_state();
  // The menus have seen this frame's keys
  menu_input_ = {};

  // Estimate and display FPS
  display_fps();

  SDL_RenderPresent(sdl_sys_.get_renderer());
}

void Game::handle_event(const SDL_Event * event) {
  // SDL_EVENT_QUIT is handled by SDL callbacks in SDL_AppEvent
  if (event->type == SDL_EVENT_KEY_DOWN && !event->key.repeat) {
    // Possibly meaningful event. Store it and process it later
    std::lock_guard lock(events_mutex_);
    events_queue_.push_back(*event);
  }
}

TickInput Game::compile_events() {
  // Enter / power-hit and pause keys are handled by events to avoid repetitions.
  // Same applies to menu input. It's only cleared once the menus have used it (at the end of step()),
  // so the keys pressed during a step that waits for the other machine and gives up are not lost.
  TickInput tick {};

  // Process all events in the queue
  {
    std::lock_guard lock(events_mutex_);
    for (const auto& event : events_queue_) {
      // Redundant check. Left in case more event types are added in the future (e.g. joystick)
      if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        switch (event.key.scancode) {
          case keys::menu_toggle:
            // When ESC is pressed, the game is paused / unpaused
            tick.pause_toggle = true;
            break;
          case keys::fps_toggle:
            enable_fps_ = !enable_fps_;
            break;
          case keys::p1_hit:
          case keys::p1_hit_alt:
            tick.left.power_hit = true;
            menu_input_.enter_left = true;
            break;
          case keys::p2_hit:
          case keys::p2_hit_alt:
            tick.right.power_hit = true;
            menu_input_.enter_right = true;
            break;
          case keys::p1_up:
          case keys::p2_up:
            menu_input_.up = true;
            break;
          case keys::p1_down:
          case keys::p2_down:
            menu_input_.down = true;
            break;
          case keys::p1_left:
          case keys::p2_left:
            menu_input_.left = true;
            break;
          case keys::p1_right:
          case keys::p2_right:
            menu_input_.right = true;
            break;
          default:
            break;
        }
      }
    }
    // Clear the event queue for the next update
    events_queue_.clear();
  }

  // Forget about events and just grab a snapshot of the current keyboard state
  const bool* key_state = SDL_GetKeyboardState(nullptr);

  // Convert keys from bool to a DirX/DirY object and set the player input directions
  tick.left.direction_x =
    get_input_direction_x(key_state[keys::p1_left], key_state[keys::p1_right]);
  tick.left.direction_y =
    get_input_direction_y(key_state[keys::p1_up], key_state[keys::p1_down]);
  tick.right.direction_x =
    get_input_direction_x(key_state[keys::p2_left], key_state[keys::p2_right]);
  tick.right.direction_y =
    get_input_direction_y(key_state[keys::p2_up], key_state[keys::p2_down]);

  menu_input_.enter = menu_input_.enter_left || menu_input_.enter_right;
  return tick;
}

void Game::apply_tick_input(const TickInput& tick) {
  tick_input_ = tick;
  // The game can't be paused during the intro, or while waiting for the other machine
  if (tick.pause_toggle && state_ != GameState::Intro && state_ != GameState::NetworkWaiting) {
    pause_ = !pause_;
  }
  // Pass the player inputs to the controllers
  controller_left_->on_local_input(tick.left);
  controller_right_->on_local_input(tick.right);
}

void Game::update_network() {
  if (!connection_) {
    return;
  }
  const net::ConnectionState previous_state = connection_->state();
  connection_->update(SDL_GetTicks());
  const net::ConnectionState state = connection_->state();

  if (state != previous_state) {
    switch (state) {
    case net::ConnectionState::Connected: {
      const net::MatchSetup& setup = connection_->setup();
      SDL_Log("Connected to %s. Match setup: seed %u, input delay %u, speed %u, points %u. Playing on the %s",
        connection_->peer_name().c_str(), setup.seed, setup.input_delay, setup.speed, setup.points,
        connection_->local_side() == FieldSide::Left ? "left" : "right");
      if (state_ == GameState::NetworkWaiting) {
        start_network_match();
      }
      break;
    }
    case net::ConnectionState::Waiting:
      SDL_Log("The guest left. Waiting for a new guest on UDP port %u", connection_->local_port());
      if (session_) {
        end_network_match();
      }
      break;
    case net::ConnectionState::Disconnected:
      SDL_Log("The host left or stopped answering");
      if (session_) {
        end_network_match();
      }
      break;
    case net::ConnectionState::Connecting:
      break;
    }
  }

  // Pass the other machine's inputs to the match (outside a match, they're not needed)
  // The connection may have been closed above (the guest leaves when the match ends)
  if (connection_) {
    for (const auto& message : connection_->take_input_messages()) {
      if (session_) {
        session_->receive_message(message);
      }
    }
  }
}

std::optional<TickInput> Game::exchange_network_input(const TickInput& keyboard) {
  // Either key set controls this machine's player
  const SideInput local {
    .player = {
      .direction_x = keyboard.left.direction_x != DirX::None ? keyboard.left.direction_x : keyboard.right.direction_x,
      .direction_y = keyboard.left.direction_y != DirY::None ? keyboard.left.direction_y : keyboard.right.direction_y,
      .power_hit = keyboard.left.power_hit || keyboard.right.power_hit,
    },
    .pause_toggle = keyboard.pause_toggle,
  };

  bool send_now = session_->add_local_input(local);

  // Wait for the other machine's input of this tick, but only for a short time.
  // A short wait is part of the step, so main counts it in the frame time: the next frame starts on time.
  // After a longer wait, the step gives up and main retries at once (to avoid freezing the window).
  // The step that finally runs the tick starts the frame schedule again, a bit later:
  // that keeps this machine in step with the other one, without running late frames in a burst.
  const std::uint64_t step_start = SDL_GetTicksNS();
  while (true) {
    const std::uint64_t now = SDL_GetTicksNS();
    // Send a message for each new local input, and re-send now and then while waiting (in case it was lost)
    if (send_now || now - last_input_sent_ >= network_resend_interval_) {
      connection_->send(session_->make_message());
      last_input_sent_ = now;
      send_now = false;
    }
    if (session_->ready()) {
      break;
    }
    if (!wait_start_) {
      wait_start_ = now;
    }
    const std::uint64_t waited = now - step_start;
    if (waited >= max_peer_wait_in_step_) {
      return std::nullopt;
    }
    // Wake up as soon as a datagram arrives
    connection_->wait_for_datagram(std::chrono::nanoseconds(max_peer_wait_in_step_ - waited));
    update_network();
    if (!session_) {
      return std::nullopt;  // The match ended while waiting (the other machine left)
    }
  }

  const TickInput tick = session_->current_input();
  session_->advance();
  record_network_tick(SDL_GetTicksNS());
  return tick;
}

void Game::record_network_tick(const std::uint64_t now) {
  NetworkWaitStats& stats = wait_stats_;
  if (wait_start_) {
    const std::uint64_t wait = now - *wait_start_;
    ++stats.waits;
    stats.total_wait += wait;
    stats.max_wait = std::max(stats.max_wait, wait);
    if (wait > max_peer_wait_in_step_) {
      ++stats.long_waits;
    }
    wait_start_.reset();
  }
  ++stats.ticks;

  const std::uint64_t elapsed = now - stats.period_start;
  if (elapsed >= ns_per_second) {
    constexpr double ns_per_ms = 1e6;
    SDL_Log("Network: %.1f ticks/s, %u of %u ticks waited (total %.2f ms, max %.2f ms), %u long waits",
      stats.ticks * static_cast<double>(ns_per_second) / static_cast<double>(elapsed),
      stats.waits, stats.ticks,
      static_cast<double>(stats.total_wait) / ns_per_ms, static_cast<double>(stats.max_wait) / ns_per_ms,
      stats.long_waits);
    stats = {.period_start = now};
  }
}

void Game::start_network_match() {
  const net::MatchSetup& setup = connection_->setup();
  session_.emplace(connection_->local_side(), setup.input_delay);
  wait_stats_ = {.period_start = SDL_GetTicksNS()};
  wait_start_.reset();

  // Both machines must start from exactly the same state: a new simulation with the shared seed
  reset_volley_game_state();
  physics_ = std::make_unique<Physics>(setup.seed);
  pause_ = false;
  slow_motion_ = false;
  // Both players use the keyboard: the inputs come from the session
  controller_left_ = std::make_unique<KeyboardController>(FieldSide::Left);
  controller_right_ = std::make_unique<KeyboardController>(FieldSide::Right);
  // The host's game settings
  if (setup.speed < option_count<SpeedOptionSelection>) {
    change_game_speed(static_cast<SpeedOptionSelection>(setup.speed));
  }
  if (setup.points < option_count<PointsOptionSelection>) {
    change_win_score(static_cast<PointsOptionSelection>(setup.points));
  }
  start_volley_game();
}

void Game::end_network_match() {
  session_.reset();
  reset_volley_game_state();
  sdl_sys_.get_sound()->stop_music();
  pause_ = false;
  slow_motion_ = false;
  frame_counter_ = 0;
  target_frame_duration_ = ns_per_second / target_fps_;

  if (connection_->is_host()) {
    // Wait for the next guest (the current one leaves, or is already gone)
    state_ = GameState::NetworkWaiting;
  } else {
    // The guest leaves and goes back to the local game
    connection_->send_bye();
    connection_.reset();
    state_ = GameState::Intro;
    intro_view_->start();
  }
}

void Game::network_waiting_state() {
  // TODO: Show a waiting screen. For now, the window stays black.
  SDL_SetRenderDrawColor(sdl_sys_.get_renderer(), 0x00, 0x00, 0x00, 0xFF);
  SDL_RenderClear(sdl_sys_.get_renderer());
}

void Game::start_volley_game() {
  state_ = GameState::VolleyGame;
  frame_counter_ = 0;
  // Initialize controllers
  controller_left_->on_game_start(PhysicsView(*physics_));
  controller_right_->on_game_start(PhysicsView(*physics_));
  volley_view_->start();
  // Start the music (if enabled)
  if (music_opt_select_ == OnOffSelection::On) {
    sdl_sys_.get_sound()->start_music();
  }
}

void Game::handle_player_sound(const FieldSide side) const {
  switch (physics_->player(side).sound()) {
  case PlayerSound::Pika:
    sdl_sys_.get_sound()->pika(side);
    break;
  case PlayerSound::Chu:
    sdl_sys_.get_sound()->chu(side);
    break;
  case PlayerSound::Pipikachu:
    sdl_sys_.get_sound()->pipikachu();
    break;
  default:
    break;
  }
}

void Game::handle_sound() const {
  // Handle Player sounds
  handle_player_sound(FieldSide::Left);
  handle_player_sound(FieldSide::Right);
  // Handle Ball sound
  switch (physics_->ball().sound()) {
  case BallSound::Hit:
    sdl_sys_.get_sound()->ball_hit();
    break;
  case BallSound::Ground:
    sdl_sys_.get_sound()->ball_ground();
    break;
  default:
    break;
  }
  physics_->reset_sound();
}

void Game::intro_state() {
  // Render the view and update frame counter
  intro_view_->render(frame_counter_);
  frame_counter_++;
  // Check if the state must change
  if (frame_counter_ >= view::IntroView::max_frames || menu_input_.enter) {
    // Setup stuff for next state
    state_ = GameState::Menu;
    menu_state_ = MenuState::Menu;
    player_selection_ = MenuPlayerSelection::SinglePlayer;
    frame_counter_ = 0;
    menu_view_->start();
  }
}

void Game::menu_state() {
  // Render the view
  menu_view_->render(frame_counter_);

  // If the game is paused (options are on the screen) just render and exit without an update
  if (pause_) {
    return;
  }

  // Update the frame counter
  frame_counter_++;

  // Update menu state
  switch (menu_state_) {
  case MenuState::Menu:
    if (frame_counter_ < view::MenuView::start_frames && menu_input_.enter) {
      // The animation is skipped by pressing enter
      frame_counter_ = view::MenuView::start_frames;
      return;
    }
    // On the first frames, just render the animation (skip input processing).
    if (frame_counter_ <= view::MenuView::start_frames) {
      return;
    }

    // Process input to update the game mode selection
    if (player_selection_ == MenuPlayerSelection::SinglePlayer && menu_input_.down) {
      player_selection_ = MenuPlayerSelection::MultiPlayer;
      menu_view_->change_selection(player_selection_);
      sdl_sys_.get_sound()->pi();
    }
    else if (player_selection_ == MenuPlayerSelection::MultiPlayer && menu_input_.up) {
      player_selection_ = MenuPlayerSelection::SinglePlayer;
      menu_view_->change_selection(player_selection_);
      sdl_sys_.get_sound()->pi();
    }

    // Process input to check if the game must start
    if (menu_input_.enter) {
      // Create the proper player controllers according to menu selection
      if (player_selection_ == MenuPlayerSelection::MultiPlayer) {
        controller_left_ = std::make_unique<KeyboardController>(FieldSide::Left);
        controller_right_ = std::make_unique<KeyboardController>(FieldSide::Right);
      } else if (player_selection_ == MenuPlayerSelection::SinglePlayer) {
        // The human plays on the side whose Enter key was pressed
        // (enter = enter_left | enter_right)
        SDL_assert(menu_input_.enter_left || menu_input_.enter_right);
        if (menu_input_.enter_left) {
          controller_left_ = std::make_unique<KeyboardController>(FieldSide::Left);
          controller_right_ = std::make_unique<ComputerController>(FieldSide::Right);
        } else {
          controller_left_ = std::make_unique<ComputerController>(FieldSide::Left);
          controller_right_ = std::make_unique<KeyboardController>(FieldSide::Right);
        }
      }
      menu_state_ = MenuState::FadeOut;
      menu_view_->set_state(menu_state_);
      sdl_sys_.get_sound()->pikachu();
    }
    break;
  case MenuState::FadeOut:
    // After fading out completely, change game state to start the game
    if (menu_view_->get_fade_alpha() >= 1.0) {
      // Trigger transition to VolleyGame state
      start_volley_game();
    }
    break;
  }
}

void Game::menu_options_state() {
  if (!pause_ || state_ == GameState::Intro || state_ == GameState::NetworkWaiting) {
    return;
  }

  // Opposite keys on the same frame cancel each other
  const int row_delta = static_cast<int>(menu_input_.down) - static_cast<int>(menu_input_.up);
  const int value_delta = static_cast<int>(menu_input_.right) - static_cast<int>(menu_input_.left);

  // Left/right changes the value of the selected option (without cycling)
  // In a network match, speed and points come from the host's match setup and can't change yet
  // TODO: Let the host change them, sent in its inputs so both machines apply them on the same tick
  if (value_delta != 0) {
    switch (option_menu_select_) {
    case OptionMenuSelection::Speed:
      if (!session_) {
        change_game_speed(step_option(speed_opt_select_, value_delta));
      }
      break;
    case OptionMenuSelection::Points:
      if (!session_) {
        change_win_score(step_option(points_opt_select_, value_delta));
      }
      break;
    case OptionMenuSelection::Music:
      change_music(step_option(music_opt_select_, value_delta));
      break;
    }
  }
  // Up/down moves to another option (cycling around)
  option_menu_select_ = cycle_option(option_menu_select_, row_delta);

  options_view_->select_option(option_menu_select_);
  options_view_->select_speed(speed_opt_select_);
  options_view_->select_points(points_opt_select_);
  options_view_->select_music(music_opt_select_);

  options_view_->render();
}

void Game::volley_state() {
  // The physics are updated before rendering, so the screen shows the ball and players of this frame
  // (the same frame as the input and the sounds). The rest of the update happens after rendering,
  // so the messages and fades see the same state and frame counter as the physics they're shown with.
  // While paused (options on the screen), just render.
  if (!pause_) {
    update_volley_physics();
  }
  volley_view_->render(frame_counter_, PhysicsView(*physics_));
  if (!pause_) {
    update_volley_frame();
  }
}

void Game::update_volley_physics() {
  switch (volley_state_) {
  case VolleyGameState::NewGame:
  case VolleyGameState::StartRound:
    // The players and the ball wait for the round to start
    break;
  case VolleyGameState::PlayRound:
    // Update physics and check if the ball is touching the ground
    if (step_physics()) {
      // End of the round
      next_serve_side_ = update_score();
      volley_view_->set_score(score_left_, score_right_);
      if (score_left_ >= win_score_ || score_right_ >= win_score_) {
        // Game ended
        physics_->end_game(next_serve_side_);
        frame_counter_ = 0;
        volley_state_ = VolleyGameState::GameEnd;
        volley_view_->set_state(volley_state_);
        // Stop music
        sdl_sys_.get_sound()->stop_music();
      }
      else {
        // Apply end-of-round effects and start next round
        frame_counter_ = 0;
        volley_state_ = VolleyGameState::EndRound;
        volley_view_->set_state(volley_state_);
      }
    }
    break;
  case VolleyGameState::EndRound:
  case VolleyGameState::GameEnd:
    // Keep updating the physics, without checking the ball touching the ground
    step_physics();
    break;
  }
}

void Game::update_volley_frame() {
  // Update frame counter
  frame_counter_++;

  switch (volley_state_) {
  case VolleyGameState::NewGame:
    if (frame_counter_ >= view::VolleyView::new_game_frames) {
      // The first round of the game also starts here
      controller_left_->on_round_start(PhysicsView(*physics_));
      controller_right_->on_round_start(PhysicsView(*physics_));
      volley_state_ = VolleyGameState::PlayRound;
      volley_view_->set_state(volley_state_);
    }
    break;
  case VolleyGameState::StartRound:
    if (frame_counter_ >= view::VolleyView::start_round_frames) {
      // Start the next round
      // When a new round stars, update the controllers
      controller_left_->on_round_start(PhysicsView(*physics_));
      controller_right_->on_round_start(PhysicsView(*physics_));
      volley_state_ = VolleyGameState::PlayRound;
      volley_view_->set_state(volley_state_);
    }
    break;
  case VolleyGameState::PlayRound:
    // The round ends when the ball touches the ground (see update_volley_physics)
    break;
  case VolleyGameState::EndRound:
    // Slow motion for the frame that was just rendered: the point and the next 5 frames
    slow_motion_ = frame_counter_ <= 6;
    if (frame_counter_ >= view::VolleyView::end_round_frames) {
      // Start the next round.
      // The fade out also covers the frame that was just rendered with black.
      frame_counter_ = 0;
      volley_view_->fade_out(1.0);
      physics_->init_round(next_serve_side_);
      volley_state_ = VolleyGameState::StartRound;
      volley_view_->set_state(volley_state_);
    }
    break;
  case VolleyGameState::GameEnd:
    // Check if a player wants to skip the end frames (power hit key, like enter in the menus)
    const bool hit_pressed = tick_input_.left.power_hit || tick_input_.right.power_hit;
    const bool skip = frame_counter_ > view::VolleyView::game_end_skip_frames && hit_pressed;
    // Or, end the game after the total animation frames
    if (skip || frame_counter_ > view::VolleyView::game_end_frames) {
      if (session_) {
        // Both machines reach this tick together
        end_network_match();
        break;
      }
      reset_volley_game_state();
      frame_counter_ = 0;
      state_ = GameState::Intro;
      intro_view_->start();
    }
    break;
  }
}

bool Game::step_physics() {
  const PlayerInput input_left = controller_left_->on_update(PhysicsView(*physics_));
  const PlayerInput input_right = controller_right_->on_update(PhysicsView(*physics_));
  return physics_->update(input_left, input_right);
}

void Game::display_fps() {
  // First, estimate the current FPS
  const std::uint64_t cur_frame_timestamp = SDL_GetTicksNS();
  const std::uint64_t frame_time = cur_frame_timestamp - last_frame_timestamp_;
  current_fps_ = 1000000000.0f / static_cast<float>(frame_time);
  last_frame_timestamp_ = cur_frame_timestamp;
  // SDL_Log("FPS: %.1f", current_fps_);

  // Only display if enabled
  if (enable_fps_) {
    fps_view_->render(current_fps_);
  }
}

FieldSide Game::update_score() {
  if (physics_->ball().punch_effect_x() < ground_h_width) {
    score_right_++;
    return FieldSide::Right;
  }
  score_left_++;
  return FieldSide::Left;
}

void Game::change_game_speed(const SpeedOptionSelection speed) {
  speed_opt_select_ = speed;
  switch (speed) {
    case SpeedOptionSelection::Slow:
      target_fps_ = 20;
      break;
    case SpeedOptionSelection::Medium:
      target_fps_ = 25;
      break;
    case SpeedOptionSelection::Fast:
      target_fps_ = 30;
      break;
  }
  target_frame_duration_ = ns_per_second / target_fps_;
}
void Game::change_win_score(const PointsOptionSelection win_points) {
  points_opt_select_ = win_points;
  switch (win_points) {
  case PointsOptionSelection::Five:
    win_score_ = 5;
    break;
  case PointsOptionSelection::Ten:
    win_score_ = 10;
    break;
  case PointsOptionSelection::Fifteen:
    win_score_ = 15;
    break;
  }
}

void Game::change_music(const OnOffSelection music) {
  if (music == music_opt_select_) {
    return;
  }
  music_opt_select_ = music;
  switch (music) {
  case OnOffSelection::On:
    // Only start the music if inside a game
    if (state_ == GameState::VolleyGame) {
      sdl_sys_.get_sound()->start_music();
    }
    break;
  case OnOffSelection::Off:
    sdl_sys_.get_sound()->stop_music();
    break;
  }
}

void Game::reset_volley_game_state() {
  score_left_ = 0;
  score_right_ = 0;
  next_serve_side_ = FieldSide::Left;
  volley_state_ = VolleyGameState::NewGame;
  physics_->restart();
}

} // namespace pika
