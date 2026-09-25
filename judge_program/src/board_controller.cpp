#include "judge/board_controller.hpp"

#include <array>
#include <algorithm>
#include <cerrno>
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
    if (token.size() != 2) {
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

bool wait_fd(int fd, short events, std::uint32_t timeout_ms) {
  pollfd descriptor{fd, events, 0};
  const int result = poll(&descriptor, 1, static_cast<int>(timeout_ms));
  return result > 0 && (descriptor.revents & events) != 0;
}

}  // namespace

namespace judge {

bool ConsoleBoardController::apply(const BoardState& state,
                                   std::uint64_t effective_frame_id) {
  std::cout << "[board command] mode=console effective_frame=" << effective_frame_id
            << " color=" << state.color << " digit=" << state.digit
            << " position=" << state.position << '\n'
            << std::flush;
  return true;
}

UartBoardController::UartBoardController(const UartConfig& config) : config_(config) {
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
  if (state.color < 0 || state.color > 1 || state.digit < 0 || state.digit > 9 ||
      state.position < 0 || state.position > 3) return false;
  const std::array<std::string, 2> colors = {config_.color_red_hex, config_.color_blue_hex};
  std::string frame_text = config_.board_command_hex_template;
  frame_text = replace_all(frame_text, "{color}", colors[static_cast<std::size_t>(state.color)]);
  frame_text = replace_all(frame_text, "{digit}", config_.digit_values_hex[static_cast<std::size_t>(state.digit)]);
  frame_text = replace_all(frame_text, "{position}", config_.position_values_hex[static_cast<std::size_t>(state.position)]);
  const auto frame = parse_hex(frame_text);
  if (frame.size() != 12) {
    throw std::runtime_error("UART protocol requires a 12-byte command frame");
  }
  std::vector<unsigned char> expected_ack;
  if (config_.ack_required) {
    expected_ack = parse_hex(config_.ack_success_hex);
    if (expected_ack.size() != 12) {
      throw std::runtime_error("UART protocol requires a 12-byte ACK frame");
    }
    tcflush(fd_, TCIFLUSH);
  }
  std::size_t written = 0;
  while (written < frame.size()) {
    if (!wait_fd(fd_, POLLOUT, config_.write_timeout_ms)) return false;
    const ssize_t count = write(fd_, frame.data() + written, frame.size() - written);
    if (count < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      return false;
    }
    if (count == 0) return false;
    written += static_cast<std::size_t>(count);
  }
  if (!config_.ack_required) return true;
  std::vector<unsigned char> response(expected_ack.size());
  std::size_t received = 0;
  while (received < response.size()) {
    if (!wait_fd(fd_, POLLIN, config_.ack_timeout_ms)) return false;
    const ssize_t count = read(fd_, response.data() + received, response.size() - received);
    if (count < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      return false;
    }
    if (count == 0) return false;
    received += static_cast<std::size_t>(count);
  }
  return std::equal(response.begin(), response.end(), expected_ack.begin());
}

bool UartBoardController::apply(const BoardState& state,
                                std::uint64_t effective_frame_id) {
  for (std::uint32_t attempt = 0; attempt <= config_.retry_count; ++attempt) {
    if (send_once(state)) {
      std::cout << "[board command] mode=uart device=" << config_.device
                << " effective_frame=" << effective_frame_id << " color=" << state.color
                << " digit=" << state.digit << " position=" << state.position
                << " ack=" << (config_.ack_required ? "OK" : "disabled")
                << " attempts=" << (attempt + 1) << '\n' << std::flush;
      return true;
    }
  }
  std::cerr << "[board command] mode=uart device=" << config_.device
            << " effective_frame=" << effective_frame_id << " ack=FAILED attempts="
            << (config_.retry_count + 1) << '\n' << std::flush;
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
