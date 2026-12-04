#pragma once

#include "judge/video_recorder.hpp"

#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>

#include <opencv2/core.hpp>

namespace judge {

// HighGUI controls operate only on a separate display canvas. VideoRecorder
// receives the original published BGR frame, never the scaled/annotated view.
class RecordPreview {
 public:
  static constexpr const char* kWindowName = "Judge camera - recording preview";
  explicit RecordPreview(const std::filesystem::path& directory, double fps, bool verbose = true);
  ~RecordPreview();
  RecordPreview(const RecordPreview&) = delete;
  RecordPreview& operator=(const RecordPreview&) = delete;

  // Call on the main/UI thread, also while waiting for camera frames.
  bool poll();
  void write(const cv::Mat& bgr, std::uint64_t frame_id);
  void finish();

 private:
  enum class Action { Start, Stop, Quit };
  static void mouse_callback(int event, int x, int y, int flags, void* context);
  void stop_recording();
  void report_error(const std::exception& error);
  void draw();
  void start_recording(std::uint64_t frame_id);

  std::filesystem::path directory_;
  double fps_;
  bool verbose_;
  std::unique_ptr<VideoRecorder> recorder_;
  std::filesystem::path current_path_;
  std::string status_ = "PREVIEW ONLY - press Start or R to record";
  std::string detail_;
  std::string error_;
  cv::Mat video_view_;
  cv::Size source_size_;
  std::deque<Action> actions_;
  std::uint64_t next_clip_ = 1;
  std::uint64_t frames_ = 0;
  std::uint64_t first_frame_id_ = 0;
  std::uint64_t last_frame_id_ = 0;
  bool armed_ = false;
  bool quitting_ = false;
  bool window_open_ = false;
};

}  // namespace judge
