#ifndef PIKA_GAME_HPP
#define PIKA_GAME_HPP

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "game_state.hpp"
#include "pikaball/input.hpp"
#include "view/intro_view.hpp"
#include "view/menu_view.hpp"
#include "view/volley_view.hpp"
#include "view/options_view.hpp"
#include "view/stats_view.hpp"
#include "view/message_view.hpp"
#include "view/network_menu_view.hpp"
#include "sdl_system.hpp"

#include <pikaball/controller/player_controller.hpp>
#include <pikaball/match.hpp>
#include <pikaball/net/connection.hpp>
#include <pikaball/net/network_match.hpp>

namespace pika {

class Game {
public:
  /**
   * @param net_config Settings to host or join a network game. Empty for a local game.
   */
  explicit Game(const std::optional<net::NetConfig>& net_config = std::nullopt);
  ~Game();

  Game(Game const&) = delete;
  Game(Game &&) = delete;
  Game &operator=(Game const&) = delete;
  Game &operator=(Game &&) = delete;

  /**
   * Game loop iteration. Handle input, control game state, and updates views.
   */
  void step();

  /**
   * Handle a single event from the callback queue.
   * Control-related events are not instantly processed,
   * but stored in a queue and handled during the step update.
   * @param event Pointer to SDL_Event
   */
  void handle_event(const SDL_Event * event);

  /**
   * @return The time from the start of the last step to the start of the next one, in nanoseconds.
   *         Zero while waiting for the other machine's input.
   */
  [[nodiscard]] std::uint64_t get_frame_duration() const {
    return waiting_for_peer_ ? 0 : target_frame_duration_;
  }

  /**
   * Sleep until the next step. In a network game, it listens to the socket meanwhile, and handles each datagram
   * as soon as it arrives: Pings are answered at once (so the ping is accurate), and inputs reach the match early.
   * The last moments are a precise sleep, so the next step starts on time.
   * @param duration Time to sleep, in nanoseconds
   */
  void sleep(std::uint64_t duration);
private:
  SDLSystem sdl_sys_;

  // The volley game being played (physics, score, rounds, pause) in a local game.
  // Empty outside the VolleyGame state, and in network matches (see network_match_).
  std::optional<Match> match_;

  // Views
  std::unique_ptr<view::IntroView> intro_view_ {nullptr};
  std::unique_ptr<view::MenuView> menu_view_ {nullptr};
  std::unique_ptr<view::VolleyView> volley_view_ {nullptr};
  std::unique_ptr<view::OptionsView> options_view_ {nullptr};
  std::unique_ptr<view::StatsView> stats_view_ {nullptr};
  std::unique_ptr<view::MessageView> message_view_ {nullptr};
  std::unique_ptr<view::NetworkMenuView> network_menu_view_ {nullptr};

  // Frame rate management
  unsigned int target_fps_ {25}; // Possible speeds are 20 / 25 / 30 fps
  // Speed for slow motion effect (fixed to 5 FPS)
  constexpr static unsigned int slow_motion_fps_ {5};
  // Duration of a frame in nanoseconds. This variable will be changed when slow motion is applied
  std::uint64_t target_frame_duration_ {ns_per_second / target_fps_};
  // Timestamp in nanoseconds of the last frame (to compute FPS)
  std::uint64_t last_frame_timestamp_ {0};
  // FPS estimation
  float current_fps_ {0.0};

  // Game state
  // Pause of the menu screen. In the VolleyGame state, the match holds the pause (see paused()).
  bool pause_ {false};
  bool enable_stats_ {false};  // Show the stats line (FPS, and the ping in a network game). F3 toggles it.
  unsigned int frame_counter_ {0};
  GameState state_ {GameState::Intro};
  // Menu state data
  MenuState menu_state_ {MenuState::Menu};
  MenuPlayerSelection player_selection_ {MenuPlayerSelection::SinglePlayer};
  OptionMenuSelection option_menu_select_ {OptionMenuSelection::Speed};
  SpeedOptionSelection speed_opt_select_ {SpeedOptionSelection::Medium};
  PointsOptionSelection points_opt_select_ {PointsOptionSelection::Fifteen};
  OnOffSelection music_opt_select_ {OnOffSelection::On};
  // Points to win, from the points option
  int win_score_ {15};

  // Network menu state data
  NetworkMenuSelection network_menu_select_ {NetworkMenuSelection::Role};
  NetworkRoleSelection network_role_select_ {NetworkRoleSelection::Host};
  SideSelection side_opt_select_ {SideSelection::Left};
  // The host's address typed by the guest (kept for the next time)
  std::string address_text_;
  // Why the last network game couldn't start from the network menu (shown over it until Enter)
  std::optional<std::string> network_menu_error_;
  // The network game was started from the network menu: leaving it goes back there (not to the intro)
  bool network_from_menu_ {false};
  // The text input (typing the address) is on
  bool text_input_on_ {false};

  // A mutex to block the event handler while compiling / processing events
  std::mutex events_mutex_;
  std::vector<SDL_Event> events_queue_;
  // Text typed since the last step (only while the text input is on). Copied from the events: their text doesn't
  // last until the step.
  std::string text_queue_;

  // Inputs
  // Local menu navigation (not synchronized in network games)
  MenuInput menu_input_ {};
  // Player controllers
  std::unique_ptr<PlayerController> controller_left_ {nullptr};
  std::unique_ptr<PlayerController> controller_right_ {nullptr};

  // A connected game controller and the player side it drives. The gamepad input is merged with the
  // keyboard, so either device can play a side. Opened, read and closed only on the step thread.
  struct Gamepad {
    // SDL gamepad handle. Closed when the controller is unplugged or the game ends (its deleter).
    std::unique_ptr<SDL_Gamepad, decltype(&SDL_CloseGamepad)> handle {nullptr, SDL_CloseGamepad};
    // Instance id of the controller (SDL_EVENT_GAMEPAD_* carry it to match the handle)
    SDL_JoystickID id {0};
    // The side it plays: the first controller plays left, the second right. Empty if both are taken
    // (an unassigned controller can still navigate the menus, but doesn't drive a player).
    std::optional<FieldSide> side {};
  };
  // The connected controllers, in the order they were plugged in
  std::vector<Gamepad> gamepads_;

  // Connection to the other machine in a network game. Empty in a local game.
  std::optional<net::Connection> connection_;
  // Host: this machine's local network address and port ("a.b.c.d:port"), to show while waiting.
  // Empty if the address couldn't be found (only the port is shown).
  std::string host_address_;
  // The current network match (input exchange, match, rollback). Empty outside network matches.
  // After a match (NetworkRematch state), the finished one: it keeps sending its inputs, in case the other machine
  // still needs them to finish it too.
  std::optional<net::NetworkMatch> network_match_;
  // Number of the network match on the connection (0 for the first one, then one more for each rematch)
  std::uint8_t match_number_ {0};
  // After a match: this player asked for a rematch, with this Ready message (sent until the other machine plays it)
  std::optional<net::ReadyMessage> rematch_ready_;
  // After a match: the other machine already sent inputs of the next match (it started it)
  bool peer_started_next_match_ {false};
  // Time of the last Ready message sent (ms), and the pace to send it
  std::uint64_t last_ready_sent_ms_ {0};
  constexpr static std::uint64_t ready_interval_ms_ {100};
  // Why the last network game ended (shown on the screen), and until when the guest shows it (ms)
  std::optional<net::DisconnectReason> network_notice_;
  std::uint64_t notice_end_ms_ {0};
  constexpr static std::uint64_t notice_duration_ms_ {4000};
  // Ticks a network match can run ahead of the other machine's input, predicting it (rollback). Beyond them, it
  // waits for the input. 8 ticks (320 ms at medium speed) cover the lag spikes of a WiFi LAN.
  constexpr static std::uint8_t max_prediction_ {8};
  // True if the last step couldn't run because the other machine's input hadn't arrived
  bool waiting_for_peer_ {false};
  // Longest wait for the other machine's input inside one step, when the tick can't run without it (2 ms):
  // too many ticks predicted already. See exchange_network_input().
  constexpr static std::uint64_t max_peer_wait_in_step_ {ns_per_second / 500};
  // The wait for the other machine's input before predicting it (10 ms). It's part of the frame
  // time, so it isn't visible; on a good network the input arrives within it, and nothing is predicted.
  constexpr static std::uint64_t max_wait_before_predicting_ {ns_per_second / 100};
  // The last step gave up waiting for the other machine (the frame schedule starts again)
  bool gave_up_waiting_ {false};
  // The matches of the two machines differed: the match was ended (shown on the rematch screen)
  bool match_differs_ {false};
  // While sleeping between frames, the socket is listened to until this long before the next step; the rest is
  // a precise sleep (the socket wait may wake up late, on some systems)
  constexpr static std::uint64_t precise_sleep_margin_ {ns_per_second / 500};
  // While waiting, the Input message is re-sent at this pace (in case the last ones were lost)
  constexpr static std::uint64_t network_resend_interval_ {ns_per_second / 400};
  // Time of the last Input message sent, in nanoseconds
  std::uint64_t last_input_sent_ {0};

  // Statistics of the network match, logged every second
  struct NetworkWaitStats {
    std::uint64_t period_start {0};  // Start of the logging period (ns)
    unsigned int ticks {0};          // Ticks simulated in the period
    unsigned int slow_ticks {0};     // Of them, the ones in slow motion (after a point)
    std::uint64_t slow_time {0};     // The frame time of the slow motion ticks (ns)
    unsigned int waits {0};          // Ticks that had to wait for the other machine
    std::uint64_t total_wait {0};    // Sum of the waits (ns)
    std::uint64_t max_wait {0};      // Longest wait (ns)
    unsigned int long_waits {0};     // Waits that gave up the step: the frame schedule restarts
    std::uint64_t rollbacks_at_start {0};   // Rollbacks of the match at the start of the period
    std::uint64_t resimulated_at_start {0};  // Ticks simulated again, at the start of the period
    std::uint32_t max_predicted {0};        // Most ticks run ahead with predicted inputs
    std::uint64_t slowed_down {0};          // Time added to the frames to stay in time (ns)
  };
  NetworkWaitStats wait_stats_ {};
  // When the wait for the current tick started (ns). Empty if it's not waiting.
  std::optional<std::uint64_t> wait_start_;

  /**
   * Process and compiles all events previously handled by handle_event
   * Afterwards, resets the event queue.
   * Local-only input (menu navigation, FPS toggle) is applied directly.
   * @return The simulation input from this machine's keyboard
   */
  TickInput compile_events();

  // Directions currently held on the gamepad(s) of a side (D-pad and left stick)
  struct PadDirections {
    bool left {false};
    bool right {false};
    bool up {false};
    bool down {false};
  };
  /**
   * Read the directions held on the gamepad(s) assigned to a side (D-pad and left stick past a
   * deadzone). Merged with the keyboard in compile_events, so either device moves the player.
   * @param side The side to read
   * @return The directions held (none if no gamepad plays that side)
   */
  [[nodiscard]] PadDirections gamepad_directions(FieldSide side) const;
  /** Open a newly connected gamepad and assign it the first free side (left, then right) */
  void add_gamepad(SDL_JoystickID id);
  /** Close a disconnected gamepad and free the side it played */
  void remove_gamepad(SDL_JoystickID id);
  /** @return The side a gamepad plays, or empty if it has none (or isn't a known controller) */
  [[nodiscard]] std::optional<FieldSide> gamepad_side(SDL_JoystickID id) const;

  /**
   * Apply the simulation input of this frame: pause toggle (menu only), and player inputs.
   * @param tick The input for this frame
   */
  void apply_tick_input(const TickInput& tick);

  /** @return True if the game is paused (the options menu is on the screen) */
  [[nodiscard]] bool paused() const;

  /**
   * @return The match being played: the local one, or the one of the network match.
   *         Only in the VolleyGame state.
   */
  [[nodiscard]] const Match& current_match() const;

  /**
   * Send and receive network messages, log the connection changes,
   * and start or end the network match when the other machine connects or leaves.
   */
  void update_network();

  /**
   * In a network match, schedule and send the local input, until the next tick can run.
   * Waits up to max_peer_wait_in_step_ for the other machine's input, if it's needed
   * (always in lockstep; with rollback, only once the prediction window is full).
   * @param keyboard This machine's keyboard input (either key set controls the local player)
   * @return True if the next tick can run. False if the other machine's input hasn't arrived yet
   *         (or the match ended while waiting)
   */
  bool exchange_network_input(const TickInput& keyboard);

  /**
   * Record that a network tick is simulated now (and how long it waited), and log the statistics every second
   * @param now Current time (ns)
   */
  void record_network_tick(std::uint64_t now);

  /**
   * Host or join a network game, and wait for the other machine
   * @param config How to start it
   * @throws std::system_error if the socket can't be opened (e.g. the port is in use)
   */
  void start_network_game(const net::NetConfig& config);

  /** Start the first network match with the match setup of the connection */
  void start_network_match();
  /**
   * Start a network match (the first one, or a rematch)
   * @param seed Seed of the match (the same on both machines)
   * @param settings Settings at the start (the same on both machines)
   */
  void start_network_match(std::uint32_t seed, const MatchSettings& settings);
  /** After a network match: go to the rematch screen (the finished match's inputs keep being sent) */
  void enter_network_rematch();
  /**
   * The state checks found that the two machines' matches differ (a bug, or builds that compute something
   * differently): end the match, and show it on the rematch screen. The other machine finds it too: this one keeps
   * sending the inputs of the match, with its state checks.
   */
  void end_differing_match();
  /** The other machine is gone: end the network match, and show why */
  void end_network_match();
  /** This player leaves the network game (options menu, or Esc while waiting): go back to the local game */
  void leave_network_game();

  /** The players leave the local match (options menu): go back to the main menu */
  void leave_local_match();
  /**
   * Render the screen shown while waiting for the other machine (host) or for the host to answer (guest).
   * Esc (the tick's pause toggle) leaves the network game.
   */
  void network_waiting_state(const TickInput& tick);
  /**
   * The network menu: choose to host or join, and their options. Esc goes back to the main menu.
   * @param tick This frame's input (Esc is its pause toggle)
   */
  void network_menu_state(const TickInput& tick);
  /** Start the network game chosen in the network menu (or show why it can't) */
  void start_network_game_from_menu();
  /** @return The rows of the network menu shown for the chosen role, in order */
  [[nodiscard]] std::vector<NetworkMenuSelection> network_menu_rows() const;
  /** Go to the network menu, over the main menu */
  void enter_network_menu();
  /** Turn the text input on or off (an on-screen keyboard may come with it) */
  void set_text_input(bool on);
  /** After a network match: show the result, and start the rematch once both players asked for it */
  void network_rematch_state();
  /** After the other machine left: show why, then go back to the intro */
  void network_notice_state();
  /** @return The message line that tells why the last network game ended (empty if none) */
  [[nodiscard]] std::string network_notice_text() const;
  /** @return The settings chosen in the options menu (the host sends them in its inputs) */
  [[nodiscard]] MatchSettings selected_settings() const;
  /** Use the settings of a network match: its speed, and (on the guest) show them in the options menu */
  void apply_network_settings(const MatchSettings& settings);

  /**
   * Start a new local game (from the menu)
   * @param seed Seed of the game's random numbers
   */
  void start_volley_game(std::uint32_t seed);
  /** Switch to the VolleyGame state, once the match is created (local or network) */
  void enter_volley_game();

  /** Play the player and ball sounds of a tick */
  void play_sounds(const MatchEvents& events) const;
  void play_player_sound(PlayerSound sound, FieldSide side) const;
  /** Control the game's logic for the Intro state */
  void intro_state();
  /** Control the game's logic for the main Menu state */
  void menu_state();
  /** Control the game's logic for the Options Menu state */
  void menu_options_state();
  /**
   * Control the game's logic for the VolleyGame state:
   * run a tick of the match, draw it, and play its sounds
   * @param tick The input of this tick
   */
  void volley_state(const TickInput& tick);
  /** Measure the FPS, and show the stats line (FPS, and the ping in a network game) if enabled */
  void display_stats();

  void change_game_speed(SpeedOptionSelection speed);
  void change_win_score(PointsOptionSelection win_points);
  void change_music(OnOffSelection music);

  /** @return The frames per second of a speed option */
  static unsigned int fps_for(SpeedOptionSelection speed);
  /** @return The points to win of a points option */
  static int win_score_for(PointsOptionSelection points);
  /** @return The points option with these points to win (the closest one) */
  static PointsOptionSelection points_for(int win_score);
};

} // namespace pika

#endif // PIKA_GAME_HPP
