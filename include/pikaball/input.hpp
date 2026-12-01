#ifndef PIKA_INPUT_HPP
#define PIKA_INPUT_HPP

#include <cstdint>
#include <optional>
#include <string>

namespace pika {

struct MenuInput {
  bool up = false;
  bool down = false;
  bool left = false;
  bool right = false;
  bool enter_left = false;
  bool enter_right = false;
  bool enter = false;  // Will be true if any of the other two are true
  // Text typed while the text input is on (an address in the network menu), and Backspace
  std::string text;
  bool erase = false;
};

enum class DirX {
  Left = -1,
  None = 0,
  Right = 1,
};

enum class DirY {
  Up = -1,
  None = 0,
  Down = 1,
};

struct PlayerInput {
  DirX direction_x;
  DirY direction_y;
  bool power_hit;

  bool operator==(const PlayerInput&) const = default;
};

/**
 * The game settings that can change during a match. In a network match, the host chooses them.
 */
struct MatchSettings {
  // Speed option (an index of the game's speed options: the match only keeps it for the game)
  std::uint8_t speed {0};
  // Points needed to win
  std::uint8_t win_score {15};

  bool operator==(const MatchSettings&) const = default;
};

/**
 * All the input that drives the game simulation in one frame.
 * In a network game, both machines must apply the same TickInput on the same frame.
 */
struct TickInput {
  PlayerInput left {};
  PlayerInput right {};
  bool pause_toggle {false};
  // New settings from this tick on (in a network match, from the host's input). Nothing: no change.
  std::optional<MatchSettings> settings {};
};

/**
 * One player's part of a TickInput: their PlayerInput and their pause key.
 * In a network game, each machine sends its own player's SideInput to the other one.
 */
struct SideInput {
  PlayerInput player {};
  bool pause_toggle {false};
  // The host's current settings (in every input of the host). Nothing in the guest's inputs.
  std::optional<MatchSettings> settings {};

  bool operator==(const SideInput&) const = default;
};

/**
 * Utility function to extract the x direction from a PlayerInput struct.
 * @param input_left The value of the input left key
 * @param input_right The value of the input right key
 * @return DirX object with the values [-1, 0, 1] (Left, None, Right)
 */
inline DirX get_input_direction_x(const bool input_left, const bool input_right) {
  // Convert the left/right input keys to a DirX value
  DirX direction_x = DirX::None;
  if (input_left) {
    direction_x = DirX::Left;
  }
  else if (input_right) {
    direction_x = DirX::Right;
  }
  return direction_x;
}

/**
 * Utility function to extract the x direction from a PlayerInput struct.
 * @param input_up The value of the input up key
 * @param input_down The value of the input down key
 * @return Integer with the values [-1, 0, 1] (up, nothing, down)
 */
inline DirY get_input_direction_y(const bool input_up, const bool input_down) {
  // Convert the up/down input keys to a DirY value
  DirY direction_y = DirY::None;
  if (input_up) {
    direction_y = DirY::Up;
  }
  else if (input_down) {
    direction_y = DirY::Down;
  }
  return direction_y;
}

} // namespace pika

#endif // PIKA_INPUT_HPP
