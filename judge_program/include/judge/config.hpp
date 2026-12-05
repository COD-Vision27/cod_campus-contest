#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace judge {

struct PanelConfig {
  static constexpr int side = 16;
  static constexpr int glyph_width = 5;
  static constexpr int glyph_height = 7;
  std::uint32_t brightness = 64;
  // Glyph origins (x, y) in TL, TR, BL, BR order.
  std::array<std::uint32_t, 4> x{1, 9, 1, 9};
  std::array<std::uint32_t, 4> y{0, 0, 8, 8};

  bool fits_quadrant(int position) const {
    const std::uint32_t left = (position % 2) * (side / 2);
    const std::uint32_t top = (position / 2) * (side / 2);
    return x[position] >= left && x[position] <= left + side / 2 - glyph_width &&
           y[position] >= top && y[position] <= top + side / 2 - glyph_height;
  }
};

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

  PanelConfig panel;
  bool ack_required = false;
  std::uint32_t ack_timeout_ms = 0;
};

struct DoorConfig {
  bool enabled = false;
  std::uint32_t open_angle_tenths = 1800;
  std::uint32_t close_angle_tenths = 900;
  std::uint32_t hold_ms = 240000;
};

struct JudgeConfig {
  int frame_rate = 30;
  std::uint32_t duration_seconds = 255;
  double state_min_seconds = 2.0;
  double state_max_seconds = 3.0;
  std::string board_controller = "console";
  bool dynamic_board = false;
  // Time for the physical board to refresh after a successful command write.
  std::uint32_t board_response_delay_ms = 200;
  UartConfig uart;
  DoorConfig door;
};

JudgeConfig load_config(const std::string& path);

}  // namespace judge
