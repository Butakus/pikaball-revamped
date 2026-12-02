#ifndef PIKA_NET_UDP_TRANSPORT_HPP
#define PIKA_NET_UDP_TRANSPORT_HPP

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pika::net {

/** IPv4 address and UDP port of a machine */
struct PeerAddress {
  std::array<std::uint8_t, 4> ip {};
  std::uint16_t port {0};

  bool operator==(const PeerAddress&) const = default;

  /** @return "a.b.c.d:port", for logging */
  [[nodiscard]] std::string to_string() const;
};

/**
 * Read an address typed by a player: "a.b.c.d" or "a.b.c.d:port" (IPv4 only, no host names).
 * @param text The typed address
 * @param default_port The port when the text has none
 * @return The address, or nothing if the text isn't one (each number 0-255, the port 1-65535)
 */
std::optional<PeerAddress> parse_peer_address(std::string_view text, std::uint16_t default_port);

/**
 * Find this machine's IPv4 address on the local network, to show it to the players (a host listens on all of its
 * addresses). It's the address of the network interface with the default route.
 * Nothing is sent: it asks the system which interface a datagram to a public address would leave from.
 * @return The address, or nothing if there is no network (or only the loopback)
 */
std::optional<std::array<std::uint8_t, 4>> find_local_address();

/** A datagram and the machine that sent it */
struct Datagram {
  std::vector<std::uint8_t> data;
  PeerAddress sender;
};

/**
 * A non-blocking IPv4 UDP socket.
 * The game polls it from the main thread, so no threads are needed.
 * Only wait_for_data() blocks, for a limited time.
 *
 * It sends to a single peer. The guest knows the host's address from the start.
 * The host has no peer until its Connection accepts a guest (set_peer).
 * The transport receives from anyone: choosing which senders to listen to is the Connection's job.
 *
 * Asio errors (e.g. the port is in use, the address can't be resolved) are thrown as std::system_error.
 */
class UdpTransport {
public:
  /**
   * Host side: listen for guests.
   * @param port UDP port to listen on (0 picks any free port, see local_port())
   */
  static UdpTransport listen(std::uint16_t port);

  /**
   * Guest side: talk to the host.
   * @param address IPv4 address or host name of the host
   * @param port UDP port of the host
   */
  static UdpTransport connect(const std::string& address, std::uint16_t port);

  ~UdpTransport();
  UdpTransport(UdpTransport&&) noexcept;
  UdpTransport& operator=(UdpTransport&&) noexcept;
  UdpTransport(const UdpTransport&) = delete;
  UdpTransport& operator=(const UdpTransport&) = delete;

  /** Send a datagram to the peer. Does nothing while there is no peer. */
  void send(std::span<const std::uint8_t> datagram);

  /** @return The next datagram received from any sender, or nothing if none is waiting */
  std::optional<Datagram> receive();

  /**
   * Block until a datagram can be received (from any sender), or until the timeout.
   * Returns at once if one is already waiting. Read it with receive().
   * @return True if a datagram is waiting, false on timeout or error
   */
  bool wait_for_data(std::chrono::nanoseconds timeout);

  void set_peer(const PeerAddress& peer) { peer_ = peer; }
  void clear_peer() { peer_.reset(); }
  [[nodiscard]] const std::optional<PeerAddress>& peer() const { return peer_; }

  [[nodiscard]] std::uint16_t local_port() const;

private:
  // Pimpl, so the Asio headers are only included by udp_transport.cpp
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::optional<PeerAddress> peer_;

  explicit UdpTransport(std::unique_ptr<Impl> impl, std::optional<PeerAddress> peer = std::nullopt);
};

} // namespace pika::net

#endif // PIKA_NET_UDP_TRANSPORT_HPP
