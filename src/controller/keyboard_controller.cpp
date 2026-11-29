#include "pikaball/controller/keyboard_controller.hpp"

namespace pika {

KeyboardController::KeyboardController(const FieldSide &side) : PlayerController(side) {}


void KeyboardController::on_local_input(const PlayerInput &input) {
  input_ = input;
}

PlayerInput KeyboardController::on_update(const Physics&) {
  return input_;
}

} // namespace pika
