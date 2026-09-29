#include "judge/config.hpp"

#include <algorithm>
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

std::uint32_t read_u32(const cv::FileNode& parent, const char* name) {
  const double value = static_cast<double>(required(parent, name));
  if (!std::isfinite(value) || value < 0.0 ||
      value > std::numeric_limits<std::uint32_t>::max() ||
      value != static_cast<double>(static_cast<std::uint64_t>(value))) {
    throw std::runtime_error(std::string("invalid unsigned config field: ") + name);
  }
  return static_cast<std::uint32_t>(value);
}

std::vector<std::string> read_string_sequence(const cv::FileNode& parent,
                                              const char* name) {
  const cv::FileNode node = required(parent, name);
  if (!node.isSeq()) {
    throw std::runtime_error(std::string("config field must be a sequence: ") + name);
  }
  std::vector<std::string> result;
  for (const auto& item : node) result.push_back(static_cast<std::string>(item));
  return result;
}

}  // namespace

JudgeConfig load_config(const std::string& path) {
  cv::FileStorage input(path, cv::FileStorage::READ);
  if (!input.isOpened()) throw std::runtime_error("cannot open config file: " + path);

  JudgeConfig config;
  const cv::FileNode competition = required(input.root(), "competition");
  config.frame_rate = static_cast<int>(required(competition, "frame_rate"));
  const cv::FileNode duration = required(competition, "state_duration_seconds");
  config.state_min_seconds = static_cast<double>(required(duration, "minimum"));
  config.state_max_seconds = static_cast<double>(required(duration, "maximum"));

  const cv::FileNode board = required(input.root(), "board");
  config.board_controller = static_cast<std::string>(required(board, "controller"));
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
  config.uart.byte_order =
      static_cast<std::string>(required(protocol, "byte_order"));
  config.uart.board_command_hex_template =
      static_cast<std::string>(required(protocol, "board_command_hex_template"));
  config.uart.color_red_hex =
      static_cast<std::string>(required(protocol, "color_red_hex"));
  config.uart.color_blue_hex =
      static_cast<std::string>(required(protocol, "color_blue_hex"));
  config.uart.digit_values_hex =
      read_string_sequence(protocol, "digit_values_hex");
  config.uart.position_values_hex =
      read_string_sequence(protocol, "position_values_hex");
  config.uart.checksum =
      static_cast<std::string>(required(protocol, "checksum"));

  const cv::FileNode ack = required(uart, "ack");
  config.uart.ack_required = static_cast<int>(required(ack, "required")) != 0;
  config.uart.ack_success_hex =
      static_cast<std::string>(required(ack, "success_hex"));
  config.uart.ack_timeout_ms = read_u32(ack, "timeout_ms");

  const cv::FileNode door = required(uart, "door");
  config.uart.door_open_command_hex =
      static_cast<std::string>(required(door, "open_command_hex"));
  config.uart.notes = static_cast<std::string>(required(uart, "notes"));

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
  if (config.uart.digit_values_hex.size() != 10) {
    throw std::runtime_error("uart.protocol.digit_values_hex must contain 10 values");
  }
  if (config.uart.position_values_hex.size() != 4) {
    throw std::runtime_error("uart.protocol.position_values_hex must contain 4 values");
  }
  const auto has_empty_value = [](const std::vector<std::string>& values) {
    return std::any_of(values.begin(), values.end(),
                       [](const std::string& value) { return value.empty(); });
  };
  if (config.uart.protocol_ready &&
      (config.uart.device.empty() || config.uart.baud_rate == 0 ||
       config.uart.data_bits == 0 || config.uart.parity.empty() ||
       config.uart.stop_bits <= 0.0 || config.uart.flow_control.empty() ||
       config.uart.byte_order.empty() ||
       config.uart.board_command_hex_template.empty() ||
       config.uart.color_red_hex.empty() || config.uart.color_blue_hex.empty() ||
       has_empty_value(config.uart.digit_values_hex) ||
       has_empty_value(config.uart.position_values_hex) ||
       config.uart.checksum.empty() ||
       (config.uart.ack_required &&
        (config.uart.ack_success_hex.empty() ||
         config.uart.ack_timeout_ms == 0)))) {
    throw std::runtime_error("uart protocol_ready is true but required fields are empty");
  }
  return config;
}

}  // namespace judge
