#include <doctest/doctest.h>

#include <pikaball/controller/keyboard_controller.hpp>
#include <pikaball/match.hpp>
#include <pikaball/random.hpp>

#include <cstddef>
#include <optional>
#include <vector>

using namespace pika;

namespace {

/** Random but valid player input */
PlayerInput random_player_input(Rng& rng) {
  return {
    .direction_x = static_cast<DirX>(rng.rand_int() % 3 - 1),
    .direction_y = static_cast<DirY>(rng.rand_int() % 3 - 1),
    .power_hit = rng.rand_int() % 4 == 0,
  };
}

/** Random inputs for a whole game, with an occasional pause toggle */
std::vector<TickInput> random_ticks(const std::uint32_t seed, const std::size_t count) {
  Rng rng {seed};
  std::vector<TickInput> ticks;
  ticks.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    ticks.push_back({
      .left = random_player_input(rng),
      .right = random_player_input(rng),
      .pause_toggle = rng.rand_int() % 300 == 0,
    });
  }
  return ticks;
}

/** What a tick produced: the frame to draw and the events */
struct TickResult {
  MatchFrame frame;
  MatchEvents events;

  bool operator==(const TickResult&) const = default;
};

/** Advance the match with the given inputs, from first to last (excluded) */
std::vector<TickResult> run(Match& match, const std::vector<TickInput>& ticks, const std::size_t first,
                            const std::size_t last) {
  std::vector<TickResult> results;
  for (std::size_t i = first; i < last; ++i) {
    const MatchEvents events = match.advance(ticks[i]);
    results.push_back({.frame = match.frame(), .events = events});
  }
  return results;
}

constexpr TickInput idle_tick {};

} // namespace


TEST_CASE("Match: a copy is a snapshot, and replaying the same inputs from it gives the same game") {
  constexpr std::size_t total = 4000;
  constexpr std::size_t snapshot_tick = 1500;
  const auto ticks = random_ticks(77, total);

  Match match {1234, 15};
  const auto before = run(match, ticks, 0, snapshot_tick);
  const Match snapshot = match;
  const auto after = run(match, ticks, snapshot_tick, total);
  // The game was played: points were scored
  REQUIRE(match.score_left() + match.score_right() > 0);

  // Advancing the original didn't change the copy
  CHECK(snapshot != match);
  // Restore the snapshot and replay the same inputs
  Match restored = snapshot;
  const auto replayed = run(restored, ticks, snapshot_tick, total);
  CHECK(replayed == after);
  CHECK(restored == match);
  // The state hash follows the state
  CHECK(restored.state_hash() == match.state_hash());
  CHECK(snapshot.state_hash() != match.state_hash());

  // The whole game from the start gives the same result too
  Match again {1234, 15};
  const auto full = run(again, ticks, 0, total);
  CHECK(std::vector(full.begin(), full.begin() + snapshot_tick) == before);
  CHECK(again == match);
}

TEST_CASE("Match: the tick's player inputs play like keyboard controllers") {
  constexpr std::size_t total = 3000;
  const auto ticks = random_ticks(21, total);
  Match with_tick {5, 15};
  Match with_controllers {5, 15};
  KeyboardController left {FieldSide::Left};
  KeyboardController right {FieldSide::Right};
  for (const TickInput& tick : ticks) {
    left.on_local_input(tick.left);
    right.on_local_input(tick.right);
    REQUIRE(with_tick.advance(tick) == with_controllers.advance(tick, left, right));
  }
  REQUIRE(with_tick.score_left() + with_tick.score_right() > 0);
  CHECK(with_tick == with_controllers);
}

TEST_CASE("Match: a different input changes the game") {
  constexpr std::size_t total = 2000;
  auto ticks = random_ticks(5, total);
  for (TickInput& tick : ticks) {
    tick.pause_toggle = false;
  }
  Match match {99, 15};
  run(match, ticks, 0, total);

  // The left player walks the other way for a while
  for (std::size_t i = 500; i < 700; ++i) {
    ticks[i].left.direction_x = (ticks[i].left.direction_x == DirX::Left) ? DirX::Right : DirX::Left;
  }
  Match other {99, 15};
  run(other, ticks, 0, total);
  CHECK(other != match);
  CHECK(other.state_hash() != match.state_hash());
}

TEST_CASE("Match: the state hash changes with every part of the state") {
  const Match start {1234, 15};
  // The same game from the start gives the same hash; a different seed (random numbers) a different one
  CHECK(Match {1234, 15}.state_hash() == start.state_hash());
  CHECK(Match {1235, 15}.state_hash() != start.state_hash());
  // The settings
  CHECK(Match {1234, 14}.state_hash() != start.state_hash());
  // The pause
  Match paused = start;
  paused.advance(TickInput {.pause_toggle = true});
  CHECK(paused.paused());
  Match unpaused = start;
  unpaused.advance(TickInput {});
  Match paused_twice = start;
  paused_twice.advance(TickInput {.pause_toggle = true});
  paused_twice.advance(TickInput {.pause_toggle = true});
  CHECK(paused.state_hash() != start.state_hash());
  // Every tick changes something (the frame counter, the physics)
  CHECK(unpaused.state_hash() != start.state_hash());
  CHECK(paused_twice.state_hash() != paused.state_hash());
}

TEST_CASE("Match: the round flow") {
  Match match {42, 15};

  // The new game: the frames count up, nothing moves
  const Match start = match;
  for (unsigned int frame = 0; frame < Match::new_game_frames; ++frame) {
    match.advance(idle_tick);
    CHECK(match.frame().state == VolleyGameState::NewGame);
    CHECK(match.frame().frame_counter == frame);
    CHECK(match.frame().physics == start.physics());
  }
  // The first round starts
  CHECK(match.state() == VolleyGameState::PlayRound);
  match.advance(idle_tick);
  CHECK(match.frame().state == VolleyGameState::PlayRound);

  // Play until the ball touches the ground
  const auto ticks = random_ticks(3, 5000);
  std::size_t i = 0;
  while (match.state() == VolleyGameState::PlayRound && i < ticks.size()) {
    TickInput tick = ticks[i++];
    tick.pause_toggle = false;
    match.advance(tick);
  }
  REQUIRE(match.state() == VolleyGameState::EndRound);
  // The frame shows the point: the new score, the first frame of the end of the round
  CHECK(match.score_left() + match.score_right() == 1);
  CHECK(match.frame().state == VolleyGameState::EndRound);
  CHECK(match.frame().frame_counter == 0);
  CHECK(match.frame().score_left == match.score_left());
  const FieldSide serve = match.score_left() == 1 ? FieldSide::Left : FieldSide::Right;

  // Slow motion for the next frames, then the round ends
  for (unsigned int frame = 1; frame < Match::end_round_frames; ++frame) {
    CHECK(match.slow_motion() == (frame <= Match::slow_motion_frames));
    match.advance(idle_tick);
    CHECK(match.frame().state == VolleyGameState::EndRound);
    CHECK(match.frame().frame_counter == frame);
  }
  // The next round: the ball is on the side of the player who won the point
  CHECK(match.state() == VolleyGameState::StartRound);
  CHECK_FALSE(match.slow_motion());
  CHECK(match.physics().ball().x() == (serve == FieldSide::Left ? 56 : ground_width - 56));
  for (unsigned int frame = 0; frame < Match::start_round_frames; ++frame) {
    match.advance(idle_tick);
    CHECK(match.frame().state == VolleyGameState::StartRound);
  }
  CHECK(match.state() == VolleyGameState::PlayRound);
}

TEST_CASE("Match: the end of the game") {
  Match match {7, 1};  // The first point wins
  const auto ticks = random_ticks(11, 5000);
  std::optional<std::size_t> game_over_tick;
  for (std::size_t i = 0; i < ticks.size() && !game_over_tick; ++i) {
    TickInput tick = ticks[i];
    tick.pause_toggle = false;
    if (match.advance(tick).game_over) {
      game_over_tick = i;
    }
  }
  REQUIRE(game_over_tick);
  CHECK(match.state() == VolleyGameState::GameEnd);
  CHECK(match.score_left() + match.score_right() == 1);
  CHECK(match.frame().state == VolleyGameState::GameEnd);
  CHECK(match.frame().frame_counter == 0);

  // The tick of the last point is the first frame of the animation
  SUBCASE("the animation ends by itself") {
    unsigned int ticks_after {1};
    while (!match.advance(idle_tick).finished) {
      ++ticks_after;
      REQUIRE(ticks_after <= Match::game_end_frames);
    }
    CHECK(ticks_after == Match::game_end_frames);
  }

  SUBCASE("a power hit skips it, but not in the first frames") {
    TickInput hit {};
    hit.right.power_hit = true;
    for (unsigned int ticks_after = 1; ticks_after < Match::game_end_skip_frames; ++ticks_after) {
      REQUIRE_FALSE(match.advance(hit).finished);
    }
    CHECK(match.advance(hit).finished);
  }
}

TEST_CASE("Match: the pause freezes the game") {
  Match match {8, 15};
  const auto ticks = random_ticks(9, 300);
  for (TickInput tick : ticks) {
    tick.pause_toggle = false;
    match.advance(tick);
  }

  TickInput toggle {};
  toggle.pause_toggle = true;
  match.advance(toggle);
  REQUIRE(match.paused());
  const Match paused = match;
  // Nothing changes while paused, whatever the players press
  for (TickInput tick : ticks) {
    tick.pause_toggle = false;
    const MatchEvents events = match.advance(tick);
    CHECK(events == MatchEvents {});
  }
  CHECK(match == paused);

  match.advance(toggle);
  CHECK_FALSE(match.paused());
  CHECK(match.frame_counter() != paused.frame_counter());
}

TEST_CASE("Match: new settings come with the tick input, also while paused") {
  Match match {7, MatchSettings {.speed = 1, .win_score = 15}};
  CHECK(match.settings() == MatchSettings {.speed = 1, .win_score = 15});

  TickInput pause {};
  pause.pause_toggle = true;
  match.advance(pause);
  REQUIRE(match.paused());

  // The host changes them in the options menu, while paused
  TickInput change {};
  change.settings = MatchSettings {.speed = 2, .win_score = 1};
  match.advance(change);
  CHECK(match.settings() == MatchSettings {.speed = 2, .win_score = 1});
  // A tick without settings keeps them
  match.advance(idle_tick);
  CHECK(match.settings().win_score == 1);

  // Now the first point wins
  match.advance(pause);
  const auto ticks = random_ticks(11, 5000);
  bool game_over = false;
  for (std::size_t i = 0; i < ticks.size() && !game_over; ++i) {
    TickInput tick = ticks[i];
    tick.pause_toggle = false;
    game_over = match.advance(tick).game_over;
  }
  CHECK(game_over);
  CHECK(match.score_left() + match.score_right() == 1);
}
