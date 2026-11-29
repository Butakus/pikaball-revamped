#include <doctest/doctest.h>

#include <pikaball/net/network_match.hpp>
#include <pikaball/random.hpp>

#include <cstdint>

#include "fake_link.hpp"

using namespace pika;
using namespace pika::net;
using namespace pika::test;

namespace {

/** One machine of the test: its network match, its random local inputs, and its speed */
struct Machine {
  NetworkMatch network_match;
  Rng input_rng;
  Rng speed_rng;
  int skip_percent;
  bool finished {false};

  Machine(const FieldSide side, const std::uint8_t delay, const std::uint8_t max_prediction,
          const std::uint32_t input_seed, const int skip_percent) :
    network_match(side, delay, max_prediction, 1234, 3), input_rng(input_seed), speed_rng(input_seed + 1),
    skip_percent(skip_percent)
  {}

  /** Random local input: the directions change now and then, power hits are frequent, pauses are rare */
  SideInput random_input() {
    return {
      .player = {
        .direction_x = static_cast<DirX>(input_rng.rand_int() % 3 - 1),
        .direction_y = static_cast<DirY>(input_rng.rand_int() % 3 - 1),
        .power_hit = input_rng.rand_int() % 4 == 0,
      },
      .pause_toggle = input_rng.rand_int() % 500 == 0,
    };
  }

  /** A frame of the game loop, up to the last tick: schedule the local input, run a tick if possible, send */
  void frame(const std::uint64_t now, FakeLink& outgoing, const std::uint32_t last_tick) {
    if (speed_rng.rand_int() % 100 < skip_percent) {
      return;  // A slower machine misses frames
    }
    if (network_match.current_tick() < last_tick) {
      network_match.add_local_input(random_input());
      if (network_match.ready()) {
        finished |= network_match.advance().finished;
      }
    }
    outgoing.send(now, network_match.make_message());
  }

  void receive(const std::uint64_t now, FakeLink& incoming) {
    for (const auto& datagram : incoming.deliver(now)) {
      REQUIRE(network_match.receive_message(datagram));
    }
  }
};

/** Run both machines over a bad network up to last_tick, until every tick is confirmed on both */
void play(Machine& host, Machine& guest, const std::uint32_t last_tick) {
  FakeLink to_guest(30);
  FakeLink to_host(31);
  std::uint64_t now = 0;
  const auto done = [&] {
    return host.network_match.current_tick() >= last_tick && guest.network_match.current_tick() >= last_tick &&
           host.network_match.confirmed_ticks() >= last_tick && guest.network_match.confirmed_ticks() >= last_tick;
  };
  while (!done() && now < 100 * last_tick) {
    host.frame(now, to_guest, last_tick);
    guest.frame(now, to_host, last_tick);
    ++now;
    host.receive(now, to_host);
    guest.receive(now, to_guest);
  }
  REQUIRE(done());
  // Apply the last corrections (they're applied on the next tick, which won't run)
  host.network_match.roll_back();
  guest.network_match.roll_back();
}

} // namespace

TEST_CASE("NetworkMatch: two machines end with the same match over a bad network") {
  constexpr std::uint32_t ticks = 4000;
  std::uint8_t delay {0};
  std::uint8_t host_prediction {8};
  std::uint8_t guest_prediction {8};
  SUBCASE("both roll back, no input delay") {}
  SUBCASE("both roll back, input delay 2") { delay = 2; }
  SUBCASE("the host rolls back, the guest plays in lockstep") { guest_prediction = 0; }
  CAPTURE(delay);
  CAPTURE(host_prediction);
  CAPTURE(guest_prediction);

  // The host runs every frame, the guest misses some: the host is ahead and predicts
  Machine host(FieldSide::Left, delay, host_prediction, 1, 0);
  Machine guest(FieldSide::Right, delay, guest_prediction, 2, 25);
  play(host, guest, ticks);

  // The same match on both machines, after thousands of predictions and corrections
  CHECK(host.network_match.match() == guest.network_match.match());
  CHECK(host.network_match.predicted_ticks() == 0);
  CHECK(guest.network_match.predicted_ticks() == 0);
  CHECK(host.network_match.rollbacks() > 100);
  if (guest_prediction == 0) {
    CHECK(guest.network_match.rollbacks() == 0);
  }
  // The game was played to the end (3 points), and both machines saw it finish
  CHECK(host.network_match.match().state() == VolleyGameState::GameEnd);
  CHECK(host.finished);
  CHECK(guest.finished);
}

TEST_CASE("NetworkMatch: in lockstep it never predicts nor rolls back") {
  Machine host(FieldSide::Left, 1, 0, 1, 0);
  Machine guest(FieldSide::Right, 1, 0, 2, 25);
  play(host, guest, 1000);
  CHECK(host.network_match.match() == guest.network_match.match());
  CHECK(host.network_match.rollbacks() == 0);
  CHECK(guest.network_match.rollbacks() == 0);
}

TEST_CASE("NetworkMatch: a wrong prediction is corrected on the next tick") {
  NetworkMatch host(FieldSide::Left, 0, 4, 99, 15);
  NetworkMatch guest(FieldSide::Right, 0, 0, 99, 15);

  // The host runs 3 ticks ahead with idle predictions for the guest
  for (int i = 0; i < 3; ++i) {
    host.add_local_input({});
    REQUIRE(host.ready());
    host.advance();
  }
  CHECK(host.predicted_ticks() == 3);

  // The guest pauses on tick 1 (the host can't predict it)
  for (int tick = 0; tick < 3; ++tick) {
    REQUIRE(guest.receive_message(host.make_message()));
    guest.add_local_input({.player = {}, .pause_toggle = tick == 1});
    REQUIRE(guest.ready());
    guest.advance();
  }
  REQUIRE(guest.match().paused());
  CHECK_FALSE(host.match().paused());

  // The host receives the real inputs: its next tick rolls back to tick 1 first
  REQUIRE(host.receive_message(guest.make_message()));
  host.add_local_input({});
  REQUIRE(host.ready());
  host.advance();
  CHECK(host.rollbacks() == 1);
  CHECK(host.resimulated_ticks() == 2);  // Ticks 1 and 2, then tick 3 runs
  CHECK(host.match().paused());
}
