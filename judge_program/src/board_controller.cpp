#include "judge/board_controller.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <termios.h>
#include <unistd.h>

namespace {

std::vector<unsigned char> parse_hex(const std::string& text) {
  std::istringstream input(text);
  std::vector<unsigned char> bytes;
  std::string token;
  while (input >> token) {
    if (token.size() != 2 ||
        !std::all_of(token.begin(), token.end(), [](unsigned char ch) {
          return std::isxdigit(ch) != 0;
        })) {
      throw std::runtime_error("UART hex byte must contain 2 digits: " + token);
    }
    unsigned int value = 0;
    std::istringstream parser(token);
    parser >> std::hex >> value;
    if (parser.fail() || value > 0xffU) {
      throw std::runtime_error("invalid UART hex byte: " + token);
    }
    bytes.push_back(static_cast<unsigned char>(value));
  }
  if (bytes.empty()) throw std::runtime_error("UART hex value cannot be empty");
  return bytes;
}

std::string replace_all(std::string value, const std::string& needle,
                        const std::string& replacement) {
  std::size_t offset = 0;
  while ((offset = value.find(needle, offset)) != std::string::npos) {
    value.replace(offset, needle.size(), replacement);
    offset += replacement.size();
  }
  return value;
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

std::vector<unsigned char> encode_board_command(const UartConfig& config,
                                               const BoardState& state) {
  if (state.color < 0 || state.color > 1 || state.digit < 0 || state.digit > 9 ||
      state.position < 0 || state.position > 3 ||
      config.digit_values_hex.size() != 10 || config.position_values_hex.size() != 4) {
    throw std::invalid_argument("invalid board state or UART mapping");
  }
  const auto position = parse_hex(config.position_values_hex[state.position]);
  if (position.size() != 3) {
    throw std::runtime_error("uart.protocol.position_values_hex entries must contain X Y SIZE (3 bytes); legacy panel codes are unsupported");
  }
  std::string frame_text = config.board_command_hex_template;
  frame_text = replace_all(frame_text, "{color}",
      state.color == 0 ? config.color_red_hex : config.color_blue_hex);
  frame_text = replace_all(frame_text, "{digit}", config.digit_values_hex[state.digit]);
  frame_text = replace_all(frame_text, "{position}", config.position_values_hex[state.position]);
  const auto frame = parse_hex(frame_text);
  if (frame.size() != 14) {
    throw std::runtime_error("UART protocol requires a 14-byte command frame (see ../readme.md)");
  }
  if (frame[0] != 0xff || frame[13] != 0x0d || frame[1] != 1 ||
      frame[2] != static_cast<unsigned char>('0' + state.digit) ||
      frame[3] > 15 || frame[4] > 15 || frame[5] < 1 || frame[5] > 4 ||
      frame[6] != state.color || frame[7] != 0) {
    throw std::runtime_error("invalid UART command: check HEAD/EN/ASCII/X/Y/SIZE/COLOR/fixed MODE");
  }
  return frame;
}

bool ConsoleBoardController::apply(const BoardState& state,
                                   std::uint64_t effective_frame_id) {
  std::cout << "[board command] mode=console effective_frame=" << effective_frame_id
            << " color=" << state.color << " digit=" << state.digit
            << " position=" << state.position << '\n'
            << std::flush;
  return true;
}

UartBoardController::UartBoardController(const UartConfig& config) : config_(config) {
  if (!config_.ack_required || config_.ack_timeout_ms == 0 ||
      config_.write_timeout_ms == 0) {
    throw std::runtime_error("current UART protocol requires ack.required: 1 and positive ACK/write timeouts");
  }
  std::vector<unsigned char> expected_ack(14, 0);
  expected_ack.front() = 0xff;
  expected_ack.back() = 0x0d;
  if (parse_hex(config_.ack_success_hex) != expected_ack) {
    throw std::runtime_error("current UART protocol requires the 14-byte status-0 success ACK");
  }
  // Reject obsolete or invalid YAML before opening the port or sending bytes.
  for (int color = 0; color < 2; ++color) {
    for (int digit = 0; digit < 10; ++digit) {
      for (int position = 0; position < 4; ++position) {
        encode_board_command(config_, BoardState{color, digit, position});
      }
    }
  }
  fd_ = open(config_.device.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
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

bool UartBoardController::send_once(const BoardState& state) {
  const auto frame = encode_board_command(config_, state);
  last_error_ = "write timeout or disconnected device";
  const auto write_deadline = Clock::now() +
      std::chrono::milliseconds(config_.write_timeout_ms);
  std::size_t written = 0;
  while (written < frame.size()) {
    if (!wait_fd(fd_, POLLOUT, write_deadline)) return false;
    const ssize_t count = write(fd_, frame.data() + written, frame.size() - written);
    if (count < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      return false;
    }
    if (count == 0) return false;
    written += static_cast<std::size_t>(count);
  }
  // Each command must consume its reply. One overall deadline prevents slow
  // or malformed streams from extending the wait indefinitely.
  last_error_ = "ACK timeout or disconnected device (expected 14-byte reply)";
  const auto ack_deadline = Clock::now() +
      std::chrono::milliseconds(config_.ack_timeout_ms);
  std::vector<unsigned char> response;
  while (wait_fd(fd_, POLLIN, ack_deadline)) {
    unsigned char byte = 0;
    const ssize_t count = read(fd_, &byte, 1);
    if (count < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      return false;
    }
    if (count == 0) return false;
    if (response.empty() && byte != 0xff) continue;
    response.push_back(byte);
    if (response.size() < 14) continue;
    const bool valid = response.front() == 0xff && response.back() == 0x0d &&
        std::all_of(response.begin() + 2, response.end() - 1,
                    [](unsigned char value) { return value == 0; });
    if (valid) {
      if (response[1] != 0) {
        last_error_ = "board rejected command, ACK status=" + std::to_string(response[1]);
        return false;
      }
      last_error_.clear();
      return true;
    }
    // Discard a bad candidate and resynchronize on the next frame header.
    response.erase(response.begin());
    response.erase(response.begin(), std::find(response.begin(), response.end(), 0xff));
  }
  return false;
}

bool UartBoardController::apply(const BoardState& state,
                                std::uint64_t effective_frame_id) {
  for (std::uint64_t attempt = 0; attempt <= config_.retry_count; ++attempt) {
    if (send_once(state)) {
      std::cout << "[board command] mode=uart device=" << config_.device
                << " effective_frame=" << effective_frame_id << " color=" << state.color
                << " digit=" << state.digit << " position=" << state.position
                << " xy_size_hex=\"" << config_.position_values_hex[state.position] << '"'
                << " ack=OK frame_bytes=14"
                << " attempts=" << (attempt + 1) << '\n' << std::flush;
      return true;
    }
  }
  std::cerr << "[board command] mode=uart device=" << config_.device
            << " effective_frame=" << effective_frame_id << " ack=FAILED attempts="
            << (static_cast<std::uint64_t>(config_.retry_count) + 1)
            << " error=" << last_error_ << '\n' << std::flush;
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
