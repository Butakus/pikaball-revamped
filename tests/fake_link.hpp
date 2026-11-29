#ifndef PIKA_TESTS_FAKE_LINK_HPP
#define PIKA_TESTS_FAKE_LINK_HPP

#include <pikaball/random.hpp>

#include <cstdint>
#include <vector>

namespace pika::test {

/** One direction of a bad network: drops, delays (so reorders) and duplicates datagrams */
class FakeLink {
public:
  explicit FakeLink(const std::uint32_t seed) : rng_(seed) {}

  void send(const std::uint64_t now, const std::vector<std::uint8_t>& datagram) {
    if (rng_.rand_int() % 100 < loss_percent) {
      return;
    }
    in_flight_.push_back({now + rng_.rand_int() % max_delay, datagram});
    if (rng_.rand_int() % 100 < duplicate_percent) {
      in_flight_.push_back({now + rng_.rand_int() % max_delay, datagram});
    }
  }

  /** @return The datagrams that arrive at this time, in random order */
  std::vector<std::vector<std::uint8_t>> deliver(const std::uint64_t now) {
    std::vector<std::vector<std::uint8_t>> arrived;
    std::erase_if(in_flight_, [&](const InFlight& datagram) {
      if (datagram.arrival <= now) {
        arrived.push_back(datagram.data);
        return true;
      }
      return false;
    });
    return arrived;
  }

private:
  static constexpr int loss_percent {30};
  static constexpr int duplicate_percent {10};
  static constexpr int max_delay {5};

  struct InFlight {
    std::uint64_t arrival;
    std::vector<std::uint8_t> data;
  };
  Rng rng_;
  std::vector<InFlight> in_flight_;
};

} // namespace pika::test

#endif // PIKA_TESTS_FAKE_LINK_HPP
