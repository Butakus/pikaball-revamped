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
    max_prediction_ = net_config->max_prediction;
    if (max_prediction_ > 0) {
      SDL_Log("Rollback: up to %u ticks predicted", max_prediction_);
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
  const TickInput tick = compile_events();
  // In a network match, the simulation input comes from both machines
  waiting_for_peer_ = false;
  if (network_match_ && !exchange_network_input(tick)) {
    // The other machine's input for this tick hasn't arrived yet: don't simulate or draw, retry at once
    waiting_for_peer_ = true;
    return;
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
  case GameState::VolleyGame:
    volley_state(tick);
    break;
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
  // The game can't be paused during the intro, or while waiting for the other machine.
  // In a volley game, the pause is part of the match (see volley_state).
  if (tick.pause_toggle && state_ == GameState::Menu) {
    pause_ = !pause_;
  }
  // Pass the player inputs to the controllers
  controller_left_->on_local_input(tick.left);
  controller_right_->on_local_input(tick.right);
}

bool Game::paused() const {
  if (state_ == GameState::VolleyGame) {
    return current_match().paused();
  }
  return pause_;
}

const Match& Game::current_match() const {
  return network_match_ ? network_match_->match() : *match_;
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
      if (network_match_) {
        end_network_match();
      }
      break;
    case net::ConnectionState::Disconnected:
      SDL_Log("The host left or stopped answering");
      if (network_match_) {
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
      if (network_match_) {
        network_match_->receive_message(message);
      }
    }
  }
}

bool Game::exchange_network_input(const TickInput& keyboard) {
  // Either key set controls this machine's player
  const SideInput local {
    .player = {
      .direction_x = keyboard.left.direction_x != DirX::None ? keyboard.left.direction_x : keyboard.right.direction_x,
      .direction_y = keyboard.left.direction_y != DirY::None ? keyboard.left.direction_y : keyboard.right.direction_y,
      .power_hit = keyboard.left.power_hit || keyboard.right.power_hit,
    },
    .pause_toggle = keyboard.pause_toggle,
  };

  bool send_now = network_match_->add_local_input(local);

  // Wait for the other machine's input of this tick, but only for a short time.
  // A short wait is part of the step, so main counts it in the frame time: the next frame starts on time.
  // - With rollback, the tick can run with a prediction, but it waits a little first (max_wait_before_predicting_):
  //   on a good network the input arrives within that time, and nothing needs to be predicted.
  // - When the tick can't run without the input (lockstep, or too many ticks predicted), the step gives up after
  //   a short wait and main retries at once (to avoid freezing the window). The step that finally runs the tick
  //   starts the frame schedule again, a bit later: that keeps this machine in step with the other one,
  //   without running late frames in a burst.
  const std::uint64_t step_start = SDL_GetTicksNS();
  while (true) {
    const std::uint64_t now = SDL_GetTicksNS();
    // Send a message for each new local input, and re-send now and then while waiting (in case it was lost)
    if (send_now || now - last_input_sent_ >= network_resend_interval_) {
      connection_->send(network_match_->make_message());
      last_input_sent_ = now;
      send_now = false;
    }
    const std::uint64_t waited = now - step_start;
    if (network_match_->ready() && (network_match_->has_remote_input() || waited >= max_wait_before_predicting_)) {
      // The wait tells the fine time sync whether this machine runs too early
      network_match_->record_wait(std::chrono::nanoseconds(waited));
      return true;
    }
    if (!wait_start_) {
      wait_start_ = now;
    }
    const std::uint64_t max_wait = network_match_->ready() ? max_wait_before_predicting_ : max_peer_wait_in_step_;
    if (waited >= max_wait) {
      gave_up_waiting_ = true;
      return false;
    }
    // Wake up as soon as a datagram arrives
    connection_->wait_for_datagram(std::chrono::nanoseconds(max_wait - waited));
    update_network();
    if (!network_match_) {
      return false;  // The match ended while waiting (the other machine left)
    }
  }
}

void Game::record_network_tick(const std::uint64_t now) {
  NetworkWaitStats& stats = wait_stats_;
  if (wait_start_) {
    const std::uint64_t wait = now - *wait_start_;
    ++stats.waits;
    stats.total_wait += wait;
    stats.max_wait = std::max(stats.max_wait, wait);
    if (gave_up_waiting_) {
      ++stats.long_waits;
    }
    wait_start_.reset();
    gave_up_waiting_ = false;
  }
  ++stats.ticks;
  stats.max_predicted = std::max(stats.max_predicted, network_match_->predicted_ticks());

  const std::uint64_t elapsed = now - stats.period_start;
  if (elapsed >= ns_per_second) {
    constexpr double ns_per_ms = 1e6;
    SDL_Log("Network: %.1f ticks/s, %u of %u ticks waited (total %.2f ms, max %.2f ms), %u long waits",
      stats.ticks * static_cast<double>(ns_per_second) / static_cast<double>(elapsed),
      stats.waits, stats.ticks,
      static_cast<double>(stats.total_wait) / ns_per_ms, static_cast<double>(stats.max_wait) / ns_per_ms,
      stats.long_waits);
    if (max_prediction_ > 0) {
      SDL_Log("Rollback: %llu rollbacks, %llu ticks simulated again, up to %u ticks predicted",
        static_cast<unsigned long long>(network_match_->rollbacks() - stats.rollbacks_at_start),
        static_cast<unsigned long long>(network_match_->resimulated_ticks() - stats.resimulated_at_start),
        stats.max_predicted);
    }
    SDL_Log("Time sync: %.2f ticks ahead of the other machine, slowed down %.1f ms",
      network_match_->ticks_ahead(), static_cast<double>(stats.slowed_down) / ns_per_ms);
    stats = {
      .period_start = now,
      .rollbacks_at_start = network_match_->rollbacks(),
      .resimulated_at_start = network_match_->resimulated_ticks(),
    };
  }
}

void Game::start_network_match() {
  const net::MatchSetup& setup = connection_->setup();
  wait_stats_ = {.period_start = SDL_GetTicksNS()};
  wait_start_.reset();
  gave_up_waiting_ = false;
  pause_ = false;

  // The host's game settings
  if (setup.speed < option_count<SpeedOptionSelection>) {
    change_game_speed(static_cast<SpeedOptionSelection>(setup.speed));
  }
  if (setup.points < option_count<PointsOptionSelection>) {
    change_win_score(static_cast<PointsOptionSelection>(setup.points));
  }
  // Both machines must start from exactly the same state: a new match with the shared seed
  network_match_.emplace(connection_->local_side(), setup.input_delay, max_prediction_, setup.seed, win_score_);
  enter_volley_game();
}

void Game::end_network_match() {
  network_match_.reset();
  sdl_sys_.get_sound()->stop_music();
  pause_ = false;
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

void Game::start_volley_game(const std::uint32_t seed) {
  match_.emplace(seed, win_score_);
  // Initialize controllers
  controller_left_->on_game_start(match_->physics());
  controller_right_->on_game_start(match_->physics());
  enter_volley_game();
}

void Game::enter_volley_game() {
  state_ = GameState::VolleyGame;
  volley_view_->start();
  // Start the music (if enabled)
  if (music_opt_select_ == OnOffSelection::On) {
    sdl_sys_.get_sound()->start_music();
  }
}

void Game::play_player_sound(const PlayerSound sound, const FieldSide side) const {
  switch (sound) {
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

void Game::play_sounds(const MatchEvents& events) const {
  play_player_sound(events.sound_left, FieldSide::Left);
  play_player_sound(events.sound_right, FieldSide::Right);
  switch (events.ball_sound) {
  case BallSound::Hit:
    sdl_sys_.get_sound()->ball_hit();
    break;
  case BallSound::Ground:
    sdl_sys_.get_sound()->ball_ground();
    break;
  default:
    break;
  }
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
      start_volley_game(std::random_device{}());
    }
    break;
  }
}

void Game::menu_options_state() {
  if (!paused() || state_ == GameState::Intro || state_ == GameState::NetworkWaiting) {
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
      if (!network_match_) {
        change_game_speed(step_option(speed_opt_select_, value_delta));
      }
      break;
    case OptionMenuSelection::Points:
      if (!network_match_) {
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

void Game::volley_state(const TickInput& tick) {
  // A network match runs with the inputs of both machines (and rolls back if needed), a local one with this tick's
  MatchEvents events;
  if (network_match_) {
    events = network_match_->advance();
    record_network_tick(SDL_GetTicksNS());
  } else {
    events = match_->advance(tick, *controller_left_, *controller_right_);
  }
  const Match& match = current_match();
  volley_view_->render(match.frame());
  play_sounds(events);

  if (events.game_over) {
    sdl_sys_.get_sound()->stop_music();
  }
  if (events.finished) {
    if (network_match_) {
      // Both machines close the match after the same (confirmed) tick
      end_network_match();
      return;
    }
    match_.reset();
    frame_counter_ = 0;
    state_ = GameState::Intro;
    intro_view_->start();
    return;
  }

  // Slow motion after a point. It's ignored while paused, so the options menu runs at normal speed.
  const unsigned int fps = (match.slow_motion() && !match.paused()) ? slow_motion_fps_ : target_fps_;
  target_frame_duration_ = ns_per_second / fps;
  if (network_match_) {
    // A machine ahead of the other one makes its frames a bit longer (time sync)
    const auto extra = static_cast<std::uint64_t>(
      network_match_->take_frame_stretch(std::chrono::nanoseconds(target_frame_duration_)).count()
    );
    target_frame_duration_ += extra;
    wait_stats_.slowed_down += extra;
  }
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
  // Also for the game being played (options menu of a local game)
  if (match_) {
    match_->set_win_score(win_score_);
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

} // namespace pika
