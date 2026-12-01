#include <doctest/doctest.h>

#include <pikaball/net/connection.hpp>
#include <pikaball/net/protocol.hpp>
#include <pikaball/net/udp_transport.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using namespace pika::net;
using pika::FieldSide;

TEST_CASE("Protocol: messages round-trip") {
  CHECK(decode_type(encode_message(MessageType::Hello)) == MessageType::Hello);
  CHECK(decode_type(encode_message(MessageType::Bye)) == MessageType::Bye);

  const MatchSetup setup {.seed = 0xDEADBEEF, .input_delay = 1, .settings = {.speed = 2, .win_score = 7}, .host_side = FieldSide::Right};
  const auto welcome = encode_welcome(setup);
  CHECK(decode_type(welcome) == MessageType::Welcome);
  CHECK(decode_welcome(welcome) == setup);
}

TEST_CASE("Protocol: invalid datagrams are rejected") {
  std::vector<std::uint8_t> datagram = encode_welcome(MatchSetup {});

  SUBCASE("unrelated traffic") {
    datagram[0] = 0x50;
    CHECK_FALSE(decode_type(datagram));
  }
  SUBCASE("other protocol version") {
    datagram[0] = (protocol_id & 0xF0) | ((protocol_version + 1) & 0x0F);
    CHECK_FALSE(decode_type(datagram));
  }
  SUBCASE("unknown message type") {
    datagram[1] = 200;
    CHECK_FALSE(decode_type(datagram));
  }
  SUBCASE("truncated") {
    datagram.pop_back();
    CHECK(decode_type(datagram) == MessageType::Welcome);
    CHECK_FALSE(decode_welcome(datagram));
  }
  SUBCASE("too short for a header") {
    datagram.resize(1);
    CHECK_FALSE(decode_type(datagram));
  }
  SUBCASE("invalid host side") {
    datagram.back() = 2;
    CHECK_FALSE(decode_welcome(datagram));
  }
  SUBCASE("invalid settings") {
    datagram[2 + 6] = 0;  // No points to win
    CHECK_FALSE(decode_welcome(datagram));
  }
  SUBCASE("input delay over the limit") {
    datagram[2 + 4] = max_input_delay + 1;
    CHECK_FALSE(decode_welcome(datagram));
  }
  SUBCASE("a Hello is not a Welcome") {
    CHECK_FALSE(decode_welcome(encode_message(MessageType::Hello)));
  }
}

TEST_CASE("Protocol: Ping and Pong messages round-trip") {
  const auto ping = encode_ping(MessageType::Ping, 0xCAFEBABE);
  CHECK(ping.size() == 6);
  CHECK(decode_type(ping) == MessageType::Ping);
  CHECK(decode_ping(ping, MessageType::Ping) == 0xCAFEBABE);
  // A Ping is not a Pong
  CHECK_FALSE(decode_ping(ping, MessageType::Pong));
  CHECK(decode_ping(encode_ping(MessageType::Pong, 7), MessageType::Pong) == 7);
  // Truncated
  CHECK_FALSE(decode_ping(std::span(ping).first(5), MessageType::Ping));
}

namespace {

/**
 * Update the connections in rounds until done() is true (at most 100 rounds).
 * Fake clock: each round advances now_ms by 50 ms. A short sleep lets the loopback datagrams arrive.
 */
template <typename Done>
bool run_until(std::uint64_t& now_ms, const std::vector<Connection*>& connections, Done done) {
  for (int round = 0; round < 100; ++round) {
    for (Connection* connection : connections) {
      connection->update(std::chrono::milliseconds(now_ms));
    }
    if (done()) {
      return true;
    }
    now_ms += 50;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

bool connected(const Connection& connection) {
  return connection.state() == ConnectionState::Connected;
}

} // namespace

TEST_CASE("UdpTransport: wait_for_data blocks until a datagram arrives, or the timeout") {
  using std::chrono::milliseconds;
  using std::chrono::steady_clock;
  UdpTransport receiver = UdpTransport::listen(0);
  UdpTransport sender = UdpTransport::connect("127.0.0.1", receiver.local_port());

  SUBCASE("nothing arrives: it waits for the timeout") {
    const auto start = steady_clock::now();
    CHECK_FALSE(receiver.wait_for_data(milliseconds(20)));
    CHECK(steady_clock::now() - start >= milliseconds(19));
    CHECK_FALSE(receiver.receive());
  }

  SUBCASE("a datagram already waiting: it returns at once") {
    sender.send(encode_message(MessageType::Hello));
    std::this_thread::sleep_for(milliseconds(1));
    const auto start = steady_clock::now();
    CHECK(receiver.wait_for_data(milliseconds(1000)));
    CHECK(steady_clock::now() - start < milliseconds(100));
    CHECK(receiver.receive());
  }

  SUBCASE("a datagram arrives while waiting: it wakes up before the timeout") {
    std::thread later([&sender] {
      std::this_thread::sleep_for(milliseconds(10));
      sender.send(encode_message(MessageType::Hello));
    });
    const auto start = steady_clock::now();
    const bool ready = receiver.wait_for_data(milliseconds(1000));
    const auto waited = steady_clock::now() - start;
    later.join();
    CHECK(ready);
    CHECK(waited < milliseconds(500));
    const auto datagram = receiver.receive();
    REQUIRE(datagram);
    CHECK(decode_type(datagram->data) == MessageType::Hello);
  }

  // It can be used again after a timeout (the cancelled wait doesn't linger)
  CHECK_FALSE(receiver.wait_for_data(milliseconds(1)));
  sender.send(encode_message(MessageType::Bye));
  CHECK(receiver.wait_for_data(milliseconds(1000)));
}

TEST_CASE("parse_peer_address: typed addresses") {
  CHECK(parse_peer_address("192.168.1.10", 7777) == PeerAddress {.ip = {192, 168, 1, 10}, .port = 7777});
  CHECK(parse_peer_address("10.0.0.255:65535", 7777) == PeerAddress {.ip = {10, 0, 0, 255}, .port = 65535});
  CHECK(parse_peer_address("0.0.0.0:1", 7777) == PeerAddress {.ip = {0, 0, 0, 0}, .port = 1});
  for (const char* text : {"", "1.2.3", "1.2.3.4.5", "256.1.1.1", "1..2.3", "1.2.3.4.", ".1.2.3", "1.2.3.4:",
                           "1.2.3.4:0", "1.2.3.4:65536", "1.2.3.4:1:2", "1.2.3.0004", "a.b.c.d", "1.2.3.-4",
                           ":7777", "1.2.3.4:+1"}) {
    CAPTURE(text);
    CHECK_FALSE(parse_peer_address(text, 7777));
  }
}

TEST_CASE("find_local_address: a usable address, or nothing") {
  // Depends on the machine's network: it can only check that the address isn't a placeholder
  const auto ip = find_local_address();
  if (ip) {
    CHECK((*ip)[0] != 0);
    CHECK((*ip)[0] != 127);
    MESSAGE("Local address: " << PeerAddress {.ip = *ip, .port = 0}.to_string());
  }
}

TEST_CASE("Connection: handshake over loopback UDP") {
  const MatchSetup setup {.seed = 12345, .input_delay = 1, .settings = {.speed = 1, .win_score = 15}, .host_side = FieldSide::Right};
  Connection host = Connection::host(0, setup);  // Any free port
  Connection guest = Connection::join("127.0.0.1", host.local_port());
  CHECK(host.is_host());
  CHECK_FALSE(guest.is_host());
  CHECK(host.state() == ConnectionState::Waiting);
  CHECK(guest.state() == ConnectionState::Connecting);

  std::uint64_t now_ms {0};
  REQUIRE(run_until(now_ms, {&guest, &host}, [&] { return connected(host) && connected(guest); }));
  // The guest gets the host's setup, with the seed the host picked for this guest
  CHECK(guest.setup() == host.setup());
  CHECK(guest.setup().input_delay == setup.input_delay);
  CHECK(guest.setup().settings == setup.settings);
  // The host plays where it chose, the guest on the other side
  CHECK(host.local_side() == FieldSide::Right);
  CHECK(guest.local_side() == FieldSide::Left);

  SUBCASE("no ping before the first Pong") {
    Connection other_guest = Connection::join("127.0.0.1", host.local_port());
    CHECK_FALSE(other_guest.ping());
  }

  SUBCASE("the keep-alive Pings hold the connection") {
    // 10 s of rounds, longer than the timeout
    for (int round = 0; round < 200; ++round) {
      guest.update(std::chrono::milliseconds(now_ms));
      host.update(std::chrono::milliseconds(now_ms));
      now_ms += 50;
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    CHECK(connected(host));
    CHECK(connected(guest));
  }

  SUBCASE("both sides measure the ping") {
    // Real time from here (continuing the fake clock): the round trips over loopback are well under a millisecond
    const auto start = std::chrono::steady_clock::now();
    const auto now = [&] {
      return std::chrono::nanoseconds(std::chrono::milliseconds(now_ms)) + (std::chrono::steady_clock::now() - start);
    };
    // The handshake above already measured some round trips with the fake clock (rounds of 50 ms).
    // With real time, and the datagrams read every 0.1 ms (like a game that listens while it sleeps), the real
    // ones replace them in the median: a Ping every 250 ms, so within about 1 s (at most 3 s).
    const auto fast = [](const Connection& connection) {
      return connection.ping() && *connection.ping() < std::chrono::milliseconds(20);
    };
    while (!(fast(host) && fast(guest)) && std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
      guest.send_ping(now());
      host.send_ping(now());
      guest.update(now());
      host.update(now());
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    CHECK(fast(host));
    CHECK(fast(guest));
    MESSAGE("Loopback ping: " << std::chrono::duration<double, std::micro>(*host.ping()).count() << " us");
  }

  SUBCASE("a Ready message from the guest is kept for the host") {
    CHECK_FALSE(host.peer_ready());
    const ReadyMessage ready {.match = 1, .seed = 0, .settings = {.speed = 1, .win_score = 15}};
    guest.send(encode_ready(ready));
    REQUIRE(run_until(now_ms, {&guest, &host}, [&] { return host.peer_ready().has_value(); }));
    CHECK(host.peer_ready() == ready);
  }

  SUBCASE("the guest says Bye, and the host accepts a new guest") {
    guest.send_bye();
    REQUIRE(run_until(now_ms, {&host}, [&] { return host.state() == ConnectionState::Waiting; }));
    CHECK(host.disconnect_reason() == DisconnectReason::PeerLeft);
    CHECK(host.peer_name().empty());

    Connection new_guest = Connection::join("127.0.0.1", host.local_port());
    REQUIRE(run_until(now_ms, {&new_guest, &host}, [&] { return connected(host) && connected(new_guest); }));
    CHECK(new_guest.setup() == host.setup());
    CHECK(host.peer_name() == "127.0.0.1:" + std::to_string(new_guest.local_port()));
  }

  SUBCASE("the host says Bye, and the guest is disconnected") {
    host.send_bye();
    REQUIRE(run_until(now_ms, {&guest}, [&] { return guest.state() == ConnectionState::Disconnected; }));
    CHECK(guest.disconnect_reason() == DisconnectReason::PeerLeft);
  }

  SUBCASE("silence: both sides time out") {
    // Let any datagram still in flight arrive, without advancing the clock
    for (int i = 0; i < 5; ++i) {
      guest.update(std::chrono::milliseconds(now_ms));
      host.update(std::chrono::milliseconds(now_ms));
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    now_ms += 6000;
    host.update(std::chrono::milliseconds(now_ms));
    guest.update(std::chrono::milliseconds(now_ms));
    CHECK(host.state() == ConnectionState::Waiting);
    CHECK(guest.state() == ConnectionState::Disconnected);
    CHECK(host.disconnect_reason() == DisconnectReason::TimedOut);
    CHECK(guest.disconnect_reason() == DisconnectReason::TimedOut);
  }
}

TEST_CASE("Connection: the host only accepts a guest that sends a valid Hello") {
  Connection host = Connection::host(0, MatchSetup {});
  std::uint64_t now_ms {0};

  // A stranger sends garbage and a valid message that is not a Hello
  UdpTransport stranger = UdpTransport::connect("127.0.0.1", host.local_port());
  const std::vector<std::uint8_t> garbage {0x12, 0x34, 0x56};
  stranger.send(garbage);
  stranger.send(encode_message(MessageType::Bye));
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
  host.update(std::chrono::milliseconds(now_ms));
  CHECK(host.state() == ConnectionState::Waiting);

  // The real guest still gets in
  Connection guest = Connection::join("127.0.0.1", host.local_port());
  REQUIRE(run_until(now_ms, {&guest, &host}, [&] { return connected(host) && connected(guest); }));
  const std::string guest_name = "127.0.0.1:" + std::to_string(guest.local_port());
  CHECK(host.peer_name() == guest_name);

  // Another Hello, or a Bye, from someone else doesn't replace or drop the guest
  stranger.send(encode_message(MessageType::Hello));
  stranger.send(encode_message(MessageType::Bye));
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
  host.update(std::chrono::milliseconds(now_ms));
  CHECK(connected(host));
  CHECK(host.peer_name() == guest_name);
}
