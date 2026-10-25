#pragma once

#include "judge/board_state.hpp"
#include "judge/config.hpp"

#include <cstdint>
#include <random>
#include <string>

namespace judge {

// Encode and validate the current 14-byte, fixed-brightness board protocol.
std::vector<unsigned char> encode_board_command(const UartConfig& config,
                                               const BoardState& state);

class BoardController {
 public:
  virtual ~BoardController() = default;

  // UART returns true only after the board has acknowledged the command.
  virtual bool apply(const BoardState& state, std::uint64_t effective_frame_id) = 0;
};

// Console implementation for software-only runs without a physical board.
class ConsoleBoardController final : public BoardController {
 public:
  bool apply(const BoardState& state, std::uint64_t effective_frame_id) override;
};

class UartBoardController final : public BoardController {
 public:
  explicit UartBoardController(const UartConfig& config);
  ~UartBoardController() override;

  UartBoardController(const UartBoardController&) = delete;
  UartBoardController& operator=(const UartBoardController&) = delete;

  bool apply(const BoardState& state, std::uint64_t effective_frame_id) override;

 private:
  bool send_once(const BoardState& state);
  int fd_ = -1;
  UartConfig config_;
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
