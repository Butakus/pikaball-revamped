#include <doctest/doctest.h>

#include <pikaball/net/network_session.hpp>
#include <pikaball/net/time_sync.hpp>
#include <pikaball/random.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <vector>

using namespace pika;
using namespace pika::net;

TEST_CASE("TimeSync: machines in time don't slow down") {
  TimeSync sync;
  // Less than a tick apart: the margins differ by 0 or 1
  for (unsigned int i = 0; i < 10 * TimeSync::window_ticks; ++i) {
    CHECK(sync.on_tick(-1, i % 2 == 0 ? 0 : -1) == 0.0);
  }
  CHECK(sync.ticks_ahead() == doctest::Approx(0.25));
}

TEST_CASE("TimeSync: the machine ahead slows down, a little each frame") {
  TimeSync sync;
  // 2 ticks ahead: this machine is short of 2 inputs, the other one has 2 to spare
  for (unsigned int i = 0; i + 1 < TimeSync::window_ticks; ++i) {
    CHECK(sync.on_tick(-2, 2) == 0.0);
  }
  CHECK(sync.on_tick(-2, 2) == 0.0);  // The measurement ends here
  CHECK(sync.ticks_ahead() == doctest::Approx(2.0));

  // It gives back 1.5 ticks (to half a tick ahead), at most max_stretch per frame
  double total = 0.0;
  int frames = 0;
  double stretch = 0.0;
  while ((stretch = sync.on_tick(-2, 2)) > 0.0) {
    CHECK(stretch <= TimeSync::max_stretch + 1e-9);
    total += stretch;
    ++frames;
  }
  CHECK(total == doctest::Approx(2.0 - TimeSync::target_ticks_ahead));
  CHECK(frames == 15);
}

TEST_CASE("TimeSync: far ahead, the frames are stretched more") {
  TimeSync sync;
  for (unsigned int i = 0; i < TimeSync::window_ticks; ++i) {
    CHECK(sync.on_tick(-4, 4) == 0.0);
  }
  CHECK(sync.ticks_ahead() == doctest::Approx(4.0));
  double total = 0.0;
  int frames = 0;
  double stretch = 0.0;
  while ((stretch = sync.on_tick(-4, 4)) > 0.0) {
    CHECK(stretch <= TimeSync::max_stretch_far + 1e-9);
    total += stretch;
    ++frames;
  }
  CHECK(total == doctest::Approx(4.0 - TimeSync::target_ticks_ahead));
  CHECK(frames == 18);
}

TEST_CASE("TimeSync: a stall of the other machine restarts the measurement") {
  TimeSync sync;
  // Most of a window 2 ticks ahead, then the other machine stalls
  for (unsigned int i = 0; i < TimeSync::window_ticks - 4; ++i) {
    CHECK(sync.on_tick(-2, 2) == 0.0);
  }
  for (int i = 0; i < 5; ++i) {
    CHECK(sync.on_tick(-3 - i, std::nullopt) == 0.0);
  }
  // After it, the machines are in time: only these samples count, nothing to correct
  for (unsigned int i = 0; i < 3 * TimeSync::window_ticks; ++i) {
    CHECK(sync.on_tick(0, 0) == 0.0);
  }
  CHECK(sync.ticks_ahead() == doctest::Approx(0.0));
}

TEST_CASE("TimeSync: a correction goes on while the other machine is stalled") {
  TimeSync sync;
  for (unsigned int i = 0; i < TimeSync::window_ticks; ++i) {
    static_cast<void>(sync.on_tick(-2, 2));
  }
  double total = 0.0;
  for (int i = 0; i < 15; ++i) {
    total += sync.on_tick(-2, std::nullopt);
  }
  CHECK(total == doctest::Approx(1.5));
  CHECK(sync.on_tick(-2, std::nullopt) == 0.0);
}

TEST_CASE("TimeSync: the machine behind doesn't do anything") {
  TimeSync sync;
  for (unsigned int i = 0; i < 4 * TimeSync::window_ticks; ++i) {
    CHECK(sync.on_tick(2, -2) == 0.0);
  }
  CHECK(sync.ticks_ahead() == doctest::Approx(-2.0));
}

namespace {

// Times in microseconds
constexpr std::int64_t frame_us = 40000;  // 25 ticks per second

/**
 * A machine of a network game with its own clock, stepping like Game: at each step it schedules its input and
 * sends it, then waits for the other machine's input of the tick, inside the step. With rollback, it predicts it
 * after max_wait_before_predicting. When the tick can't run (lockstep, or too many ticks predicted), it gives up
 * after max_wait_in_step and steps again at once. The next frame starts a frame after the step that ran the tick
 * (the wait is part of the frame), plus the time sync's stretch.
 */
struct TimedMachine {
  constexpr static std::int64_t max_wait_before_predicting {10000};
  constexpr static std::int64_t max_wait_in_step {2000};

  NetworkSession session;
  std::int64_t next_step;
  // Start of the step in progress, waiting for the other machine's input
  std::optional<std::int64_t> step_start;
  // Time each tick ran, how long it waited for the other machine, and whether it was predicted
  std::vector<std::int64_t> tick_times;
  std::vector<std::int64_t> waits;
  std::vector<bool> predicted;
  // Frame time added by the time sync, in frames: in total, and up to each tick
  double slowed_frames {0.0};
  std::vector<double> slowed_by_tick;

  TimedMachine(const FieldSide side, const std::uint8_t delay, const std::uint8_t max_prediction,
               const std::int64_t start) :
    session(side, delay, max_prediction), next_step(start) {}

  /** @return The time of the next step, or of the end of the wait in progress */
  [[nodiscard]] std::int64_t next_event() const {
    if (!step_start) {
      return next_step;
    }
    return *step_start + (session.ready() ? max_wait_before_predicting : max_wait_in_step);
  }

  /** Start a step: schedule the input. @return The message to send. */
  std::vector<std::uint8_t> start_step(const std::int64_t now) {
    step_start = now;
    session.add_local_input({});
    return session.make_message();
  }

  /** Run the tick if it can (the remote input arrived, or it waited enough to predict it), or give up the step */
  void try_finish(const std::int64_t now) {
    const std::int64_t waited = now - *step_start;
    if (session.ready() && (session.has_remote_input() || waited >= max_wait_before_predicting)) {
      session.record_wait(std::chrono::microseconds {waited});
      predicted.push_back(!session.has_remote_input());
      waits.push_back(waited);
      static_cast<void>(session.input(session.current_tick()));
      static_cast<void>(session.take_misprediction());
      session.advance();
      tick_times.push_back(now);
      const auto stretch = std::chrono::duration_cast<std::chrono::microseconds>(
        session.take_frame_stretch(std::chrono::microseconds {frame_us}));
      slowed_frames += static_cast<double>(stretch.count()) / frame_us;
      slowed_by_tick.push_back(slowed_frames);
      next_step = *step_start + frame_us + stretch.count();
      step_start.reset();
    } else if (!session.ready() && waited >= max_wait_in_step) {
      // Give up: the next step starts at once
      next_step = now;
      step_start.reset();
    }
  }

  /** @return The number of ticks predicted from this tick on */
  [[nodiscard]] long predictions_from(const std::size_t tick) const {
    return std::count(predicted.begin() + static_cast<std::ptrdiff_t>(tick), predicted.end(), true);
  }

  /** @return The frames this machine slowed down from this tick on */
  [[nodiscard]] double slowed_from(const std::size_t tick) const { return slowed_frames - slowed_by_tick[tick]; }

  /** @return The longest wait from this tick on */
  [[nodiscard]] std::int64_t max_wait_from(const std::size_t tick) const {
    return *std::max_element(waits.begin() + static_cast<std::ptrdiff_t>(tick), waits.end());
  }
};

/** A datagram on its way */
struct Datagram {
  std::int64_t arrival;
  std::vector<std::uint8_t> data;
};

/** The latency of each datagram (microseconds) */
using Latency = std::function<std::int64_t()>;

/**
 * Run both machines until both ran last_tick ticks, simulating the time of each event.
 * The guest can freeze once, after one of its ticks (a slow frame).
 */
void run(TimedMachine& host, TimedMachine& guest, const Latency& latency, const std::uint32_t last_tick,
         const std::uint32_t guest_freeze_tick = 0, const std::int64_t guest_freeze_us = 0) {
  // Datagrams by arrival time (a variable latency can reorder them)
  std::multimap<std::int64_t, std::vector<std::uint8_t>> to_host;
  std::multimap<std::int64_t, std::vector<std::uint8_t>> to_guest;
  const auto first_arrival = [](const auto& link) {
    return link.empty() ? std::numeric_limits<std::int64_t>::max() : link.begin()->first;
  };
  bool frozen = false;

  while (host.tick_times.size() < last_tick || guest.tick_times.size() < last_tick) {
    // The next event: a datagram arrives, or a machine steps (or ends a wait)
    const std::int64_t times[] = {first_arrival(to_host), first_arrival(to_guest), host.next_event(),
                                  guest.next_event()};
    const auto event = std::min_element(std::begin(times), std::end(times)) - std::begin(times);
    const std::int64_t now = times[event];
    const bool for_host = event == 0 || event == 2;
    TimedMachine& machine = for_host ? host : guest;
    auto& incoming = for_host ? to_host : to_guest;
    auto& outgoing = for_host ? to_guest : to_host;

    if (event < 2) {
      REQUIRE(machine.session.receive_message(incoming.begin()->second));
      incoming.erase(incoming.begin());
      if (machine.step_start) {
        machine.try_finish(now);
      }
    } else if (!machine.step_start) {
      outgoing.emplace(now + latency(), machine.start_step(now));
      machine.try_finish(now);
    } else {
      machine.try_finish(now);
    }

    if (!frozen && guest_freeze_tick > 0 && guest.tick_times.size() == guest_freeze_tick && !guest.step_start) {
      guest.next_step += guest_freeze_us;
      frozen = true;
    }
  }
}

/** @return A fixed latency */
Latency fixed(const std::int64_t latency_us) {
  return [latency_us] { return latency_us; };
}

/** @return How many frames the host is ahead of the guest, at the last tick both ran */
double host_frames_ahead(const TimedMachine& host, const TimedMachine& guest) {
  const std::size_t tick = std::min(host.tick_times.size(), guest.tick_times.size()) - 1;
  return static_cast<double>(guest.tick_times[tick] - host.tick_times[tick]) / frame_us;
}

} // namespace

TEST_CASE("TimeSync: two machines that start apart end up in time") {
  std::uint8_t delay {0};
  std::uint8_t prediction {8};
  double start_frames {3.3};
  std::int64_t latency_us {1000};
  SUBCASE("rollback, LAN") {}
  SUBCASE("rollback, internet latency") { latency_us = 30000; }
  SUBCASE("rollback, the guest ahead") { start_frames = -2.6; }
  SUBCASE("lockstep with input delay") {
    delay = 2;
    prediction = 0;
    start_frames = 1.7;
  }
  CAPTURE(delay);
  CAPTURE(prediction);
  CAPTURE(start_frames);
  CAPTURE(latency_us);

  const auto start = static_cast<std::int64_t>(std::abs(start_frames) * frame_us);
  TimedMachine host(FieldSide::Left, delay, prediction, start_frames > 0 ? 0 : start);
  TimedMachine guest(FieldSide::Right, delay, prediction, start_frames > 0 ? start : 0);
  run(host, guest, fixed(latency_us), 25 * 30);  // 30 seconds

  // Less than a frame apart, and the machine ahead slowed down by about the offset (the other one, hardly at all)
  const double ahead = host_frames_ahead(host, guest);
  CAPTURE(ahead);
  CHECK(std::abs(ahead) < 1.0);
  TimedMachine& was_ahead = start_frames > 0 ? host : guest;
  TimedMachine& was_behind = start_frames > 0 ? guest : host;
  CHECK(was_behind.slowed_frames < 0.1);
  CHECK(was_ahead.slowed_frames > std::abs(start_frames) - 1.5);
  CHECK(was_ahead.slowed_frames < std::abs(start_frames) + 0.5);
  if (prediction > 0 && latency_us < TimedMachine::max_wait_before_predicting) {
    // On a LAN, the inputs arrive within the wait before predicting: nothing is predicted in the last 10 seconds
    const std::size_t last_10s = host.tick_times.size() - 250;
    CHECK(host.predictions_from(last_10s) == 0);
    CHECK(guest.predictions_from(last_10s) == 0);
  }
}

TEST_CASE("TimeSync: fine sync on a LAN, the machine ahead moves to just after the other machine's input") {
  // The host 20 ms ahead (half a frame): it runs each tick before the guest's input exists, and predicts it
  TimedMachine host(FieldSide::Left, 0, 8, 0);
  TimedMachine guest(FieldSide::Right, 0, 8, frame_us / 2);
  run(host, guest, fixed(200), 25 * 30);

  // The host moved about 18 ms later (to a wait of about 2 ms), the guest didn't move
  CHECK(host.slowed_frames * frame_us == doctest::Approx(18200).epsilon(0.05));
  CHECK(guest.slowed_frames == 0.0);
  // In less than a second, nothing is predicted any more, and the host only waits a couple of ms per tick
  CHECK(host.predictions_from(25) == 0);
  CHECK(guest.predictions_from(25) == 0);
  CHECK(host.max_wait_from(25) <= 2200);
  CHECK(guest.max_wait_from(25) == 0);
}

TEST_CASE("TimeSync: fine sync with network jitter doesn't move the machines back and forth") {
  // 0.2 to 6 ms of latency, different for each datagram
  Rng rng {5};
  const Latency jitter = [&rng] { return std::int64_t {200} + rng.rand_int() % 5801; };
  TimedMachine host(FieldSide::Left, 0, 8, 0);
  TimedMachine guest(FieldSide::Right, 0, 8, frame_us / 2);
  run(host, guest, jitter, 25 * 60);

  // Nothing predicted after the first seconds: the jitter is within the wait before predicting
  CHECK(host.predictions_from(100) == 0);
  CHECK(guest.predictions_from(100) == 0);
  // The host moved later once, by about the offset. Then nobody keeps slowing down (that would slow the whole game).
  CHECK(host.slowed_frames < 0.6);
  CHECK(guest.slowed_frames < 0.05);
  CHECK(host.slowed_from(250) + guest.slowed_from(250) < 0.01);
}

TEST_CASE("TimeSync: fine sync with a latency that makes both machines wait, nobody keeps slowing down") {
  // 4 ms each way: whatever the offset, both wait for each other's input
  TimedMachine host(FieldSide::Left, 0, 8, 0);
  TimedMachine guest(FieldSide::Right, 0, 8, frame_us / 2);
  run(host, guest, fixed(4000), 25 * 60);
  CHECK(host.predictions_from(100) == 0);
  CHECK(guest.predictions_from(100) == 0);
  // The host moved later until the guest had to wait too, then nobody moves any more
  CHECK(host.slowed_frames < 0.6);
  CHECK(guest.slowed_frames < 0.05);
  CHECK(host.slowed_from(250) + guest.slowed_from(250) == 0.0);
  CHECK(host.max_wait_from(250) < TimedMachine::max_wait_before_predicting);
  CHECK(guest.max_wait_from(250) < TimedMachine::max_wait_before_predicting);
}

TEST_CASE("TimeSync: after a freeze of one machine, the other one slows down to match it, in a few seconds") {
  // The guest freezes for 300 ms (7.5 frames), about 10 seconds in: the host is ahead from then on.
  // At any point of a measurement: the one in progress is dropped, so it never mixes the offsets before and after.
  for (std::uint32_t freeze_tick = 250; freeze_tick < 250 + TimeSync::window_ticks; freeze_tick += 3) {
    CAPTURE(freeze_tick);
    TimedMachine host(FieldSide::Left, 0, 8, 0);
    TimedMachine guest(FieldSide::Right, 0, 8, frame_us / 5);
    run(host, guest, fixed(1000), 25 * 30, freeze_tick, 300000);
    CHECK(std::abs(host_frames_ahead(host, guest)) < 1.0);
    CHECK(host.slowed_frames > 5.0);
    CHECK(guest.slowed_frames < 0.1);

    // The time from the freeze until they're less than a frame apart for good
    std::size_t in_time_tick = std::min(host.tick_times.size(), guest.tick_times.size());
    while (in_time_tick > freeze_tick &&
           std::abs(guest.tick_times[in_time_tick - 1] - host.tick_times[in_time_tick - 1]) < frame_us) {
      --in_time_tick;
    }
    const double recovery_s =
      static_cast<double>(host.tick_times[in_time_tick] - guest.tick_times[freeze_tick]) / 1e6;
    CAPTURE(recovery_s);
    CHECK(recovery_s < 3.0);
  }
}

TEST_CASE("TimeSync: fine sync, the wait of the last ticks") {
  using std::chrono::milliseconds;
  using std::chrono::nanoseconds;
  TimeSync sync;
  SUBCASE("short waits: nothing to do") {
    for (int i = 0; i < 40; ++i) {
      CHECK(sync.on_wait(milliseconds {i % 3}, 0) == nanoseconds::zero());
    }
  }
  SUBCASE("always waiting 5 ms while the other machine doesn't: 3 ms later, at most 2 ms per frame") {
    nanoseconds total {0};
    nanoseconds wait {milliseconds {5}};
    for (int i = 0; i < 40; ++i) {
      const nanoseconds stretch = sync.on_wait(wait, 0);
      CHECK(stretch <= TimeSync::max_fine_stretch);
      total += stretch;
      wait -= stretch;  // The next ticks start later: the input arrives sooner after them
    }
    CHECK(total == milliseconds {3});
  }
  SUBCASE("one short wait in the window: nothing to do (network jitter)") {
    for (int i = 0; i < 40; ++i) {
      CHECK(sync.on_wait(milliseconds {i % 8 == 0 ? 1 : 6}, 0) == nanoseconds::zero());
    }
  }
  SUBCASE("both machines wait (a high latency): nothing to do") {
    for (int i = 0; i < 40; ++i) {
      CHECK(sync.on_wait(milliseconds {6}, -1) == nanoseconds::zero());
    }
  }
  SUBCASE("the other machine's margin is unknown (stalled): nothing to do") {
    for (int i = 0; i < 40; ++i) {
      CHECK(sync.on_wait(milliseconds {6}, std::nullopt) == nanoseconds::zero());
    }
  }
}
