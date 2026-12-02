#include <pikaball/net/connection.hpp>

#include <algorithm>
#include <random>
#include <utility>

namespace pika::net {

Connection::Connection(UdpTransport transport, const bool is_host, const MatchSetup& setup) :
  transport_(std::move(transport)),
  is_host_(is_host),
  setup_(setup),
  state_(is_host ? ConnectionState::Waiting : ConnectionState::Connecting)
{}

Connection Connection::host(const std::uint16_t port, const MatchSetup& setup) {
  return {UdpTransport::listen(port), true, setup};
}

Connection Connection::join(const std::string& address, const std::uint16_t port) {
  return {UdpTransport::connect(address, port), false, MatchSetup {}};
}

namespace {

/** @return The time in microseconds, as sent in Ping messages (wrapping around every 71 minutes) */
std::uint32_t ping_time(const std::chrono::nanoseconds now) {
  return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

} // namespace

void Connection::update(const std::chrono::nanoseconds now) {
  while (const auto datagram = transport_.receive()) {
    handle_datagram(*datagram, now);
  }

  if (state_ == ConnectionState::Connected && now - last_received_ >= timeout) {
    disconnect(DisconnectReason::TimedOut);
  }

  // The guest asks to join until the host answers
  if (!is_host_ && state_ == ConnectionState::Connecting && (!last_hello_ || now - *last_hello_ >= hello_interval)) {
    transport_.send(encode_message(MessageType::Hello));
    last_hello_ = now;
  }

  // Keep-alive: the game sends its Pings more often (send_ping()), but not while it's busy (a long stall)
  send_ping_after(keep_alive_interval, now);
}

void Connection::send_ping(const std::chrono::nanoseconds now) {
  send_ping_after(ping_interval, now);
}

void Connection::send_ping_after(const std::chrono::nanoseconds interval, const std::chrono::nanoseconds now) {
  if (state_ == ConnectionState::Connected && (!last_ping_ || now - *last_ping_ >= interval)) {
    transport_.send(encode_ping(MessageType::Ping, ping_time(now)));
    last_ping_ = now;
  }
}

std::optional<std::chrono::nanoseconds> Connection::ping() const {
  if (round_trips_.empty()) {
    return std::nullopt;
  }
  std::vector<std::chrono::nanoseconds> sorted(round_trips_.begin(), round_trips_.end());
  const auto middle = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
  std::ranges::nth_element(sorted, middle);
  return *middle;
}

void Connection::send_bye() {
  if (state_ == ConnectionState::Connected) {
    transport_.send(encode_message(MessageType::Bye));
  }
}

void Connection::send(const std::span<const std::uint8_t> datagram) {
  if (state_ == ConnectionState::Connected) {
    transport_.send(datagram);
  }
}

std::vector<std::vector<std::uint8_t>> Connection::take_input_messages() {
  return std::exchange(input_messages_, {});
}

FieldSide Connection::local_side() const {
  if (is_host_) {
    return setup_.host_side;
  }
  return setup_.host_side == FieldSide::Left ? FieldSide::Right : FieldSide::Left;
}

std::string Connection::peer_name() const {
  return transport_.peer() ? transport_.peer()->to_string() : std::string {};
}

void Connection::handle_datagram(const Datagram& datagram, const std::chrono::nanoseconds now) {
  const auto type = decode_type(datagram.data);
  if (!type) {
    return;  // Not ours, or another protocol version
  }

  // A waiting host accepts the first machine that sends a valid Hello as its guest
  if (state_ == ConnectionState::Waiting && *type == MessageType::Hello) {
    transport_.set_peer(datagram.sender);
    setup_.seed = std::random_device{}();  // A new match, a new seed
    peer_ready_.reset();
    round_trips_.clear();
    last_ping_.reset();
    state_ = ConnectionState::Connected;
  }
  // Ignore everyone else
  if (transport_.peer() != datagram.sender) {
    return;
  }
  last_received_ = now;

  switch (*type) {
  case MessageType::Hello:
    if (is_host_) {
      // Answer every Hello: if a Welcome is lost, the guest asks again
      transport_.send(encode_welcome(setup_));
    }
    break;
  case MessageType::Welcome:
    if (!is_host_ && state_ == ConnectionState::Connecting) {
      if (const auto setup = decode_welcome(datagram.data)) {
        setup_ = *setup;
        state_ = ConnectionState::Connected;
      }
    }
    break;
  case MessageType::Bye:
    if (state_ == ConnectionState::Connected) {
      disconnect(DisconnectReason::PeerLeft);
    }
    break;
  case MessageType::Ready:
    if (const auto ready = decode_ready(datagram.data)) {
      peer_ready_ = *ready;
    }
    break;
  case MessageType::Ping:
    // Answer at once: the time until it's read counts in the other machine's round trip
    if (const auto time = decode_ping(datagram.data, MessageType::Ping)) {
      transport_.send(encode_ping(MessageType::Pong, *time));
    }
    break;
  case MessageType::Pong:
    if (const auto time = decode_ping(datagram.data, MessageType::Pong)) {
      // Unsigned subtraction: right also when the clock wrapped around since the Ping
      const std::chrono::microseconds round_trip {ping_time(now) - *time};
      if (round_trip <= timeout) {  // Anything longer is not a Pong of a recent Ping
        round_trips_.push_back(round_trip);
        if (round_trips_.size() > ping_samples) {
          round_trips_.pop_front();
        }
      }
    }
    break;
  case MessageType::Input:
    // Kept for the NetworkSession.
    // They may arrive before the guest gets the Welcome (reordered), so they're also kept while connecting.
    input_messages_.push_back(datagram.data);
    break;
  }
}

void Connection::disconnect(const DisconnectReason reason) {
  disconnect_reason_ = reason;
  input_messages_.clear();
  peer_ready_.reset();
  round_trips_.clear();
  last_ping_.reset();
  if (is_host_) {
    transport_.clear_peer();
    state_ = ConnectionState::Waiting;
  } else {
    state_ = ConnectionState::Disconnected;
  }
}

} // namespace pika::net
