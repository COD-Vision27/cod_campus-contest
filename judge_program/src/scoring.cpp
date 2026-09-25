#include "judge/scoring.hpp"

namespace judge {

ScoreUpdate Scorer::record(bool correct) {
  ++recorded_frames_;
  candidate_window_.push_back(correct);
  if (correct) ++candidate_correct_;
  if (candidate_window_.size() > kFramesPerWindow) {
    if (candidate_window_.front()) --candidate_correct_;
    candidate_window_.pop_front();
  }

  if (correct) {
    ++consecutive_correct_;
    if (consecutive_correct_ == next_door_threshold_) {
      ++door_credits_;
      next_door_threshold_ += kFramesPerDoorCredit;
    }
  } else {
    consecutive_correct_ = 0;
    next_door_threshold_ = kFramesPerDoorCredit;
  }

  ScoreUpdate update;
  update.door_credit_awarded =
      correct && consecutive_correct_ > 0 &&
      consecutive_correct_ % kFramesPerDoorCredit == 0;

  // Failed candidates slide forward one frame. A successful candidate is
  // consumed in full so that no two point-awarding windows can overlap.
  if (candidate_window_.size() == kFramesPerWindow &&
      candidate_correct_ >= kCorrectForPoint) {
    update.window_finished = true;
    update.point_awarded = true;
    update.window_index = points_;
    update.window_start_frame = recorded_frames_ - kFramesPerWindow;
    update.window_end_frame = recorded_frames_ - 1;
    update.window_correct = candidate_correct_;
    ++points_;
    candidate_window_.clear();
    candidate_correct_ = 0;
  }

  update.points = points_;
  update.consecutive_correct = consecutive_correct_;
  update.door_credits = door_credits_;
  return update;
}

bool Scorer::use_door_credit() {
  if (door_credits_ == 0) return false;
  --door_credits_;
  return true;
}

}  // namespace judge
