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
  assert(default_config.duration_seconds == 255);
  assert(default_config.state_min_seconds == 2.0);
  assert(default_config.state_max_seconds == 3.0);
  assert(default_config.board_controller == "uart");
  assert(default_config.dynamic_board);
  assert(default_config.board_response_delay_ms == 200);
  assert(default_config.uart.protocol_ready);
  assert(default_config.uart.device == "/dev/ttyACM0");
  assert(default_config.uart.baud_rate == 115200);
  assert(default_config.uart.ack_required);
  assert(default_config.uart.ack_timeout_ms == 1000);
  assert(default_config.uart.panel.brightness == 64);
  assert(default_config.door.enabled);
  assert(default_config.door.open_angle_tenths == 1800);
  assert(default_config.door.close_angle_tenths == 900);
  assert(default_config.door.hold_ms == 15000);
  assert((default_config.uart.panel.x == std::array<std::uint32_t, 4>{1, 9, 1, 9}));
  assert((default_config.uart.panel.y == std::array<std::uint32_t, 4>{0, 0, 8, 8}));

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
    format: "rgb16x16-v1"
  panel:
    brightness: 32
    positions: [[2, 1], [8, 1], [2, 9], [8, 9]]
  ack: { required: 0, timeout_ms: 0 }
)yaml";
  }

  const judge::JudgeConfig config = judge::load_config(path.string());
  assert(config.frame_rate == 30);
  assert(config.duration_seconds == 255);
  assert(config.state_min_seconds == 2.0);
  assert(config.state_max_seconds == 3.0);
  assert(config.board_controller == "console");
  assert(!config.dynamic_board);
  assert(config.board_response_delay_ms == 0);
  assert(!config.uart.protocol_ready);
  assert(!config.door.enabled);
  assert(config.door.open_angle_tenths == 1800);
  assert(config.door.close_angle_tenths == 900);
  assert(config.door.hold_ms == 15000);
  assert(config.uart.panel.brightness == 32);
  assert(config.uart.panel.x[0] == 2);
  assert(config.uart.panel.y[3] == 9);

  std::filesystem::remove(path);
}
