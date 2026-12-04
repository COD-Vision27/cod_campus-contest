#include "judge/config.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

#include <opencv2/core.hpp>

namespace judge {
namespace {

cv::FileNode required(const cv::FileNode& parent, const char* name) {
  const cv::FileNode node = parent[name];
  if (node.empty()) {
    throw std::runtime_error(std::string("missing config field: ") + name);
  }
  return node;
}

std::uint32_t as_u32(const cv::FileNode& node, const char* name) {
  if (!node.isInt() && !node.isReal()) {
    throw std::runtime_error(std::string("invalid unsigned config field: ") + name);
  }
  const double value = static_cast<double>(node);
  if (!std::isfinite(value) || value < 0.0 ||
      value > std::numeric_limits<std::uint32_t>::max() ||
      value != static_cast<double>(static_cast<std::uint64_t>(value))) {
    throw std::runtime_error(std::string("invalid unsigned config field: ") + name);
  }
  return static_cast<std::uint32_t>(value);
}

std::uint32_t read_u32(const cv::FileNode& parent, const char* name) {
  return as_u32(required(parent, name), name);
}

}  // namespace

JudgeConfig load_config(const std::string& path) {
  cv::FileStorage input(path, cv::FileStorage::READ);
  if (!input.isOpened()) throw std::runtime_error("cannot open config file: " + path);

  JudgeConfig config;
  const cv::FileNode competition = required(input.root(), "competition");
  config.frame_rate = static_cast<int>(required(competition, "frame_rate"));
  const cv::FileNode duration_seconds = competition["duration_seconds"];
  if (!duration_seconds.empty()) {
    config.duration_seconds = as_u32(duration_seconds, "competition.duration_seconds");
    if (config.duration_seconds == 0) {
      throw std::runtime_error("competition.duration_seconds must be positive");
    }
  }
  const cv::FileNode duration = required(competition, "state_duration_seconds");
  config.state_min_seconds = static_cast<double>(required(duration, "minimum"));
  config.state_max_seconds = static_cast<double>(required(duration, "maximum"));

  const cv::FileNode board = required(input.root(), "board");
  config.board_controller = static_cast<std::string>(required(board, "controller"));
  const cv::FileNode dynamic_board = board["dynamic_board"];
  if (!dynamic_board.empty()) {
    const auto enabled = as_u32(dynamic_board, "board.dynamic_board");
    if (enabled > 1) throw std::runtime_error("board.dynamic_board must be 0 or 1");
    config.dynamic_board = enabled == 1;
  }
  const cv::FileNode response_delay = board["response_delay_ms"];
  if (!response_delay.empty()) {
    config.board_response_delay_ms = read_u32(board, "response_delay_ms");
  }

  const cv::FileNode uart = required(input.root(), "uart");
  config.uart.protocol_ready = static_cast<int>(required(uart, "protocol_ready")) != 0;
  config.uart.device = static_cast<std::string>(required(uart, "device"));
  config.uart.baud_rate = read_u32(uart, "baud_rate");
  config.uart.data_bits = read_u32(uart, "data_bits");
  config.uart.parity = static_cast<std::string>(required(uart, "parity"));
  config.uart.stop_bits = static_cast<double>(required(uart, "stop_bits"));
  config.uart.flow_control =
      static_cast<std::string>(required(uart, "flow_control"));
  config.uart.write_timeout_ms = read_u32(uart, "write_timeout_ms");
  config.uart.retry_count = read_u32(uart, "retry_count");

  const cv::FileNode protocol = required(uart, "protocol");
  if (static_cast<std::string>(protocol["format"]) != "rgb16x16-v1") {
    throw std::runtime_error("uart.protocol.format must be rgb16x16-v1; update old config.yaml");
  }
  const cv::FileNode panel = required(uart, "panel");
  config.uart.panel.brightness = read_u32(panel, "brightness");
  if (config.uart.panel.brightness == 0 || config.uart.panel.brightness > 255) {
    throw std::runtime_error("uart.panel.brightness must be in 1..255");
  }
  const cv::FileNode positions = required(panel, "positions");
  if (!positions.isSeq() || positions.size() != 4) {
    throw std::runtime_error("uart.panel.positions must contain four [x,y] pairs");
  }
  for (int i = 0; i < 4; ++i) {
    const auto origin = positions[i];
    if (!origin.isSeq() || origin.size() != 2) {
      throw std::runtime_error("uart.panel.positions entries must be [x,y] pairs");
    }
    config.uart.panel.x[i] = as_u32(origin[0], "uart.panel.positions.x");
    config.uart.panel.y[i] = as_u32(origin[1], "uart.panel.positions.y");
    if (!config.uart.panel.fits_quadrant(i)) {
      throw std::runtime_error("5x7 glyph must fit its quadrant at uart.panel.positions[" +
                               std::to_string(i) + "]");
    }
  }

  const cv::FileNode ack = required(uart, "ack");
  const auto ack_required = read_u32(ack, "required");
  if (ack_required > 1) throw std::runtime_error("uart.ack.required must be 0 or 1");
  config.uart.ack_required = ack_required == 1;
  config.uart.ack_timeout_ms = read_u32(ack, "timeout_ms");

  const cv::FileNode door = input["door"];
  if (!door.empty()) {
    const auto enabled = read_u32(door, "enabled");
    if (enabled > 1) throw std::runtime_error("door.enabled must be 0 or 1");
    config.door.enabled = enabled == 1;
    config.door.open_angle_tenths = read_u32(door, "open_angle_tenths");
    config.door.close_angle_tenths = read_u32(door, "close_angle_tenths");
    config.door.hold_ms = read_u32(door, "hold_ms");
    if (config.door.open_angle_tenths > 1800 || config.door.close_angle_tenths > 1800 ||
        config.door.open_angle_tenths == config.door.close_angle_tenths ||
        config.door.hold_ms == 0) {
      throw std::runtime_error("door angles must be distinct and in 0..1800; hold_ms must be positive");
    }
  }

  if (config.frame_rate != 30) {
    throw std::runtime_error("competition.frame_rate must be 30");
  }
  if (!std::isfinite(config.state_min_seconds) ||
      !std::isfinite(config.state_max_seconds) ||
      config.state_min_seconds <= 0.0 ||
      config.state_min_seconds > config.state_max_seconds) {
    throw std::runtime_error("invalid competition.state_duration_seconds range");
  }
  if (config.board_controller != "console" && config.board_controller != "uart") {
    throw std::runtime_error("board.controller must be console or uart");
  }
  if (config.board_response_delay_ms > 10000) {
    throw std::runtime_error("board.response_delay_ms must be between 0 and 10000");
  }
  if (config.uart.protocol_ready &&
      (config.uart.device.empty() || config.uart.baud_rate == 0 ||
       config.uart.data_bits == 0 || config.uart.parity.empty() ||
       config.uart.stop_bits <= 0.0 || config.uart.flow_control.empty() ||
       !config.uart.ack_required || config.uart.ack_timeout_ms == 0 ||
       config.uart.write_timeout_ms == 0)) {
    throw std::runtime_error("UART pixel protocol requires port settings, ack.required: 1 and positive ACK/write timeouts");
  }
  return config;
}

}  // namespace judge
