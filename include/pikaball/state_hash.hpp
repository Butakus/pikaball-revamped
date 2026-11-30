#ifndef PIKA_STATE_HASH_HPP
#define PIKA_STATE_HASH_HPP

#include <concepts>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace pika {

/**
 * A hash of the state of a match (FNV-1a, 32 bits), to check that the two machines of a network game have the
 * same match. It's not for security: it only has to change when the state does.
 *
 * Each value is added as a 64-bit little-endian integer, so the hash is the same on every platform and compiler
 * (the bytes of the objects can't be used: padding, and the sizes of int and enums can differ).
 */
class StateHash {
public:
  /** Add integers, enums and bools, in order */
  template <typename... Values>
    requires ((std::integral<Values> || std::is_enum_v<Values>) && ...)
  void add(const Values... values) {
    (add_value(values), ...);
  }

  [[nodiscard]] std::uint32_t value() const { return hash_; }

private:
  std::uint32_t hash_ {2166136261u};

  template <typename Value>
  void add_value(const Value value) {
    std::uint64_t bits {0};
    if constexpr (std::is_enum_v<Value>) {
      bits = static_cast<std::uint64_t>(std::to_underlying(value));
    } else {
      bits = static_cast<std::uint64_t>(value);
    }
    for (int byte = 0; byte < 8; ++byte) {
      hash_ ^= static_cast<std::uint32_t>((bits >> (8 * byte)) & 0xFFu);
      hash_ *= 16777619u;
    }
  }
};

} // namespace pika

#endif // PIKA_STATE_HASH_HPP
