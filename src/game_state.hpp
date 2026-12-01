#ifndef PIKA_GAME_STATE_HPP
#define PIKA_GAME_STATE_HPP

namespace pika {

/** Main game (outer) states */
enum class GameState {
  Intro,
  Menu,
  VolleyGame,
  NetworkWaiting,  // Network game: waiting for the other machine before the match starts
  NetworkRematch,  // Network game: after a match, waiting for both players to ask for a rematch
  NetworkNotice,   // Network game over: a message (the other machine left), then the intro
  NetworkMenu,     // Menu of the network game: host or join, and their options
};

/** Menu sub-states */
enum class MenuState {
  Menu,
  FadeOut
};

/** Possible game modes (selection at menu state) */
enum class MenuPlayerSelection {
  SinglePlayer,
  MultiPlayer,
  Network,
};

/*
 * Options menu enums.
 * Each one is numbered 0..N-1 in its on-screen order,
 * and declares its number of values in option_count below it.
 */

/** Number of values of an options menu enum (0: not an options menu enum) */
template <typename E>
inline constexpr int option_count = 0;

/** Option menu selection */
enum class OptionMenuSelection {
  Speed = 0,
  Points = 1,
  Music = 2,
  Leave = 3,  // Network games only
};
template <> inline constexpr int option_count<OptionMenuSelection> = 4;

enum class SpeedOptionSelection {
  Slow = 0,
  Medium = 1,
  Fast = 2,
};
template <> inline constexpr int option_count<SpeedOptionSelection> = 3;

enum class PointsOptionSelection {
  Five = 0,
  Ten = 1,
  Fifteen = 2,
};
template <> inline constexpr int option_count<PointsOptionSelection> = 3;

enum class OnOffSelection {
  On = 0,
  Off = 1,
};
template <> inline constexpr int option_count<OnOffSelection> = 2;

/** Rows of the network menu. Some are only shown to the host or to the guest. */
enum class NetworkMenuSelection {
  Role = 0,
  Address = 1,  // Join only
  Side = 2,     // Host only
  Start = 3,
};

enum class NetworkRoleSelection {
  Host = 0,
  Join = 1,
};
template <> inline constexpr int option_count<NetworkRoleSelection> = 2;

enum class SideSelection {
  Left = 0,
  Right = 1,
};
template <> inline constexpr int option_count<SideSelection> = 2;

} // namespace pika

#endif // PIKA_GAME_STATE_HPP
