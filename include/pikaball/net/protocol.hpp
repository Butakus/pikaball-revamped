#ifndef PIKA_NET_PROTOCOL_HPP
#define PIKA_NET_PROTOCOL_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <pikaball/input.hpp>
#include <pikaball/physics/physics_common.hpp>

namespace pika::net {

/*
 * Wire format of the network messages. Every datagram starts with a 2-byte header:
 * protocol id and message type. Multi-byte values are little-endian.
 */

/** Peers with a different version cannot play together */
constexpr std::uint8_t protocol_version {1};
/**
 * First byte of every datagram: a fixed pattern in the high 4 bits and the version in the low 4 bits.
 * Discards unrelated traffic and peers with another version.
 */
constexpr std::uint8_t protocol_id {0xB0 | protocol_version};
static_assert(protocol_version <= 0x0F, "The protocol version must fit in 4 bits");

enum class MessageType : std::uint8_t {
  Hello = 1,    // Guest -> host: asks to join (and keeps the connection alive)
  Welcome = 2,  // Host -> guest: accepts and sends the match setup (answers every Hello)
  Bye = 3,      // Either way: leaving the game
  Input = 4,    // Either way: the sender's inputs that the receiver hasn't confirmed yet
  Ready = 5,    // Either way: after a match, the sender wants to play the next one (a rematch)
  Ping = 6,     // Either way: asks for a Pong at once, to measure the round trip time (the ping)
  Pong = 7,     // Either way: the answer to a Ping, with the Ping's time
};

/**
 * Largest input delay (ticks). Each tick of delay is a tick of input lag (40 ms at medium speed):
 * 2 is too laggy to play, so the latency beyond it is left to rollback.
 */
constexpr std::uint8_t max_input_delay {1};
// UDP port of games hosted from the menu (and of a typed address without a port)
constexpr std::uint16_t default_port {7069};  // "pi" in ASCII hex (0x70 0x69)

/** Everything both machines must agree on before the first frame. Chosen by the host. */
struct MatchSetup {
  std::uint32_t seed {0};        // Seed of the physics random numbers
  std::uint8_t input_delay {0};  // Frames between reading a local input and applying it (up to max_input_delay)
  MatchSettings settings {};     // Settings at the start (then they come with the host's inputs)
  FieldSide host_side {FieldSide::Left};  // Where the host plays. The guest plays on the other side.

  bool operator==(const MatchSetup&) const = default;
};

/** A hash of the sender's match after a number of ticks, to check that both machines have the same match */
struct StateCheck {
  // Ticks run (the state after tick `ticks` - 1). All of them confirmed: both real inputs known.
  std::uint32_t ticks {0};
  // Match::state_hash() of that state
  std::uint32_t hash {0};

  bool operator==(const StateCheck&) const = default;
};

/**
 * Input message: a window of consecutive inputs of the sender's player, plus an ack, and the sender's last state
 * check (if any).
 * Layout after the header: u8 match, u32 received, u32 first_tick, u8 count, count x u16 inputs,
 * and optionally u32 check ticks, u32 check hash.
 */
struct InputMessage {
  // Number of the match on this connection (0 for the first one, wrapping around): messages of another match
  // (late ones of the previous match) are ignored
  std::uint8_t match {0};
  // Number of the receiver's inputs the sender holds (all ticks below this one): the ack
  std::uint32_t received {0};
  // Tick of the first input in the window
  std::uint32_t first_tick {0};
  // Inputs for first_tick, first_tick + 1, ...
  std::vector<SideInput> inputs;
  // The sender's newest state check (none before its first one)
  std::optional<StateCheck> check {};

  bool operator==(const InputMessage&) const = default;
};

/**
 * Ready message: after a match, the sender wants to play the next one. Sent again and again until the other
 * machine is in the new match. The host's message sets the seed and settings of the new match (the guest's
 * are ignored). Layout after the header: u8 match, u32 seed, u8 speed, u8 win_score.
 */
struct ReadyMessage {
  // Number of the match to play
  std::uint8_t match {0};
  std::uint32_t seed {0};
  MatchSettings settings {};

  bool operator==(const ReadyMessage&) const = default;
};

/** Most inputs in one message. The window of unacknowledged inputs is cut to this size. */
constexpr std::size_t max_inputs_per_message {64};

/**
 * Pack a SideInput in 16 bits:
 * bits 0-1 x direction, bits 2-3 y direction (0 none, 1 negative, 2 positive), bit 4 power hit, bit 5 pause,
 * bit 6 settings present (the host's inputs), bits 7-8 speed option, bits 9-12 points to win (1-15).
 * Bits 13-15 are reserved (0).
 */
std::uint16_t encode_side_input(const SideInput& input);

/** @return The SideInput, or nothing if the bits are not a valid input */
std::optional<SideInput> decode_side_input(std::uint16_t bits);

/** Build a message that has no content after the header (Hello, Bye) */
std::vector<std::uint8_t> encode_message(MessageType type);

std::vector<std::uint8_t> encode_welcome(const MatchSetup& setup);

/**
 * Check the header of a datagram.
 * @return The message type, or nothing if the datagram is not a valid message of this protocol version
 */
std::optional<MessageType> decode_type(std::span<const std::uint8_t> datagram);

/** @return The match setup, or nothing if the datagram is not a valid Welcome message */
std::optional<MatchSetup> decode_welcome(std::span<const std::uint8_t> datagram);

std::vector<std::uint8_t> encode_ready(const ReadyMessage& message);

/** @return The ready message, or nothing if the datagram is not a valid Ready message */
std::optional<ReadyMessage> decode_ready(std::span<const std::uint8_t> datagram);

/**
 * Ping or Pong message: a time of the machine that sent the Ping (any clock, in microseconds, wrapping around),
 * echoed back by the Pong. Layout after the header: u32 time.
 * @param type MessageType::Ping or MessageType::Pong
 */
std::vector<std::uint8_t> encode_ping(MessageType type, std::uint32_t time_us);

/** @return The time of a Ping or Pong message (of the given type), or nothing if the datagram is not one */
std::optional<std::uint32_t> decode_ping(std::span<const std::uint8_t> datagram, MessageType type);

/** @param message At most max_inputs_per_message inputs */
std::vector<std::uint8_t> encode_input(const InputMessage& message);

/** @return The input message, or nothing if the datagram is not a valid Input message */
std::optional<InputMessage> decode_input(std::span<const std::uint8_t> datagram);

} // namespace pika::net

#endif // PIKA_NET_PROTOCOL_HPP
