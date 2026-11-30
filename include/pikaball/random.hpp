
#ifndef PIKA_RANDOM_HPP
#define PIKA_RANDOM_HPP

#include <cstdint>
#include <random>

#include <pikaball/state_hash.hpp>

namespace pika {

/**
 * Seedable random number generator.
 *
 * The machine code of the original game uses the "_rand()" function of the Visual Studio 1988 library.
 * This is the same generator: a linear congruential generator with 32 bits of state,
 * that returns bits 16 to 30 of the state. A given seed produces the same sequence on every platform.
 */
class Rng {
public:
  explicit Rng(const std::uint32_t seed) : state_(seed) {}

  /** Two generators are equal if they will produce the same sequence */
  bool operator==(const Rng&) const = default;

  /** Add the state to a hash (same as operator==) */
  void add_to_hash(StateHash& hash) const { hash.add(state_); }

  /** Restart the sequence with a new seed */
  void seed(const std::uint32_t seed) { state_ = seed; }

  /** Return a random integer in the range [0, 32767] */
  std::uint16_t rand_int() {
    // Unsigned arithmetic wraps around modulo 2^32, like the original
    state_ = state_ * 214013u + 2531011u;
    return static_cast<std::uint16_t>((state_ >> 16) & 0x7FFFu);
  }

private:
  std::uint32_t state_;
};

/**
 * Return a random integer in the range [0, 32767] from a generator shared
 * by the whole game, seeded from std::random_device on first use.
 * The physics simulation uses its own Rng.
 */
inline std::uint16_t rand_int() {
  static Rng shared {std::random_device{}()};
  return shared.rand_int();
}

} // namespace pika

#endif // PIKA_RANDOM_HPP
