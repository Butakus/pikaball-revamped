#include <doctest/doctest.h>

#include <pikaball/net/network_session.hpp>
#include <pikaball/net/protocol.hpp>
#include <pikaball/physics/physics.hpp>
#include <pikaball/random.hpp>

#include <cstdint>
#include <vector>

#include "fake_link.hpp"
#include "helpers.hpp"

using namespace pika;
using namespace pika::net;
using namespace pika::test;

namespace {

/** Random but valid side input. Pause presses are rare. */
SideInput random_side_input(Rng& rng) {
  return {
    .player = {
      .direction_x = static_cast<DirX>(rng.rand_int() % 3 - 1),
      .direction_y = static_cast<DirY>(rng.rand_int() % 3 - 1),
      .power_hit = rng.rand_int() % 4 == 0,
    },
    .pause_toggle = rng.rand_int() % 200 == 0,
  };
}

SideInput hit() {
  return {.player = input::power_hit(), .pause_toggle = false};
}

/** Decode the message a session would send now */
InputMessage message_of(const NetworkSession& session) {
  const auto message = decode_input(session.make_message());
  REQUIRE(message);
  return *message;
}

} // namespace

TEST_CASE("Protocol: side inputs round-trip in 16 bits") {
  for (const DirX x : {DirX::Left, DirX::None, DirX::Right}) {
    for (const DirY y : {DirY::Up, DirY::None, DirY::Down}) {
      for (const bool power_hit : {false, true}) {
        for (const bool pause : {false, true}) {
          const SideInput input {.player = {x, y, power_hit}, .pause_toggle = pause};
          CHECK(decode_side_input(encode_side_input(input)) == input);
        }
      }
    }
  }
  CHECK_FALSE(decode_side_input(0x0003));  // x direction 3 doesn't exist
  CHECK_FALSE(decode_side_input(0x000C));  // y direction 3 doesn't exist
  CHECK_FALSE(decode_side_input(0x2000));  // Reserved bit
}

TEST_CASE("Protocol: the host's settings round-trip in the side input bits") {
  for (std::uint8_t speed = 0; speed <= 3; ++speed) {
    for (std::uint8_t win_score = 1; win_score <= 15; ++win_score) {
      const SideInput input {
        .player = {DirX::Right, DirY::Up, true},
        .pause_toggle = true,
        .settings = MatchSettings {.speed = speed, .win_score = win_score},
      };
      CHECK(decode_side_input(encode_side_input(input)) == input);
    }
  }
  CHECK_FALSE(decode_side_input(0x0040));  // Settings with 0 points to win
  CHECK_FALSE(decode_side_input(0x0200));  // Points to win without the settings bit
  CHECK_FALSE(decode_side_input(0x0080));  // Speed without the settings bit
}

TEST_CASE("Protocol: ready messages round-trip and invalid ones are rejected") {
  const ReadyMessage message {.match = 200, .seed = 0xCAFEF00D, .settings = {.speed = 2, .win_score = 10}};
  std::vector<std::uint8_t> datagram = encode_ready(message);
  CHECK(decode_type(datagram) == MessageType::Ready);
  CHECK(decode_ready(datagram) == message);

  SUBCASE("truncated") {
    datagram.pop_back();
    CHECK_FALSE(decode_ready(datagram));
  }
  SUBCASE("invalid settings") {
    datagram.back() = 0;  // 0 points to win
    CHECK_FALSE(decode_ready(datagram));
  }
  SUBCASE("another message") {
    CHECK_FALSE(decode_ready(encode_message(MessageType::Hello)));
  }
}

TEST_CASE("Protocol: input messages round-trip and invalid ones are rejected") {
  const InputMessage message {
    .match = 7,
    .received = 123456,
    .first_tick = 70000,
    .inputs = {SideInput {}, hit(), SideInput {.player = input::move(DirX::Left), .pause_toggle = true}},
  };
  std::vector<std::uint8_t> datagram = encode_input(message);
  CHECK(decode_input(datagram) == message);

  SUBCASE("empty window") {
    const InputMessage ack_only {.received = 5, .first_tick = 9, .inputs = {}};
    CHECK(decode_input(encode_input(ack_only)) == ack_only);
  }
  SUBCASE("with a state check") {
    InputMessage with_check = message;
    with_check.check = StateCheck {.ticks = 4096, .hash = 0xDEADBEEF};
    datagram = encode_input(with_check);
    CHECK(datagram.size() == 12 + 2 * 3 + 8);
    CHECK(decode_input(datagram) == with_check);
    // Only the whole check: 4 more bytes are invalid
    datagram.resize(datagram.size() - 4);
    CHECK_FALSE(decode_input(datagram));
  }
  SUBCASE("truncated") {
    datagram.pop_back();
    CHECK_FALSE(decode_input(datagram));
  }
  SUBCASE("extra bytes") {
    datagram.push_back(0);
    CHECK_FALSE(decode_input(datagram));
  }
  SUBCASE("an invalid input") {
    datagram.back() = 0xFF;
    CHECK_FALSE(decode_input(datagram));
  }
  SUBCASE("more inputs than allowed") {
    datagram[11] = static_cast<std::uint8_t>(max_inputs_per_message + 1);
    datagram.resize(12 + 2 * (max_inputs_per_message + 1), 0);
    CHECK_FALSE(decode_input(datagram));
  }
}

TEST_CASE("NetworkSession: the first ticks are idle and need no message") {
  constexpr std::uint8_t delay = 3;
  NetworkSession session(FieldSide::Left, delay);
  for (std::uint32_t tick = 0; tick < delay; ++tick) {
    session.add_local_input(hit());
    REQUIRE(session.ready());
    CHECK(session.current_input().left == input::idle());
    CHECK(session.current_input().right == input::idle());
    session.advance();
  }
  // From here on, the remote input is needed
  session.add_local_input(hit());
  CHECK(session.current_tick() == delay);
  CHECK_FALSE(session.ready());
  session.advance();  // Does nothing while not ready
  CHECK(session.current_tick() == delay);
}

TEST_CASE("NetworkSession: inputs are applied input_delay ticks later, on the right side") {
  constexpr std::uint8_t delay = 2;
  NetworkSession host(FieldSide::Left, delay);
  NetworkSession guest(FieldSide::Right, delay);

  // Tick 0: the host presses hit, the guest moves left. Both are scheduled for tick 2.
  host.add_local_input(hit());
  guest.add_local_input({.player = input::move(DirX::Left), .pause_toggle = true});
  for (int tick = 0; tick < delay; ++tick) {
    REQUIRE(host.ready());
    REQUIRE(guest.ready());
    host.advance();
    guest.advance();
    host.add_local_input({});
    guest.add_local_input({});
  }
  CHECK_FALSE(host.ready());
  REQUIRE(host.receive_message(guest.make_message()));
  REQUIRE(guest.receive_message(host.make_message()));
  REQUIRE(host.ready());
  REQUIRE(guest.ready());

  const TickInput expected {.left = input::power_hit(), .right = input::move(DirX::Left), .pause_toggle = true};
  CHECK(host.current_input().left == expected.left);
  CHECK(host.current_input().right == expected.right);
  CHECK(host.current_input().pause_toggle);
  CHECK(guest.current_input().left == expected.left);
  CHECK(guest.current_input().right == expected.right);
  CHECK(guest.current_input().pause_toggle);
}

TEST_CASE("NetworkSession: without input delay, every tick needs the remote input") {
  NetworkSession host(FieldSide::Left, 0);
  NetworkSession guest(FieldSide::Right, 0);
  host.add_local_input(hit());
  CHECK_FALSE(host.ready());
  guest.add_local_input({});
  REQUIRE(host.receive_message(guest.make_message()));
  REQUIRE(host.ready());
  CHECK(host.current_input().left == input::power_hit());
  CHECK(host.current_input().right == input::idle());
}

TEST_CASE("NetworkSession: presses while waiting are carried to the next tick") {
  NetworkSession session(FieldSide::Left, 1);
  session.add_local_input({});        // Scheduled for tick 1
  session.add_local_input(hit());     // Too late for tick 1: carried
  session.advance();                  // Tick 0 is idle and known
  CHECK(session.current_tick() == 1);
  session.add_local_input({});        // Scheduled for tick 2, with the carried hit

  const InputMessage message = message_of(session);
  REQUIRE(message.inputs.size() == 2);  // Ticks 1 and 2 (tick 0 is known by both)
  CHECK(message.first_tick == 1);
  CHECK_FALSE(message.inputs[0].player.power_hit);
  CHECK(message.inputs[1].player.power_hit);
}

TEST_CASE("NetworkSession: the window shrinks once the other machine acknowledges") {
  constexpr std::uint8_t delay = 2;
  NetworkSession host(FieldSide::Left, delay);
  NetworkSession guest(FieldSide::Right, delay);
  host.add_local_input(hit());

  // Before any acknowledgement, the window holds every input after the idle ones
  InputMessage message = message_of(host);
  CHECK(message.first_tick == delay);
  CHECK(message.inputs.size() == 1);
  CHECK(message.received == delay);

  // The guest receives it and acknowledges
  REQUIRE(guest.receive_message(host.make_message()));
  CHECK(message_of(guest).received == delay + 1);
  REQUIRE(host.receive_message(guest.make_message()));
  message = message_of(host);
  CHECK(message.first_tick == delay + 1);
  CHECK(message.inputs.empty());

  // An old message with a smaller acknowledgement doesn't move it back
  REQUIRE(host.receive_message(encode_input({.received = 0, .first_tick = 0, .inputs = {}})));
  CHECK(message_of(host).first_tick == delay + 1);
}

namespace {

/** One machine: its session, its own copy of the game, and what it simulated */
struct Machine {
  NetworkSession session;
  Physics physics;
  Rng input_rng;
  Rng speed_rng;
  std::vector<TickInput> applied;
  std::vector<Physics> states;

  Machine(const FieldSide side, const std::uint8_t delay, const std::uint32_t seed, const std::uint32_t input_seed) :
    session(side, delay), physics(seed), input_rng(input_seed), speed_rng(input_seed + 1)
  {
    physics.init_round(FieldSide::Left);
  }

  /** A frame of the game loop: read the local input, simulate the tick if possible, send a message */
  void frame(const std::uint64_t now, FakeLink& outgoing, const int skip_percent) {
    // A slower machine sometimes misses frames
    if (speed_rng.rand_int() % 100 < skip_percent) {
      return;
    }
    session.add_local_input(random_side_input(input_rng));
    if (session.ready()) {
      const TickInput tick = session.current_input();
      if (physics.update(tick.left, tick.right)) {
        physics.init_round(physics.ball().x() < ground_h_width ? FieldSide::Right : FieldSide::Left);
      }
      applied.push_back(tick);
      states.emplace_back(physics);
      session.advance();
    }
    outgoing.send(now, session.make_message());
  }

  void receive(const std::uint64_t now, FakeLink& incoming) {
    for (const auto& datagram : incoming.deliver(now)) {
      REQUIRE(session.receive_message(datagram));
    }
  }
};

} // namespace

TEST_CASE("NetworkSession: two machines stay in sync over a bad network") {
  constexpr std::uint32_t seed = 2024;
  constexpr std::size_t ticks = 3000;
  std::uint8_t delay {0};
  SUBCASE("no input delay") { delay = 0; }
  SUBCASE("input delay 2") { delay = 2; }
  CAPTURE(delay);
  Machine host(FieldSide::Left, delay, seed, 1);
  Machine guest(FieldSide::Right, delay, seed, 2);
  FakeLink to_guest(10);
  FakeLink to_host(11);

  std::uint64_t now = 0;
  while ((host.applied.size() < ticks || guest.applied.size() < ticks) && now < 100 * ticks) {
    host.frame(now, to_guest, 0);
    guest.frame(now, to_host, 25);
    ++now;
    host.receive(now, to_host);
    guest.receive(now, to_guest);
  }
  REQUIRE(host.applied.size() >= ticks);
  REQUIRE(guest.applied.size() >= ticks);

  int power_hits = 0;
  for (std::size_t tick = 0; tick < ticks; ++tick) {
    CAPTURE(tick);
    const TickInput& h = host.applied[tick];
    const TickInput& g = guest.applied[tick];
    REQUIRE(h.left == g.left);
    REQUIRE(h.right == g.right);
    REQUIRE(h.pause_toggle == g.pause_toggle);
    REQUIRE(host.states[tick] == guest.states[tick]);
    power_hits += h.left.power_hit + h.right.power_hit;
  }
  // The inputs really came from both machines
  CHECK(power_hits > 500);
}

TEST_CASE("NetworkSession: with prediction, ticks run ahead of the remote input, up to max_prediction") {
  constexpr std::uint8_t max_prediction = 3;
  NetworkSession session(FieldSide::Left, 0, max_prediction);
  for (std::uint32_t tick = 0; tick < max_prediction; ++tick) {
    session.add_local_input(hit());
    REQUIRE(session.ready());
    // Nothing received yet: the remote player is predicted idle
    const TickInput input = session.current_input();
    CHECK(input.left == input::power_hit());
    CHECK(input.right == input::idle());
    session.advance();
  }
  session.add_local_input({});
  CHECK_FALSE(session.ready());
  CHECK(session.current_tick() == max_prediction);
  CHECK(session.predicted_ticks() == max_prediction);
  CHECK(session.confirmed_ticks() == 0);
  CHECK_FALSE(session.take_misprediction());
}

TEST_CASE("NetworkSession: the prediction keeps the last directions, without presses") {
  NetworkSession host(FieldSide::Left, 0, 4);
  NetworkSession guest(FieldSide::Right, 0);
  const SideInput guest_input {.player = input::power_hit(DirX::Left, DirY::Up), .pause_toggle = true};
  guest.add_local_input(guest_input);
  REQUIRE(host.receive_message(guest.make_message()));

  host.add_local_input({});
  REQUIRE(host.ready());
  // Tick 0: the real input
  TickInput input = host.current_input();
  CHECK(input.right == guest_input.player);
  CHECK(input.pause_toggle);
  host.advance();
  // Tick 1: predicted, same directions without the presses
  host.add_local_input({});
  REQUIRE(host.ready());
  input = host.current_input();
  CHECK(input.right == PlayerInput {.direction_x = DirX::Left, .direction_y = DirY::Up, .power_hit = false});
  CHECK_FALSE(input.pause_toggle);
  CHECK(host.confirmed_ticks() == 1);
}

namespace {

/** A host that predicts, and a guest (lockstep) whose inputs are chosen by the test */
struct PredictionSetup {
  NetworkSession host {FieldSide::Left, 0, 8};
  NetworkSession guest {FieldSide::Right, 0};

  /** The host runs `count` ticks ahead with idle local inputs (and predictions) */
  void host_runs(const std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i) {
      host.add_local_input({});
      REQUIRE(host.ready());
      static_cast<void>(host.current_input());
      host.advance();
    }
  }

  /** The guest schedules these inputs (for its next ticks) and sends them all to the host */
  void guest_sends(const std::vector<SideInput>& inputs) {
    for (const SideInput& input : inputs) {
      guest.add_local_input(input);
      REQUIRE(host.receive_message(host_ack_message()));
      guest.advance();
    }
    REQUIRE(host.receive_message(guest.make_message()));
  }

private:
  /** Let the guest advance in lockstep: it gets the host's inputs */
  std::vector<std::uint8_t> host_ack_message() {
    REQUIRE(guest.receive_message(host.make_message()));
    return guest.make_message();
  }
};

const SideInput idle_side {};
const SideInput move_right {.player = input::move(DirX::Right), .pause_toggle = false};

} // namespace

TEST_CASE("NetworkSession: right predictions need no rollback") {
  PredictionSetup setup;
  setup.host_runs(4);
  REQUIRE(setup.host.predicted_ticks() == 4);
  // The guest was idle: the predictions were right
  setup.guest_sends({idle_side, idle_side, idle_side});
  CHECK_FALSE(setup.host.take_misprediction());
  CHECK(setup.host.predicted_ticks() == 1);
  CHECK(setup.host.confirmed_ticks() == 3);
}

TEST_CASE("NetworkSession: a wrong prediction reports the earliest wrong tick") {
  PredictionSetup setup;
  setup.host_runs(5);

  SUBCASE("all the real inputs arrive") {
    setup.guest_sends({idle_side, move_right, idle_side, hit(), idle_side});
    CHECK(setup.host.take_misprediction() == 1u);
    CHECK_FALSE(setup.host.take_misprediction());  // Taken
    CHECK(setup.host.predicted_ticks() == 0);
    // Simulating again uses the real inputs
    CHECK(setup.host.input(1).right == move_right.player);
    CHECK(setup.host.input(3).right == input::power_hit());
  }

  SUBCASE("only some arrive: the later ticks are predicted again from the new ones") {
    setup.guest_sends({idle_side, move_right});
    REQUIRE(setup.host.take_misprediction() == 1u);
    CHECK(setup.host.predicted_ticks() == 3);
    // Simulate ticks 1 to 4 again: ticks 2 to 4 are now predicted to keep moving right
    CHECK(setup.host.input(1).right == move_right.player);
    for (std::uint32_t tick = 2; tick < 5; ++tick) {
      CHECK(setup.host.input(tick).right == move_right.player);
    }
    // The guest kept moving right: the new predictions were right
    setup.guest_sends({move_right, move_right});
    CHECK_FALSE(setup.host.take_misprediction());
    // But then it stopped
    setup.guest_sends({idle_side});
    CHECK(setup.host.take_misprediction() == 4u);
  }
}

namespace {

/**
 * One machine with rollback: it predicts the remote input, keeps a snapshot after each tick,
 * and simulates again from the earliest wrong prediction
 */
struct RollbackMachine {
  NetworkSession session;
  Physics start;
  Physics physics;
  Rng input_rng;
  Rng speed_rng;
  std::uint8_t max_prediction;
  std::vector<Physics> after;      // Snapshot after each simulated tick
  std::vector<TickInput> applied;  // Last input used for each tick
  int rollbacks {0};
  int resimulated_ticks {0};

  RollbackMachine(const FieldSide side, const std::uint8_t delay, const std::uint8_t max_prediction,
                  const std::uint32_t seed, const std::uint32_t input_seed) :
    session(side, delay, max_prediction), start(seed), physics(seed), input_rng(input_seed),
    speed_rng(input_seed + 1), max_prediction(max_prediction)
  {
    start.init_round(FieldSide::Left);
    physics = start;
  }

  void simulate(const std::uint32_t tick) {
    const TickInput input = session.input(tick);
    if (physics.update(input.left, input.right)) {
      physics.init_round(physics.ball().x() < ground_h_width ? FieldSide::Right : FieldSide::Left);
    }
    after.resize(tick);
    applied.resize(tick);
    after.push_back(physics);
    applied.push_back(input);
  }

  void frame(const std::uint64_t now, FakeLink& outgoing, const int skip_percent) {
    if (speed_rng.rand_int() % 100 < skip_percent) {
      return;
    }
    // Roll back to the earliest wrong prediction and simulate again up to now
    if (const auto wrong = session.take_misprediction()) {
      ++rollbacks;
      // A rollback never goes further back than the prediction window
      REQUIRE(session.current_tick() - *wrong <= max_prediction);
      physics = (*wrong == 0) ? start : after[*wrong - 1];
      for (std::uint32_t tick = *wrong; tick < session.current_tick(); ++tick) {
        simulate(tick);
        ++resimulated_ticks;
      }
    }
    session.add_local_input(random_side_input(input_rng));
    if (session.ready()) {
      simulate(session.current_tick());
      session.advance();
    }
    outgoing.send(now, session.make_message());
  }

  void receive(const std::uint64_t now, FakeLink& incoming) {
    for (const auto& datagram : incoming.deliver(now)) {
      REQUIRE(session.receive_message(datagram));
    }
  }
};

} // namespace

TEST_CASE("NetworkSession: two machines with rollback end in the same game over a bad network") {
  constexpr std::uint32_t seed = 4242;
  constexpr std::uint32_t ticks = 3000;
  std::uint8_t delay {0};
  SUBCASE("no input delay") { delay = 0; }
  SUBCASE("input delay 2") { delay = 2; }
  CAPTURE(delay);
  constexpr std::uint8_t max_prediction = 8;
  RollbackMachine host(FieldSide::Left, delay, max_prediction, seed, 1);
  RollbackMachine guest(FieldSide::Right, delay, max_prediction, seed, 2);
  FakeLink to_guest(20);
  FakeLink to_host(21);

  std::uint64_t now = 0;
  while ((host.session.confirmed_ticks() < ticks || guest.session.confirmed_ticks() < ticks ||
          host.session.current_tick() < ticks || guest.session.current_tick() < ticks) &&
         now < 100 * ticks) {
    host.frame(now, to_guest, 0);
    guest.frame(now, to_host, 25);
    ++now;
    host.receive(now, to_host);
    guest.receive(now, to_guest);
  }
  // Take the last corrections
  host.frame(now, to_guest, 0);
  guest.frame(now, to_host, 0);
  REQUIRE(host.session.current_tick() >= ticks);
  REQUIRE(guest.session.current_tick() >= ticks);

  // The confirmed ticks are identical on both machines, and equal to a game played with the real inputs
  Physics reference = host.start;
  for (std::uint32_t tick = 0; tick < ticks; ++tick) {
    CAPTURE(tick);
    const TickInput& input = host.applied[tick];
    REQUIRE(input.left == guest.applied[tick].left);
    REQUIRE(input.right == guest.applied[tick].right);
    REQUIRE(input.pause_toggle == guest.applied[tick].pause_toggle);
    if (reference.update(input.left, input.right)) {
      reference.init_round(reference.ball().x() < ground_h_width ? FieldSide::Right : FieldSide::Left);
    }
    REQUIRE(host.after[tick] == reference);
    REQUIRE(guest.after[tick] == reference);
  }
  // The predictions were really used, and often wrong (the random inputs change every tick).
  // The host runs ahead and predicts. The guest misses frames, so it's behind and rarely needs to.
  CHECK(host.rollbacks > 100);
  CHECK(host.resimulated_ticks > host.rollbacks);
}

TEST_CASE("NetworkSession: state checks are compared whichever machine has them first") {
  constexpr std::uint32_t interval = NetworkSession::check_interval_ticks;
  NetworkSession local(FieldSide::Left, 0);
  // A message of the other machine with its check
  const auto remote_message = [](const StateCheck& check) {
    return encode_input({.received = 0, .first_tick = 0, .inputs = {}, .check = check});
  };

  // Ours first, then theirs
  local.add_state_check({.ticks = interval, .hash = 1});
  CHECK(local.receive_message(remote_message({.ticks = interval, .hash = 1})));
  CHECK(local.matched_checks() == 1);
  // The same check again (it's in every message until the next one): not counted twice
  CHECK(local.receive_message(remote_message({.ticks = interval, .hash = 1})));
  CHECK(local.matched_checks() == 1);

  // Theirs first (we're behind), then ours
  CHECK(local.receive_message(remote_message({.ticks = 3 * interval, .hash = 3})));
  local.add_state_check({.ticks = 2 * interval, .hash = 2});
  CHECK(local.matched_checks() == 1);
  local.add_state_check({.ticks = 3 * interval, .hash = 3});
  CHECK(local.matched_checks() == 2);
  // Our check is sent
  const auto message = decode_input(local.make_message());
  REQUIRE(message);
  CHECK(message->check == StateCheck {.ticks = 3 * interval, .hash = 3});
  CHECK_FALSE(local.state_mismatch());

  // A different hash: the first one is reported
  local.add_state_check({.ticks = 4 * interval, .hash = 4});
  local.add_state_check({.ticks = 5 * interval, .hash = 5});
  CHECK(local.receive_message(remote_message({.ticks = 4 * interval, .hash = 40})));
  CHECK(local.receive_message(remote_message({.ticks = 5 * interval, .hash = 50})));
  CHECK(local.state_mismatch() == 4 * interval);
}

TEST_CASE("NetworkSession: messages of another match are ignored") {
  NetworkSession host(FieldSide::Left, 0, 0, 3);
  NetworkSession old_guest(FieldSide::Right, 0, 0, 2);
  NetworkSession guest(FieldSide::Right, 0, 0, 3);
  host.add_local_input({});
  old_guest.add_local_input(hit());
  guest.add_local_input({});

  // A late message of the previous match: valid, but not taken
  CHECK(host.receive_message(old_guest.make_message()));
  CHECK_FALSE(host.heard_from_peer());
  CHECK_FALSE(host.ready());

  // A message of this match
  CHECK(host.receive_message(guest.make_message()));
  CHECK(host.heard_from_peer());
  REQUIRE(host.ready());
  CHECK_FALSE(host.current_input().right.power_hit);
}

TEST_CASE("NetworkSession: the host's settings are part of the tick input, on both machines") {
  NetworkSession host(FieldSide::Right, 0);
  NetworkSession guest(FieldSide::Left, 0);
  const MatchSettings settings {.speed = 2, .win_score = 5};
  host.add_local_input({.player = {}, .pause_toggle = false, .settings = settings});
  guest.add_local_input({});
  REQUIRE(host.receive_message(guest.make_message()));
  REQUIRE(guest.receive_message(host.make_message()));
  REQUIRE(host.ready());
  REQUIRE(guest.ready());
  CHECK(host.current_input().settings == settings);
  CHECK(guest.current_input().settings == settings);
}

TEST_CASE("NetworkSession: the prediction keeps the host's last settings") {
  NetworkSession guest(FieldSide::Left, 0, 4);
  NetworkSession host(FieldSide::Right, 0);
  const MatchSettings settings {.speed = 1, .win_score = 10};
  host.add_local_input({.player = {}, .pause_toggle = false, .settings = settings});
  REQUIRE(guest.receive_message(host.make_message()));
  guest.add_local_input({});
  REQUIRE(guest.ready());
  guest.advance();
  // The next tick has no input from the host yet: its settings are predicted the same
  guest.add_local_input({});
  REQUIRE(guest.ready());
  CHECK(guest.current_input().settings == settings);
}
