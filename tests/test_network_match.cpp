#include <doctest/doctest.h>

#include <pikaball/net/network_match.hpp>
#include <pikaball/random.hpp>

#include <cstdint>
#include <functional>
#include <vector>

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
  int game_overs {0};
  // The host's inputs carry its settings: settings_at(n) for its n-th input. Empty on the guest.
  std::function<MatchSettings(int)> settings_at;
  int inputs_added {0};

  Machine(const FieldSide side, const std::uint8_t delay, const std::uint8_t max_prediction,
          const std::uint32_t input_seed, const int skip_percent, const std::uint32_t match_seed = 1234) :
    network_match(side, delay, max_prediction, 0, match_seed, {.speed = 0, .win_score = 3}),
    input_rng(input_seed), speed_rng(input_seed + 1),
    skip_percent(skip_percent)
  {}

  /** Random local input: the directions change now and then, power hits are frequent, pauses are rare */
  SideInput random_input() {
    SideInput input {
      .player = {
        .direction_x = static_cast<DirX>(input_rng.rand_int() % 3 - 1),
        .direction_y = static_cast<DirY>(input_rng.rand_int() % 3 - 1),
        .power_hit = input_rng.rand_int() % 4 == 0,
      },
      .pause_toggle = input_rng.rand_int() % 500 == 0,
    };
    if (settings_at) {
      input.settings = settings_at(inputs_added);
    }
    ++inputs_added;
    return input;
  }

  /** A frame of the game loop, up to the last tick: schedule the local input, run a tick if possible, send */
  void frame(const std::uint64_t now, FakeLink& outgoing, const std::uint32_t last_tick) {
    if (speed_rng.rand_int() % 100 < skip_percent) {
      return;  // A slower machine misses frames
    }
    if (network_match.current_tick() < last_tick) {
      network_match.add_local_input(random_input());
      if (network_match.ready()) {
        const MatchEvents events = network_match.advance();
        finished |= events.finished;
        game_overs += events.game_over ? 1 : 0;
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
  // The game was played to the end (3 points), and both machines saw it end once, and finish
  CHECK(host.network_match.match().state() == VolleyGameState::GameEnd);
  CHECK(host.game_overs == 1);
  CHECK(guest.game_overs == 1);
  CHECK(host.finished);
  CHECK(guest.finished);
  // The state checks found the same matches
  CHECK_FALSE(host.network_match.state_mismatch());
  CHECK_FALSE(guest.network_match.state_mismatch());
  CHECK(host.network_match.matched_checks() > ticks / NetworkSession::check_interval_ticks / 2);
  CHECK(guest.network_match.matched_checks() > ticks / NetworkSession::check_interval_ticks / 2);
}

TEST_CASE("NetworkMatch: the state checks detect matches that differ") {
  std::uint8_t prediction {8};
  SUBCASE("rollback") {}
  SUBCASE("lockstep") { prediction = 0; }
  CAPTURE(prediction);
  // A different seed on each machine (a bug: they must have the same one): the random numbers differ from the start
  Machine host(FieldSide::Left, 1, prediction, 1, 0, 1234);
  Machine guest(FieldSide::Right, 1, prediction, 2, 25, 4321);
  play(host, guest, 500);
  CHECK(host.network_match.state_mismatch() == NetworkSession::check_interval_ticks);
  CHECK(guest.network_match.state_mismatch() == NetworkSession::check_interval_ticks);
  CHECK(host.network_match.matched_checks() == 0);
}

TEST_CASE("NetworkMatch: when one machine stops at a difference, the other one finds it too") {
  // Like the game: a machine that finds the difference ends the match, and only keeps sending its last message
  // (the rematch screen). The other one must still find it, with the checks in those messages.
  std::uint8_t prediction {8};
  SUBCASE("rollback") {}
  SUBCASE("lockstep") { prediction = 0; }
  CAPTURE(prediction);
  Machine host(FieldSide::Left, 1, prediction, 1, 0, 1234);
  Machine guest(FieldSide::Right, 1, prediction, 2, 25, 4321);
  FakeLink to_guest(30);
  FakeLink to_host(31);
  const auto step = [](Machine& machine, const std::uint64_t now, FakeLink& outgoing) {
    if (machine.network_match.state_mismatch()) {
      outgoing.send(now, machine.network_match.make_message());
    } else {
      machine.frame(now, outgoing, 100000);
    }
  };
  std::uint64_t now = 0;
  while (!(host.network_match.state_mismatch() && guest.network_match.state_mismatch()) && now < 10000) {
    step(host, now, to_guest);
    step(guest, now, to_host);
    ++now;
    host.receive(now, to_host);
    guest.receive(now, to_guest);
  }
  CHECK(host.network_match.state_mismatch() == NetworkSession::check_interval_ticks);
  CHECK(guest.network_match.state_mismatch() == NetworkSession::check_interval_ticks);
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
  NetworkMatch host(FieldSide::Left, 0, 4, 0, 99, {.speed = 0, .win_score = 15});
  NetworkMatch guest(FieldSide::Right, 0, 0, 0, 99, {.speed = 0, .win_score = 15});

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

namespace {

/** Run both machines for some ticks, exchanging every message: no predictions */
void play_synced(NetworkMatch& host, NetworkMatch& guest, const int ticks) {
  for (int i = 0; i < ticks; ++i) {
    host.add_local_input({});
    guest.add_local_input({});
    REQUIRE(host.receive_message(guest.make_message()));
    REQUIRE(guest.receive_message(host.make_message()));
    REQUIRE(host.ready());
    REQUIRE(guest.ready());
    host.advance();
    guest.advance();
  }
}

constexpr SideInput jump {.player = {.direction_x = DirX::None, .direction_y = DirY::Up, .power_hit = false},
                          .pause_toggle = false};
constexpr SideInput walk {.player = {.direction_x = DirX::Right, .direction_y = DirY::None, .power_hit = false},
                          .pause_toggle = false};

} // namespace

TEST_CASE("NetworkMatch: each sound is played once, even when its tick runs again") {
  NetworkMatch host(FieldSide::Left, 0, 4, 0, 99, {.speed = 0, .win_score = 15});
  NetworkMatch guest(FieldSide::Right, 0, 0, 0, 99, {.speed = 0, .win_score = 15});
  // Past the start of the game: the players can move
  play_synced(host, guest, static_cast<int>(Match::new_game_frames) + 5);
  REQUIRE(host.match().state() == VolleyGameState::PlayRound);
  REQUIRE(host.predicted_ticks() == 0);

  SUBCASE("a sound that appears when a prediction is corrected is played late") {
    // The host runs 3 ticks ahead, predicting the guest idle: no sound from the guest
    for (int i = 0; i < 3; ++i) {
      host.add_local_input({});
      REQUIRE(host.ready());
      CHECK(host.advance().sound_right == PlayerSound::None);
    }
    // The guest jumps on the first of those ticks
    REQUIRE(guest.receive_message(host.make_message()));
    guest.add_local_input(jump);
    REQUIRE(guest.ready());
    CHECK(guest.advance().sound_right == PlayerSound::Chu);

    // The host corrects it on its next tick, and plays the jump late, once
    REQUIRE(host.receive_message(guest.make_message()));
    host.add_local_input({});
    REQUIRE(host.ready());
    CHECK(host.advance().sound_right == PlayerSound::Chu);
    CHECK(host.rollbacks() == 1);
    host.add_local_input({});
    REQUIRE(host.ready());
    CHECK(host.advance().sound_right == PlayerSound::None);
  }

  SUBCASE("a sound already played isn't played again") {
    // The host jumps on the first of 3 ticks ahead, predicting the guest idle
    host.add_local_input(jump);
    REQUIRE(host.ready());
    CHECK(host.advance().sound_left == PlayerSound::Chu);
    for (int i = 0; i < 2; ++i) {
      host.add_local_input({});
      REQUIRE(host.ready());
      CHECK(host.advance().sound_left == PlayerSound::None);
    }
    // The guest walks on that same tick: the host runs it again, with its jump
    REQUIRE(guest.receive_message(host.make_message()));
    guest.add_local_input(walk);
    REQUIRE(guest.ready());
    guest.advance();
    REQUIRE(host.receive_message(guest.make_message()));
    host.add_local_input({});
    REQUIRE(host.ready());
    CHECK(host.advance().sound_left == PlayerSound::None);
    CHECK(host.rollbacks() == 1);
    CHECK(host.resimulated_ticks() == 3);
  }
}

TEST_CASE("NetworkMatch: the game over is reported once its tick is confirmed") {
  // The host plays random inputs, the guest stays idle (so the host always predicts it right)
  Rng rng {17};
  std::vector<SideInput> host_inputs(5000);
  for (SideInput& input : host_inputs) {
    input.player = {
      .direction_x = static_cast<DirX>(rng.rand_int() % 3 - 1),
      .direction_y = static_cast<DirY>(rng.rand_int() % 3 - 1),
      .power_hit = rng.rand_int() % 4 == 0,
    };
  }
  // The tick that ends the game (the first point wins)
  Match reference {99, 1};
  std::size_t game_over_tick = 0;
  while (game_over_tick < host_inputs.size() &&
         !reference.advance({.left = host_inputs[game_over_tick].player, .right = {}, .pause_toggle = false}).game_over) {
    ++game_over_tick;
  }
  REQUIRE(game_over_tick + 4 < host_inputs.size());

  NetworkMatch host(FieldSide::Left, 0, 4, 0, 99, {.speed = 0, .win_score = 1});
  NetworkMatch guest(FieldSide::Right, 0, 0, 0, 99, {.speed = 0, .win_score = 1});
  for (std::size_t tick = 0; tick < game_over_tick; ++tick) {
    host.add_local_input(host_inputs[tick]);
    guest.add_local_input({});
    REQUIRE(host.receive_message(guest.make_message()));
    REQUIRE(guest.receive_message(host.make_message()));
    REQUIRE(host.ready());
    REQUIRE(guest.ready());
    CHECK_FALSE(host.advance().game_over);
    CHECK_FALSE(guest.advance().game_over);
  }

  // The host runs the game over tick and 2 more ahead: the game has ended, but those ticks aren't confirmed
  for (std::size_t tick = game_over_tick; tick < game_over_tick + 3; ++tick) {
    host.add_local_input(host_inputs[tick]);
    REQUIRE(host.ready());
    CHECK_FALSE(host.advance().game_over);
  }
  CHECK(host.match().state() == VolleyGameState::GameEnd);

  // The guest plays in lockstep: its game over tick is confirmed when it runs
  for (int i = 0; i < 3; ++i) {
    REQUIRE(guest.receive_message(host.make_message()));
    guest.add_local_input({});
    REQUIRE(guest.ready());
    CHECK(guest.advance().game_over == (i == 0));
  }
  // The host gets the guest's inputs: the game over is confirmed, and reported once
  REQUIRE(host.receive_message(guest.make_message()));
  host.add_local_input(host_inputs[game_over_tick + 3]);
  REQUIRE(host.ready());
  CHECK(host.advance().game_over);
  CHECK(host.rollbacks() == 0);
  host.add_local_input(host_inputs[game_over_tick + 4]);
  REQUIRE(host.ready());
  CHECK_FALSE(host.advance().game_over);
}

TEST_CASE("NetworkMatch: the host's settings change the match on the same tick on both machines") {
  // 15 points to win at the start; the host changes the speed now and then, and lowers the points to 3
  Machine host(FieldSide::Left, 2, 8, 1, 0);
  Machine guest(FieldSide::Right, 2, 8, 2, 25);
  const MatchSettings start {.speed = 0, .win_score = 15};
  host.network_match = NetworkMatch(FieldSide::Left, 2, 8, 0, 1234, start);
  guest.network_match = NetworkMatch(FieldSide::Right, 2, 8, 0, 1234, start);
  host.settings_at = [](const int n) {
    return MatchSettings {.speed = static_cast<std::uint8_t>((n / 300) % 3),
                          .win_score = static_cast<std::uint8_t>(n < 1500 ? 15 : 3)};
  };
  play(host, guest, 5000);

  CHECK(host.network_match.match() == guest.network_match.match());
  CHECK(guest.network_match.match().settings().win_score == 3);
  // The game ended with the new points (it would need 15 points before)
  CHECK(host.network_match.match().state() == VolleyGameState::GameEnd);
  CHECK(host.network_match.match().score_left() + host.network_match.match().score_right() < 15 + 14);
  CHECK(std::max(host.network_match.match().score_left(), host.network_match.match().score_right()) >= 3);
  CHECK(host.finished);
  CHECK(guest.finished);
}
