#include <pikaball/net/protocol.hpp>

#include <utility>

namespace pika::net {

namespace {

constexpr std::size_t header_size {2};
constexpr std::size_t welcome_size {header_size + 4 + 4};
constexpr std::size_t input_header_size {header_size + 1 + 4 + 4 + 1};
constexpr std::size_t check_size {4 + 4};
constexpr std::size_t ping_size {header_size + 4};
constexpr std::size_t ready_size {header_size + 1 + 4 + 1 + 1};

std::vector<std::uint8_t> make_header(const MessageType type) {
  return {protocol_id, std::to_underlying(type)};
}

void write_u32(std::vector<std::uint8_t>& out, const std::uint32_t value) {
  for (int byte = 0; byte < 4; ++byte) {
    out.push_back(static_cast<std::uint8_t>(value >> (8 * byte)));
  }
}

void write_u16(std::vector<std::uint8_t>& out, const std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
}

std::uint32_t read_u32(const std::span<const std::uint8_t> in, const std::size_t offset) {
  std::uint32_t value {0};
  for (int byte = 0; byte < 4; ++byte) {
    value |= static_cast<std::uint32_t>(in[offset + byte]) << (8 * byte);
  }
  return value;
}

std::uint16_t read_u16(const std::span<const std::uint8_t> in, const std::size_t offset) {
  return static_cast<std::uint16_t>(in[offset] | (in[offset + 1] << 8));
}

/** Direction as 2 bits: 0 none, 1 negative (left / up), 2 positive (right / down) */
template <typename Dir>
std::uint16_t encode_direction(const Dir direction) {
  switch (std::to_underlying(direction)) {
  case -1: return 1;
  case 1: return 2;
  default: return 0;
  }
}

template <typename Dir>
std::optional<Dir> decode_direction(const std::uint16_t bits) {
  switch (bits) {
  case 0: return static_cast<Dir>(0);
  case 1: return static_cast<Dir>(-1);
  case 2: return static_cast<Dir>(1);
  default: return std::nullopt;
  }
}

constexpr std::uint16_t power_hit_bit {1u << 4};
constexpr std::uint16_t pause_bit {1u << 5};
constexpr std::uint16_t settings_bit {1u << 6};
constexpr unsigned int speed_shift {7};
constexpr std::uint16_t speed_mask {0x3};
constexpr unsigned int win_score_shift {9};
constexpr std::uint16_t win_score_mask {0xF};
constexpr std::uint16_t reserved_bits {0xE000};

/** @return True if the settings fit in the input bits */
bool valid_settings(const MatchSettings& settings) {
  return settings.speed <= speed_mask && settings.win_score >= 1 && settings.win_score <= win_score_mask;
}

} // namespace

std::vector<std::uint8_t> encode_message(const MessageType type) {
  return make_header(type);
}

std::vector<std::uint8_t> encode_welcome(const MatchSetup& setup) {
  std::vector<std::uint8_t> out = make_header(MessageType::Welcome);
  write_u32(out, setup.seed);
  out.push_back(setup.input_delay);
  out.push_back(setup.settings.speed);
  out.push_back(setup.settings.win_score);
  out.push_back(setup.host_side == FieldSide::Left ? 0 : 1);
  return out;
}

std::uint16_t encode_side_input(const SideInput& input) {
  std::uint16_t bits = encode_direction(input.player.direction_x);
  bits |= static_cast<std::uint16_t>(encode_direction(input.player.direction_y) << 2);
  if (input.player.power_hit) {
    bits |= power_hit_bit;
  }
  if (input.pause_toggle) {
    bits |= pause_bit;
  }
  if (input.settings && valid_settings(*input.settings)) {
    bits |= settings_bit;
    bits |= static_cast<std::uint16_t>(input.settings->speed << speed_shift);
    bits |= static_cast<std::uint16_t>(input.settings->win_score << win_score_shift);
  }
  return bits;
}

std::optional<SideInput> decode_side_input(const std::uint16_t bits) {
  const auto direction_x = decode_direction<DirX>(bits & 0x3u);
  const auto direction_y = decode_direction<DirY>((bits >> 2) & 0x3u);
  if (!direction_x || !direction_y || (bits & reserved_bits) != 0) {
    return std::nullopt;
  }
  std::optional<MatchSettings> settings;
  if ((bits & settings_bit) != 0) {
    settings = MatchSettings {
      .speed = static_cast<std::uint8_t>((bits >> speed_shift) & speed_mask),
      .win_score = static_cast<std::uint8_t>((bits >> win_score_shift) & win_score_mask),
    };
    if (!valid_settings(*settings)) {
      return std::nullopt;
    }
  } else if ((bits >> speed_shift) != 0) {
    return std::nullopt;  // Settings bits without the settings
  }
  return SideInput {
    .player = {
      .direction_x = *direction_x,
      .direction_y = *direction_y,
      .power_hit = (bits & power_hit_bit) != 0,
    },
    .pause_toggle = (bits & pause_bit) != 0,
    .settings = settings,
  };
}

std::optional<MessageType> decode_type(const std::span<const std::uint8_t> datagram) {
  if (datagram.size() < header_size || datagram[0] != protocol_id) {
    return std::nullopt;
  }
  switch (const auto type = static_cast<MessageType>(datagram[1])) {
    case MessageType::Hello:
    case MessageType::Welcome:
    case MessageType::Bye:
    case MessageType::Input:
    case MessageType::Ready:
    case MessageType::Ping:
    case MessageType::Pong:
      return type;
  }
  return std::nullopt;
}

std::optional<MatchSetup> decode_welcome(const std::span<const std::uint8_t> datagram) {
  if (decode_type(datagram) != MessageType::Welcome || datagram.size() != welcome_size) {
    return std::nullopt;
  }
  const std::uint8_t input_delay = datagram[header_size + 4];
  const std::uint8_t host_side = datagram[header_size + 7];
  if (host_side > 1 || input_delay > max_input_delay) {
    return std::nullopt;
  }
  const MatchSetup setup {
    .seed = read_u32(datagram, header_size),
    .input_delay = input_delay,
    .settings = {.speed = datagram[header_size + 5], .win_score = datagram[header_size + 6]},
    .host_side = host_side == 0 ? FieldSide::Left : FieldSide::Right,
  };
  if (!valid_settings(setup.settings)) {
    return std::nullopt;
  }
  return setup;
}

std::vector<std::uint8_t> encode_input(const InputMessage& message) {
  std::vector<std::uint8_t> out = make_header(MessageType::Input);
  out.reserve(input_header_size + 2 * message.inputs.size() + check_size);
  out.push_back(message.match);
  write_u32(out, message.received);
  write_u32(out, message.first_tick);
  out.push_back(static_cast<std::uint8_t>(message.inputs.size()));
  for (const SideInput& input : message.inputs) {
    write_u16(out, encode_side_input(input));
  }
  if (message.check) {
    write_u32(out, message.check->ticks);
    write_u32(out, message.check->hash);
  }
  return out;
}

std::optional<InputMessage> decode_input(const std::span<const std::uint8_t> datagram) {
  if (decode_type(datagram) != MessageType::Input || datagram.size() < input_header_size) {
    return std::nullopt;
  }
  const std::size_t count = datagram[input_header_size - 1];
  const std::size_t inputs_end = input_header_size + 2 * count;
  if (count > max_inputs_per_message ||
      (datagram.size() != inputs_end && datagram.size() != inputs_end + check_size)) {
    return std::nullopt;
  }
  InputMessage message {
    .match = datagram[header_size],
    .received = read_u32(datagram, header_size + 1),
    .first_tick = read_u32(datagram, header_size + 5),
    .inputs = {},
  };
  message.inputs.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const auto input = decode_side_input(read_u16(datagram, input_header_size + 2 * i));
    if (!input) {
      return std::nullopt;
    }
    message.inputs.push_back(*input);
  }
  if (datagram.size() == inputs_end + check_size) {
    message.check = StateCheck {
      .ticks = read_u32(datagram, inputs_end),
      .hash = read_u32(datagram, inputs_end + 4),
    };
  }
  return message;
}

std::vector<std::uint8_t> encode_ping(const MessageType type, const std::uint32_t time_us) {
  std::vector<std::uint8_t> out = make_header(type);
  write_u32(out, time_us);
  return out;
}

std::optional<std::uint32_t> decode_ping(const std::span<const std::uint8_t> datagram, const MessageType type) {
  if (decode_type(datagram) != type || datagram.size() != ping_size) {
    return std::nullopt;
  }
  return read_u32(datagram, header_size);
}

std::vector<std::uint8_t> encode_ready(const ReadyMessage& message) {
  std::vector<std::uint8_t> out = make_header(MessageType::Ready);
  out.push_back(message.match);
  write_u32(out, message.seed);
  out.push_back(message.settings.speed);
  out.push_back(message.settings.win_score);
  return out;
}

std::optional<ReadyMessage> decode_ready(const std::span<const std::uint8_t> datagram) {
  if (decode_type(datagram) != MessageType::Ready || datagram.size() != ready_size) {
    return std::nullopt;
  }
  const ReadyMessage message {
    .match = datagram[header_size],
    .seed = read_u32(datagram, header_size + 1),
    .settings = {.speed = datagram[header_size + 5], .win_score = datagram[header_size + 6]},
  };
  if (!valid_settings(message.settings)) {
    return std::nullopt;
  }
  return message;
}

} // namespace pika::net
