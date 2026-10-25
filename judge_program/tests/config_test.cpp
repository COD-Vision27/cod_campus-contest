#include "judge/config.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

int main(int argc, char** argv) {
  assert(argc == 2);
  const judge::JudgeConfig default_config = judge::load_config(argv[1]);
  assert(default_config.frame_rate == 30);
  assert(default_config.state_min_seconds == 2.0);
  assert(default_config.state_max_seconds == 3.0);
  assert(default_config.board_controller == "uart");
  assert(default_config.board_response_delay_ms == 200);
  assert(default_config.uart.protocol_ready);
  assert(default_config.uart.device == "/dev/ttyACM0");
  assert(default_config.uart.baud_rate == 115200);
  assert(default_config.uart.ack_required);
  assert(default_config.uart.ack_timeout_ms == 1000);
  assert(default_config.uart.ack_success_hex ==
         "FF 00 00 00 00 00 00 00 00 00 00 00 00 0D");
  assert(default_config.uart.color_red_hex == "00");
  assert(default_config.uart.color_blue_hex == "01");
  assert(default_config.uart.digit_values_hex.size() == 10);
  assert(default_config.uart.position_values_hex.size() == 4);
  assert(default_config.uart.digit_values_hex.front() == "30");
  assert(default_config.uart.digit_values_hex.back() == "39");
  assert(default_config.uart.position_values_hex[0] == "01 00 01");
  assert(default_config.uart.position_values_hex[1] == "09 00 01");
  assert(default_config.uart.position_values_hex[2] == "01 08 01");
  assert(default_config.uart.position_values_hex[3] == "09 08 01");

  const auto path = std::filesystem::temp_directory_path() /
                    ("judge_config_" + std::to_string(getpid()) + ".yaml");
  {
    std::ofstream output(path);
    output << R"yaml(%YAML:1.0
---
competition:
  frame_rate: 30
  state_duration_seconds: { minimum: 2.0, maximum: 3.0 }
board: { controller: "console", response_delay_ms: 0 }
uart:
  protocol_ready: 0
  device: ""
  baud_rate: 0
  data_bits: 0
  parity: ""
  stop_bits: 0.0
  flow_control: ""
  write_timeout_ms: 0
  retry_count: 0
  protocol:
    byte_order: ""
    board_command_hex_template: ""
    color_red_hex: ""
    color_blue_hex: ""
    digit_values_hex: ["", "", "", "", "", "", "", "", "", ""]
    position_values_hex: ["", "", "", ""]
    checksum: ""
  ack: { required: 0, success_hex: "", timeout_ms: 0 }
  door: { open_command_hex: "" }
  notes: "pending"
)yaml";
  }

  const judge::JudgeConfig config = judge::load_config(path.string());
  assert(config.frame_rate == 30);
  assert(config.state_min_seconds == 2.0);
  assert(config.state_max_seconds == 3.0);
  assert(config.board_controller == "console");
  assert(config.board_response_delay_ms == 0);
  assert(!config.uart.protocol_ready);
  assert(config.uart.digit_values_hex.size() == 10);
  assert(config.uart.position_values_hex.size() == 4);
  assert(config.uart.notes == "pending");

  std::filesystem::remove(path);
}
