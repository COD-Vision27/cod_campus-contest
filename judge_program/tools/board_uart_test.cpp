#include "judge/board_controller.hpp"
#include "judge/config.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
volatile std::sig_atomic_t stop_requested = 0;
void request_stop(int) { stop_requested = 1; }

template <typename Packet>
void print_hex(const Packet& packet) {
  for (const auto byte : packet) {
    std::cout << std::hex << std::uppercase << std::setfill('0')
              << std::setw(2) << static_cast<unsigned int>(byte) << ' ';
  }
  std::cout << std::dec << '\n' << std::flush;
}

void wait_for_servo(std::uint32_t interval_ms) {
  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::milliseconds(interval_ms);
  while (!stop_requested && Clock::now() < deadline) {
    std::this_thread::sleep_until(
        std::min(deadline, Clock::now() + std::chrono::milliseconds(25)));
  }
}

int run_servo_cycle(const judge::JudgeConfig& config, std::uint32_t interval_ms,
                    bool dry_run) {
  const auto close = config.door.close_angle_tenths;
  const auto open = config.door.open_angle_tenths;
  if (dry_run) {
    for (const auto angle : {close, open, close}) {
      std::cout << "[servo TX] angle_tenths=" << angle << " hex=";
      print_hex(judge::encode_servo_command(angle));
    }
    std::cout << "DRY RUN complete: no serial data was sent\n";
    return 0;
  }

  std::signal(SIGINT, request_stop);
  std::signal(SIGTERM, request_stop);
  judge::UartBoardController controller(config.uart);
  if (!controller.set_servo_angle(close)) return 1;
  wait_for_servo(interval_ms);
  if (stop_requested) return 130;

  const bool opened = controller.set_servo_angle(open);
  if (opened) wait_for_servo(interval_ms);
  // A lost reply can leave the door open. Send the close command either way.
  const bool closed = controller.set_servo_angle(close);
  if (!opened || !closed) return 1;
  if (stop_requested) return 130;
  std::cout << "PASS: close/open/close commands received status-0 ACKs\n";
  return 0;
}

std::uint32_t number(const std::string& text) {
  if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) {
    throw std::invalid_argument("expected a non-negative integer: " + text);
  }
  std::size_t consumed = 0;
  const auto value = std::stoull(text, &consumed);
  if (consumed != text.size() || value > std::numeric_limits<std::uint32_t>::max()) {
    throw std::invalid_argument("integer out of range: " + text);
  }
  return static_cast<std::uint32_t>(value);
}
}  // namespace

int main(int argc, char** argv) {
  try {
    std::string config_path = "config.yaml";
    std::string device;
    std::uint32_t count = 8;
    std::uint32_t interval_ms = 2500;
    std::optional<std::uint32_t> seed;
    bool dry_run = false;
    bool servo_cycle = false;
    std::optional<bool> dynamic_board_override;
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--help") {
        std::cout << "Usage: board_uart_test [options]\n"
            << "  --config FILE       YAML path (default config.yaml)\n"
            << "  --device PATH       override the YAML serial port\n"
            << "  --count N           digit states to show (default 8, range 1..1000)\n"
            << "  --interval-ms N     hold time per digit or servo position (default 2500)\n"
            << "  --servo-cycle       test one close/open/close cycle with the configured angles\n"
            << "  --dynamic-board     move digits and change size across the full panel\n"
            << "  --fixed-board       display static digits in the four quadrants\n"
            << "  --seed N           reproduce the two flipped pixels per state\n"
            << "  --dry-run           print frames without opening the serial port\n"
            << "Display mode defaults to board.dynamic_board in the YAML configuration.\n";
        return 0;
      }
      if (arg == "--dry-run") {
        dry_run = true;
        continue;
      }
      if (arg == "--servo-cycle") {
        servo_cycle = true;
        continue;
      }
      if (arg == "--dynamic-board" || arg == "--fixed-board") {
        dynamic_board_override = arg == "--dynamic-board";
        continue;
      }
      if (arg != "--config" && arg != "--device" && arg != "--count" &&
          arg != "--interval-ms" && arg != "--seed") {
        throw std::invalid_argument("unknown option: " + arg);
      }
      if (++i >= argc) throw std::invalid_argument("missing value after " + arg);
      if (arg == "--config") config_path = argv[i];
      else if (arg == "--device") device = argv[i];
      else if (arg == "--count") count = number(argv[i]);
      else if (arg == "--seed") seed = number(argv[i]);
      else interval_ms = number(argv[i]);
    }
    if (count == 0 || count > 1000 || interval_ms > 10000) {
      throw std::invalid_argument("count must be 1..1000 and interval-ms must be 0..10000");
    }
    auto config = judge::load_config(config_path);
    if (!device.empty()) config.uart.device = device;
    if (!dry_run && !config.uart.protocol_ready) {
      throw std::runtime_error("hardware test requires uart.protocol_ready: 1; use --dry-run for software testing");
    }
    if (servo_cycle) return run_servo_cycle(config, interval_ms, dry_run);

    const bool dynamic_board = dynamic_board_override.value_or(config.dynamic_board);
    const auto noise_seed = seed ? *seed : std::random_device{}();
    judge::BoardNoise noise(noise_seed);
    judge::BoardMotion motion(noise_seed);
    std::cout << "LED board UART test: device=" << config.uart.device
              << " count=" << count << " interval_ms=" << interval_ms
              << " seed=" << noise_seed
              << " display=" << (dynamic_board ? "dynamic" : "quadrants")
              << " dry_run=" << (dry_run ? "yes" : "no")
              << " (no camera or contestant process is used)\n" << std::flush;
    std::unique_ptr<judge::UartBoardController> controller;
    if (!dry_run) controller = std::make_unique<judge::UartBoardController>(config.uart);
    constexpr int fps = 30;
    const auto tick = std::chrono::nanoseconds(1'000'000'000 / fps);
    const std::uint32_t steps = dynamic_board ? std::max(1U, (interval_ms * fps + 999) / 1000) : 1;
    std::uint64_t frame_id = 0;
    judge::PanelPixels last{};
    for (std::uint32_t i = 0; i < count; ++i) {
      const judge::BoardState state{static_cast<int>((dynamic_board ? i : i / 4) % 2),
                                   static_cast<int>(i % 10),
                                   static_cast<int>(i % 4)};
      if (dynamic_board) motion.next_state();
      const auto flips = noise.next(config.uart.panel, state, dynamic_board ? &motion : nullptr);
      for (std::uint32_t step = 0; step < steps; ++step, ++frame_id) {
        const auto deadline = std::chrono::steady_clock::now() + tick;
        std::optional<judge::GlyphPlacement> glyph;
        if (dynamic_board) glyph = motion.at(static_cast<double>(frame_id) / fps);
        const auto image = judge::render_board(config.uart.panel, state, flips, glyph);
        if (step == 0 || image.pixels != last) {
          if (dry_run || !dynamic_board) {
            const auto frame = judge::encode_board_command(image.pixels);
            std::cout << "[TX " << (i + 1) << '/' << count << "] color=" << state.color
                      << " digit=" << state.digit << " position=" << state.position
                      << " noise_indices=" << flips[0] << ',' << flips[1]
                      << " frame_bytes=" << frame.size()
                      << " glyph=" << image.glyph.x << ',' << image.glyph.y << ','
                      << image.glyph.width << 'x' << image.glyph.height << " hex=";
            print_hex(frame);
          }
          if (controller && !controller->apply(state, frame_id, image)) return 1;
          last = image.pixels;
        }
        if (controller && dynamic_board) std::this_thread::sleep_until(deadline);
      }
      if (dry_run || dynamic_board) continue;
      // Give the last command time to become visible before closing the port.
      const auto hold_ms = i + 1 < count
          ? std::max(interval_ms, config.board_response_delay_ms)
          : config.board_response_delay_ms;
      std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
    }
    std::cout << (dry_run ? "DRY RUN complete: no serial data was sent\n"
                         : "PASS: all commands received status-0 ACKs; the last state remains displayed\n");
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "board UART test failed: " << error.what() << '\n';
    return 1;
  }
}
