#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace judge {

struct UartConfig {
  bool protocol_ready = false;
  std::string device;
  std::uint32_t baud_rate = 0;
  std::uint32_t data_bits = 0;
  std::string parity;
  double stop_bits = 0.0;
  std::string flow_control;
  std::uint32_t write_timeout_ms = 0;
  std::uint32_t retry_count = 0;

  std::string byte_order;
  std::string board_command_hex_template;
  std::string color_red_hex;
  std::string color_blue_hex;
  std::vector<std::string> digit_values_hex;
  // TL, TR, BL, BR; each value contains the three hex bytes X Y SIZE.
  std::vector<std::string> position_values_hex;
  std::string checksum;

  bool ack_required = false;
  std::string ack_success_hex;
  std::uint32_t ack_timeout_ms = 0;
  std::string door_open_command_hex;
  std::string notes;
};

struct JudgeConfig {
  int frame_rate = 30;
  double state_min_seconds = 2.0;
  double state_max_seconds = 3.0;
  std::string board_controller = "console";
  // Time for the physical board to refresh after a successful command write.
  std::uint32_t board_response_delay_ms = 200;
  UartConfig uart;
};

JudgeConfig load_config(const std::string& path);

}  // namespace judge
