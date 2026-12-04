#include "judge/scoring.hpp"

namespace judge {

std::uint32_t Scorer::Window::record(bool correct, std::uint32_t length,
                                     std::uint32_t required) {
  frames.push_back(correct);
  if (correct) ++correct_frames;
  if (frames.size() > length) {
    if (frames.front()) --correct_frames;
    frames.pop_front();
  }
  if (frames.size() < length || correct_frames < required) return 0;

  // Only unsuccessful windows can slide. A successful window consumes all
  // its frames so that later awards of the same kind cannot overlap.
  const auto awarded_correct = correct_frames;
  frames.clear();
  correct_frames = 0;
  return awarded_correct;
}

ScoreUpdate Scorer::record(bool correct) {
  ++recorded_frames_;
  if (correct) {
    ++correct_frames_;
    ++consecutive_correct_;
  } else {
    consecutive_correct_ = 0;
  }

  ScoreUpdate update;
  update.door_credit_awarded = door_window_.record(
      correct, kFramesPerDoorCredit, kFramesPerDoorCredit - kDoorErrorAllowance) != 0;
  if (update.door_credit_awarded) ++door_credits_earned_;

  if (const auto count = point_window_.record(correct, kFramesPerWindow, kCorrectForPoint)) {
    update.window_finished = true;
    update.point_awarded = true;
    update.window_index = points_;
    update.window_start_frame = recorded_frames_ - kFramesPerWindow;
    update.window_end_frame = recorded_frames_ - 1;
    update.window_correct = count;
    ++points_;
  }

  update.points = points_;
  update.consecutive_correct = consecutive_correct_;
  update.door_credits = door_credits();
  return update;
}

bool Scorer::use_door_credit() {
  if (door_credits() == 0) return false;
  ++door_credits_used_;
  return true;
}

}  // namespace judge
