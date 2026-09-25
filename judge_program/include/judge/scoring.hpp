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
  static constexpr std::uint32_t kFramesPerDoorCredit = 900;

  ScoreUpdate record(bool correct);
  bool use_door_credit();

  std::uint64_t points() const { return points_; }
  std::uint64_t door_credits() const { return door_credits_; }
  std::uint64_t consecutive_correct() const { return consecutive_correct_; }

 private:
  std::deque<bool> candidate_window_;
  std::uint32_t candidate_correct_ = 0;
  std::uint64_t recorded_frames_ = 0;
  std::uint64_t points_ = 0;
  std::uint64_t consecutive_correct_ = 0;
  std::uint64_t next_door_threshold_ = kFramesPerDoorCredit;
  std::uint64_t door_credits_ = 0;
};

}  // namespace judge
