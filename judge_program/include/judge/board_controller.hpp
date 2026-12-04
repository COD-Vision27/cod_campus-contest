#pragma once

#include "judge/board_state.hpp"
#include "judge/config.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <random>
#include <string>

namespace judge {

inline constexpr int kPanelPixels = PanelConfig::side * PanelConfig::side;
using NoisePixels = std::array<int, 2>;  // Distinct row-major LED indices.
using PanelPixels = std::array<std::uint8_t, kPanelPixels * 3>;  // Row-major RGB.
using BoardPacket = std::array<std::uint8_t, 8 + kPanelPixels * 3>;
using ServoPacket = std::array<std::uint8_t, 10>;

struct GlyphPlacement {
  int x, y, width, height;
};

struct BoardImage {
  GlyphPlacement glyph;
  NoisePixels noise;
  PanelPixels pixels;
};

// A separate RNG chooses the size per state. Motion uses elapsed frame time,
// so preview and UART take the same integer steps for a given seed.
class BoardMotion {
 public:
  explicit BoardMotion(std::uint32_t seed) : random_(seed ^ 0x243f6a88U) {}
  void next_state();
  GlyphPlacement at(double elapsed_seconds) const;

 private:
  std::mt19937 random_;
  int size_ = 0;
};

class BoardNoise {
 public:
  // Separate generator keeps the seed reproducible without advancing BoardSequence's RNG.
  explicit BoardNoise(std::uint32_t seed) : random_(seed ^ 0x9e3779b9U) {}
  // A moving glyph keeps the same pair at every legal position for its size.
  NoisePixels next(const PanelConfig& panel, const BoardState& state,
                   const BoardMotion* motion = nullptr);

 private:
  std::mt19937 random_;
};

BoardImage render_board(const PanelConfig& panel, const BoardState& state,
                        const NoisePixels& noise,
                        std::optional<GlyphPlacement> placement = std::nullopt);
BoardPacket encode_board_command(const PanelPixels& pixels);
ServoPacket encode_servo_command(std::uint32_t angle_tenths);

class BoardController {
 public:
  virtual ~BoardController() = default;

  // UART returns true only after the board has acknowledged the command.
  virtual bool apply(const BoardState& state, std::uint64_t effective_frame_id,
                     const BoardImage& image) = 0;
};

// Console implementation for software-only runs without a physical board.
class ConsoleBoardController final : public BoardController {
 public:
  explicit ConsoleBoardController(bool verbose = true) : verbose_(verbose) {}

  bool apply(const BoardState& state, std::uint64_t effective_frame_id,
             const BoardImage& image) override;

 private:
  bool verbose_;
};

class UartBoardController final : public BoardController {
 public:
  explicit UartBoardController(const UartConfig& config, bool verbose = true);
  ~UartBoardController() override;

  UartBoardController(const UartBoardController&) = delete;
  UartBoardController& operator=(const UartBoardController&) = delete;

  bool apply(const BoardState& state, std::uint64_t effective_frame_id,
             const BoardImage& image) override;

  bool set_servo_angle(std::uint32_t angle_tenths);

 private:
  bool send_once(const std::uint8_t* frame, std::size_t size);
  std::optional<std::uint64_t> transmit(const std::uint8_t* frame, std::size_t size);
  int fd_ = -1;
  UartConfig config_;
  bool verbose_;
  std::string last_error_;
};

class BoardSequence {
 public:
  BoardSequence(std::uint32_t minimum_frames, std::uint32_t maximum_frames,
                std::uint32_t seed);

  // Updates state when frame_id reaches the next transition. Consecutive
  // states always use different digits so each displayed digit lasts exactly
  // one configured interval. Returns true when a command must be sent.
  bool update(std::uint64_t frame_id);
  const BoardState& current() const { return current_; }
  std::uint64_t next_change_frame() const { return next_change_frame_; }

 private:
  std::mt19937 random_;
  std::uniform_int_distribution<std::uint32_t> duration_distribution_;
  std::uniform_int_distribution<int> color_distribution_{0, 1};
  std::uniform_int_distribution<int> digit_distribution_{0, 9};
  std::uniform_int_distribution<int> position_distribution_{0, 3};
  BoardState current_;
  std::uint64_t next_change_frame_ = 0;
  bool initialized_ = false;
};

}  // namespace judge
