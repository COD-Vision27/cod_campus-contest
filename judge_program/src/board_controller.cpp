#include "judge/board_controller.hpp"

#include <algorithm>
#include <bitset>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <stdexcept>
#include <termios.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr std::uint8_t kSof0 = 0xaa;
constexpr std::uint8_t kSof1 = 0x55;
constexpr std::uint8_t kTail = 0x0d;
constexpr std::uint8_t kPixels = 0x01;
constexpr std::uint8_t kServo = 0x02;
constexpr std::uint8_t kReply = 0x80;
constexpr int kPayloadOffset = 5;
constexpr int kReplyBytes = 9;
constexpr int kGlyphSizes[][2] = {{5, 7}, {6, 8}, {8, 11}, {10, 14}};
constexpr double kTau = 6.283185307179586477;

// FONT_5X7 digits from serial_move_test.py; bit 4 is the leftmost LED.
constexpr std::uint8_t kDigits[10][judge::PanelConfig::glyph_height] = {
    {0x1f, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1f},
    {0x00, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00},
    {0x1f, 0x01, 0x01, 0x1f, 0x10, 0x10, 0x1f},
    {0x1f, 0x01, 0x01, 0x1f, 0x01, 0x01, 0x1f},
    {0x00, 0x11, 0x11, 0x1f, 0x01, 0x01, 0x00},
    {0x1f, 0x10, 0x10, 0x1f, 0x01, 0x01, 0x1f},
    {0x1f, 0x10, 0x10, 0x1f, 0x11, 0x11, 0x1f},
    {0x1f, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00},
    {0x1f, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x1f},
    {0x1f, 0x11, 0x11, 0x1f, 0x01, 0x01, 0x1f},
};

using GlyphMask = std::bitset<judge::kPanelPixels>;

GlyphMask glyph_mask(int digit, const judge::GlyphPlacement& glyph) {
  const auto [x, y, width, height] = glyph;
  constexpr int side = judge::PanelConfig::side;
  if (width <= 0 || height <= 0 || width > side || height > side ||
      x < 0 || y < 0 || x > side - width || y > side - height) {
    throw std::invalid_argument("glyph must fit inside the LED panel");
  }
  GlyphMask mask;
  for (int row = 0; row < height; ++row) {
    // Sample at LED centers, matching the reference script's glyph_src_index().
    const int src_row = (2 * row + 1) * judge::PanelConfig::glyph_height / (2 * height);
    for (int col = 0; col < width; ++col) {
      const int src_col = (2 * col + 1) * judge::PanelConfig::glyph_width / (2 * width);
      if (kDigits[digit][src_row] & (0x10 >> src_col)) {
        mask.set((y + row) * side + x + col);
      }
    }
  }
  return mask;
}

judge::GlyphPlacement quadrant_glyph(const judge::PanelConfig& panel, int position) {
  if (position < 0 || position > 3 || !panel.fits_quadrant(position)) {
    throw std::invalid_argument("invalid quadrant glyph origin");
  }
  return {static_cast<int>(panel.x[position]), static_cast<int>(panel.y[position]),
          judge::PanelConfig::glyph_width, judge::PanelConfig::glyph_height};
}

template <typename Function>
void for_each_origin(int width, int height, Function visit) {
  for (int y = 0; y <= judge::PanelConfig::side - height; ++y) {
    for (int x = 0; x <= judge::PanelConfig::side - width; ++x) {
      visit(judge::GlyphPlacement{x, y, width, height});
    }
  }
}

const auto& clean_glyphs() {
  static const auto masks = [] {
    std::array<std::vector<GlyphMask>, 10> result;
    for (int digit = 0; digit < 10; ++digit) {
      for (const auto& [width, height] : kGlyphSizes) {
        for_each_origin(width, height, [&](auto glyph) {
          result[digit].push_back(glyph_mask(digit, glyph));
        });
      }
    }
    return result;
  }();
  return masks;
}

std::uint16_t crc16(const std::uint8_t* data, std::size_t size) {
  std::uint16_t crc = 0xffff;
  for (std::size_t i = 0; i < size; ++i) {
    crc ^= static_cast<std::uint16_t>(data[i]) << 8;
    for (int bit = 0; bit < 8; ++bit) {
      crc = static_cast<std::uint16_t>((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
  }
  return crc;
}

template <std::size_t Size>
std::array<std::uint8_t, Size + 8> encode_frame(
    std::uint8_t type, const std::array<std::uint8_t, Size>& payload) {
  std::array<std::uint8_t, Size + 8> frame{kSof0, kSof1, Size & 0xff, Size >> 8, type};
  std::copy(payload.begin(), payload.end(), frame.begin() + kPayloadOffset);
  const auto crc = crc16(frame.data() + 2, 3 + Size);
  frame[frame.size() - 3] = static_cast<std::uint8_t>(crc);
  frame[frame.size() - 2] = static_cast<std::uint8_t>(crc >> 8);
  frame.back() = kTail;
  return frame;
}

speed_t baud_constant(std::uint32_t baud) {
  switch (baud) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
    default: throw std::runtime_error("unsupported UART baud rate: " + std::to_string(baud));
  }
}

void configure_port(int fd, const judge::UartConfig& config) {
  termios settings{};
  if (tcgetattr(fd, &settings) != 0) {
    throw std::runtime_error("tcgetattr failed: " + std::string(std::strerror(errno)));
  }
  cfmakeraw(&settings);
  settings.c_iflag &= ~(IXON | IXOFF | IXANY);
  const speed_t baud = baud_constant(config.baud_rate);
  cfsetispeed(&settings, baud);
  cfsetospeed(&settings, baud);
  settings.c_cflag |= CLOCAL | CREAD;
  settings.c_cflag &= ~(CRTSCTS | CSIZE | PARENB | PARODD | CSTOPB);
  if (config.data_bits == 5) settings.c_cflag |= CS5;
  else if (config.data_bits == 6) settings.c_cflag |= CS6;
  else if (config.data_bits == 7) settings.c_cflag |= CS7;
  else if (config.data_bits == 8) settings.c_cflag |= CS8;
  else throw std::runtime_error("UART data_bits must be 5, 6, 7 or 8");
  if (config.parity == "even") settings.c_cflag |= PARENB;
  else if (config.parity == "odd") settings.c_cflag |= PARENB | PARODD;
  else if (config.parity != "none") throw std::runtime_error("UART parity must be none, even or odd");
  if (config.stop_bits == 2.0) settings.c_cflag |= CSTOPB;
  else if (config.stop_bits != 1.0) throw std::runtime_error("UART stop_bits must be 1 or 2");
  if (config.flow_control == "hardware") settings.c_cflag |= CRTSCTS;
  else if (config.flow_control == "software") settings.c_iflag |= IXON | IXOFF;
  else if (config.flow_control != "none") throw std::runtime_error("UART flow_control must be none, software or hardware");
  settings.c_cc[VMIN] = 0;
  settings.c_cc[VTIME] = 0;
  if (tcsetattr(fd, TCSANOW, &settings) != 0) {
    throw std::runtime_error("tcsetattr failed: " + std::string(std::strerror(errno)));
  }
}

using Clock = std::chrono::steady_clock;

bool wait_fd(int fd, short events, Clock::time_point deadline) {
  while (Clock::now() < deadline) {
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - Clock::now()).count();
    pollfd descriptor{fd, events, 0};
    const int result = poll(&descriptor, 1,
        static_cast<int>(std::min<long long>(remaining + 1, INT_MAX)));
    if (result < 0 && errno == EINTR) continue;
    return result > 0 && (descriptor.revents & events) != 0;
  }
  return false;
}

}  // namespace

namespace judge {

void BoardMotion::next_state() {
  size_ = std::uniform_int_distribution<int>(0, std::size(kGlyphSizes) - 1)(random_);
}

GlyphPlacement BoardMotion::at(double elapsed_seconds) const {
  const auto [width, height] = kGlyphSizes[size_];
  const double ax = (PanelConfig::side - width) / 2.0;
  const double ay = (PanelConfig::side - height) / 2.0;
  return {static_cast<int>(std::lround(ax * (1 + std::sin(kTau * elapsed_seconds / 6.0)))),
          static_cast<int>(std::lround(ay * (1 + std::sin(kTau * elapsed_seconds / 8.0 + 1.3)))),
          width, height};
}

NoisePixels BoardNoise::next(const PanelConfig& panel, const BoardState& state,
                            const BoardMotion* motion) {
  if (state.digit < 0 || state.digit > 9) throw std::invalid_argument("invalid digit");
  const auto& clean_by_digit = clean_glyphs();
  std::array<GlyphMask, kPanelPixels> forbidden_pairs{};
  const auto forbid_collisions = [&](const GlyphPlacement& placement) {
    const auto clean = glyph_mask(state.digit, placement);
    for (int digit = 0; digit < 10; ++digit) {
      if (digit == state.digit) continue;
      for (const auto& other : clean_by_digit[digit]) {
        const auto difference = clean ^ other;
        // Two distinct flips can produce this glyph only at distance two.
        if (difference.count() != 2) continue;
        int first = -1;
        for (int led = 0; led < kPanelPixels; ++led) {
          if (!difference[led]) continue;
          if (first < 0) {
            first = led;
          } else {
            forbidden_pairs[first].set(led);
            break;
          }
        }
      }
    }
  };
  if (motion) {
    const auto size = motion->at(0);
    for_each_origin(size.width, size.height, forbid_collisions);
  } else {
    forbid_collisions(quadrant_glyph(panel, state.position));
  }

  constexpr int pair_count = kPanelPixels * (kPanelPixels - 1) / 2;
  int allowed = pair_count;
  for (const auto& row : forbidden_pairs) allowed -= static_cast<int>(row.count());
  if (allowed == 0) throw std::runtime_error("no safe two-pixel noise pair");
  int choice = std::uniform_int_distribution<int>(0, allowed - 1)(random_);
  for (int first = 0; first < kPanelPixels; ++first) {
    const int count = kPanelPixels - first - 1 - static_cast<int>(forbidden_pairs[first].count());
    if (choice >= count) {
      choice -= count;
      continue;
    }
    for (int second = first + 1; second < kPanelPixels; ++second) {
      if (!forbidden_pairs[first][second] && choice-- == 0) return {first, second};
    }
  }
  throw std::logic_error("safe noise pair count mismatch");
}

BoardImage render_board(const PanelConfig& panel, const BoardState& state,
                        const NoisePixels& noise, std::optional<GlyphPlacement> placement) {
  if (state.color < 0 || state.color > 1 || state.digit < 0 || state.digit > 9 ||
      state.position < 0 || state.position > 3) {
    throw std::invalid_argument("invalid board state");
  }
  if (panel.brightness == 0 || panel.brightness > 255) {
    throw std::invalid_argument("invalid panel brightness");
  }
  if (noise[0] == noise[1] || noise[0] < 0 || noise[0] >= kPanelPixels ||
      noise[1] < 0 || noise[1] >= kPanelPixels) {
    throw std::invalid_argument("expected two distinct noise pixels on the panel");
  }
  const auto glyph = placement ? *placement : quadrant_glyph(panel, state.position);
  BoardImage image{glyph, noise, {}};
  const int channel = state.color == 0 ? 0 : 2;  // Wire order is RGB.
  const auto brightness = static_cast<std::uint8_t>(panel.brightness);
  auto mask = glyph_mask(state.digit, glyph);
  for (const int index : noise) mask.flip(index);
  for (int index = 0; index < kPanelPixels; ++index) {
    if (mask[index]) image.pixels[index * 3 + channel] = brightness;
  }
  return image;
}

BoardPacket encode_board_command(const PanelPixels& pixels) {
  return encode_frame(kPixels, pixels);
}

ServoPacket encode_servo_command(std::uint32_t angle_tenths) {
  if (angle_tenths > 1800) throw std::invalid_argument("servo angle must be in 0..1800");
  const std::array<std::uint8_t, 2> payload{static_cast<std::uint8_t>(angle_tenths),
                                          static_cast<std::uint8_t>(angle_tenths >> 8)};
  return encode_frame(kServo, payload);
}

bool ConsoleBoardController::apply(const BoardState& state,
                                   std::uint64_t effective_frame_id,
                                   const BoardImage& image) {
  if (!verbose_) return true;
  std::cout << "[board command] mode=console effective_frame=" << effective_frame_id
            << " color=" << state.color << " digit=" << state.digit
            << " position=" << state.position
            << " glyph=" << image.glyph.x << ',' << image.glyph.y << ','
            << image.glyph.width << 'x' << image.glyph.height
            << " noise_indices=" << image.noise[0] << ',' << image.noise[1] << '\n'
            << std::flush;
  return true;
}

UartBoardController::UartBoardController(const UartConfig& config, bool verbose)
    : config_(config), verbose_(verbose) {
  if (!config_.ack_required || config_.ack_timeout_ms == 0 ||
      config_.write_timeout_ms == 0) {
    throw std::runtime_error("current UART protocol requires ack.required: 1 and positive ACK/write timeouts");
  }
  fd_ = open(config_.device.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd_ < 0) {
    throw std::runtime_error("cannot open UART " + config_.device + ": " +
                             std::strerror(errno));
  }
  try {
    configure_port(fd_, config_);
  } catch (...) {
    close(fd_);
    fd_ = -1;
    throw;
  }
}

UartBoardController::~UartBoardController() {
  if (fd_ >= 0) close(fd_);
}

bool UartBoardController::send_once(const std::uint8_t* frame, std::size_t size) {
  last_error_ = "write timeout or disconnected device";
  const auto write_deadline = Clock::now() +
      std::chrono::milliseconds(config_.write_timeout_ms);
  std::size_t written = 0;
  while (written < size) {
    if (!wait_fd(fd_, POLLOUT, write_deadline)) return false;
    const ssize_t count = write(fd_, frame + written, size - written);
    if (count < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      return false;
    }
    if (count == 0) return false;
    written += static_cast<std::size_t>(count);
  }
  // Each command must consume its reply. One overall deadline prevents slow
  // or malformed streams from extending the wait indefinitely.
  last_error_ = "ACK timeout or disconnected device (expected 9-byte reply)";
  const auto ack_deadline = Clock::now() +
      std::chrono::milliseconds(config_.ack_timeout_ms);
  std::array<std::uint8_t, kReplyBytes> response{};
  std::size_t received = 0;
  while (wait_fd(fd_, POLLIN, ack_deadline)) {
    unsigned char byte = 0;
    const ssize_t count = read(fd_, &byte, 1);
    if (count < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      return false;
    }
    if (count == 0) return false;
    response[received++] = byte;
    if (received < response.size()) continue;
    // Slide by one byte after a bad candidate, preserving any overlapping SOF.
    if (response[0] == kSof0 && response[1] == kSof1) {
      const auto reply_crc = response[6] | (response[7] << 8);
      if (response[2] != 1 || response[3] != 0 || response[4] != kReply ||
          response[8] != kTail || reply_crc != crc16(response.data() + 2, 4)) {
        last_error_ = "ACK timeout after invalid reply (LEN/TYPE/CRC/TAIL)";
      } else if (response[5] != 0) {
        const auto status = response[5];
        last_error_ = "board rejected command, ACK status=" + std::to_string(status);
        if (status == 1) last_error_ += " (unsupported type or length)";
        if (status == 2) last_error_ += " (CRC check failed on board)";
        if (status == 4) last_error_ += " (parameter out of range)";
        return false;
      } else {
        last_error_.clear();
        return true;
      }
    }
    std::move(response.begin() + 1, response.end(), response.begin());
    --received;
  }
  return false;
}

std::optional<std::uint64_t> UartBoardController::transmit(const std::uint8_t* frame,
                                                          std::size_t size) {
  for (std::uint64_t attempt = 1; attempt <= std::uint64_t{config_.retry_count} + 1; ++attempt) {
    if (send_once(frame, size)) return attempt;
  }
  return std::nullopt;
}

bool UartBoardController::apply(const BoardState& state,
                                std::uint64_t effective_frame_id,
                                const BoardImage& image) {
  const auto frame = encode_board_command(image.pixels);
  if (const auto attempts = transmit(frame.data(), frame.size())) {
    if (verbose_) {
      std::cout << "[board command] mode=uart device=" << config_.device
                << " effective_frame=" << effective_frame_id << " color=" << state.color
                << " digit=" << state.digit << " position=" << state.position
                << " noise_indices=" << image.noise[0] << ',' << image.noise[1]
                << " ack=OK frame_bytes=" << frame.size()
                << " attempts=" << *attempts
                << " glyph=" << image.glyph.x << ',' << image.glyph.y << ','
                << image.glyph.width << 'x' << image.glyph.height << '\n' << std::flush;
    }
    return true;
  }
  std::cerr << "[board command] mode=uart device=" << config_.device
            << " effective_frame=" << effective_frame_id << " ack=FAILED attempts="
            << (static_cast<std::uint64_t>(config_.retry_count) + 1)
            << " error=" << last_error_ << '\n' << std::flush;
  return false;
}

bool UartBoardController::set_servo_angle(std::uint32_t angle_tenths) {
  const auto frame = encode_servo_command(angle_tenths);
  if (const auto attempts = transmit(frame.data(), frame.size())) {
    if (verbose_) {
      std::cout << "[servo] angle_tenths=" << angle_tenths << " ack=OK attempts="
                << *attempts << '\n' << std::flush;
    }
    return true;
  }
  std::cerr << "[servo] angle_tenths=" << angle_tenths << " ack=FAILED error="
            << last_error_ << '\n' << std::flush;
  return false;
}

BoardSequence::BoardSequence(std::uint32_t minimum_frames,
                             std::uint32_t maximum_frames, std::uint32_t seed)
    : random_(seed), duration_distribution_(minimum_frames, maximum_frames) {
  if (minimum_frames == 0 || minimum_frames > maximum_frames) {
    throw std::invalid_argument("invalid board state frame range");
  }
}

bool BoardSequence::update(std::uint64_t frame_id) {
  if (initialized_ && frame_id < next_change_frame_) return false;

  BoardState next;
  do {
    next.color = color_distribution_(random_);
    next.digit = digit_distribution_(random_);
    next.position = position_distribution_(random_);
  } while (initialized_ && next.digit == current_.digit);

  current_ = std::move(next);
  initialized_ = true;
  next_change_frame_ = frame_id + duration_distribution_(random_);
  return true;
}

}  // namespace judge
