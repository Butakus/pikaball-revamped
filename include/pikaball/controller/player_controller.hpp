#ifndef PIKA_PLAYER_CONTROLLER_HPP
#define PIKA_PLAYER_CONTROLLER_HPP

#include <pikaball/input.hpp>
#include <pikaball/physics/physics.hpp>

namespace pika {

/**
* Base class for all types of player controllers.
* A PlayerController must provide the player input based on the game state.
* The derived classes may be used to control the pikachus from a keyboard,
* a computer algorithm, data from a socket, etc.
*/
class PlayerController {
public:
  /**
   *
   * @param side the side of the field where this pikachu is playing
   */
  explicit PlayerController(const FieldSide& side) : field_side_(side) {}
  virtual ~PlayerController() = default;

  /**
   * Main controller function.
   * This function will be called by the game at each frame when the world is updated.
   * @param physics The current state of the game physics (read the ball and players with its getters)
   * @return The player input for the player that is being controlled.
   */
  [[nodiscard]] virtual PlayerInput on_update(const Physics& physics) = 0;

  /**
   * This function will be called when a new game start.
   * It can be overridden if the controller wants to do any setup before the game starts.
   * @param physics The current state of the game physics (Ball and players).
   */
  virtual void on_game_start([[maybe_unused]] const Physics& physics) {}

  /**
   * This function will be called when a new round start.
   * It can be overridden if the controller wants to do any setup before the round starts.
   * @param physics The current state of the game physics (Ball and players).
   */
  virtual void on_round_start([[maybe_unused]] const Physics& physics) {}

  /**
   * This function will be called at each frame
   * with the input from this machine's devices (e.g. keyboard/joystick) for this controller's side.
   * It can be overridden by controllers that play with local input. Other controllers can ignore it.
   * @param input The local input for this controller's side.
   */
  virtual void on_local_input([[maybe_unused]] const PlayerInput& input) {}

protected:
  FieldSide field_side_;
};

} // namespace pika

#endif // PIKA_PLAYER_CONTROLLER_HPP
