#pragma once

#include <cstdint>
#include <deque>

namespace judge {

struct ScoreUpdate {
  bool window_finished = false;
  bool point_awarded = false;
  bool door_credit_awarded = false;
  std::uint64_t window_index = 0;
  std::uint64_t window_start_frame = 0;
  std::uint64_t window_end_frame = 0;
  std::uint32_t window_correct = 0;
  std::uint64_t points = 0;
  std::uint64_t consecutive_correct = 0;
  std::uint64_t door_credits = 0;
};

class Scorer {
 public:
  static constexpr std::uint32_t kFramesPerWindow = 60;
  static constexpr std::uint32_t kCorrectForPoint = 50;
  static constexpr std::uint32_t kFramesPerDoorCredit = 450;
  static constexpr std::uint32_t kDoorErrorAllowance = 20;

  ScoreUpdate record(bool correct);
  bool use_door_credit();

  std::uint64_t points() const { return points_; }
  std::uint64_t correct_frames() const { return correct_frames_; }
  std::uint64_t door_credits_earned() const { return door_credits_earned_; }
  std::uint64_t door_credits_used() const { return door_credits_used_; }
  std::uint64_t door_credits() const { return door_credits_earned_ - door_credits_used_; }
  std::uint64_t consecutive_correct() const { return consecutive_correct_; }

 private:
  struct Window {
    std::uint32_t record(bool correct, std::uint32_t length, std::uint32_t required);
    std::deque<bool> frames;
    std::uint32_t correct_frames = 0;
  };

  Window point_window_;
  Window door_window_;
  std::uint64_t recorded_frames_ = 0;
  std::uint64_t correct_frames_ = 0;
  std::uint64_t points_ = 0;
  std::uint64_t consecutive_correct_ = 0;
  std::uint64_t door_credits_earned_ = 0;
  std::uint64_t door_credits_used_ = 0;
};

}  // namespace judge
