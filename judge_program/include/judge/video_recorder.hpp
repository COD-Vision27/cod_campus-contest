#pragma once

#include <cstdint>
#include <filesystem>

#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>

namespace judge {

// Optional synchronous recording of exactly the BGR frames published by the
// judge. Reserves a new file exclusively; opens the encoder on the first frame.
class VideoRecorder {
 public:
  explicit VideoRecorder(const std::filesystem::path& path, double fps, bool verbose = true);
  ~VideoRecorder();
  VideoRecorder(const VideoRecorder&) = delete;
  VideoRecorder& operator=(const VideoRecorder&) = delete;

  void write(const cv::Mat& bgr);
  // Flushes the AVI index and reports the frame count. Throws if no frame was
  // recorded, removing the empty reservation rather than leaving a fake video.
  void finish();

 private:
  void discard_empty_file() noexcept;
  void close_reservation() noexcept;

  std::filesystem::path path_;
  double fps_;
  bool verbose_;
  int reservation_fd_ = -1;
  cv::VideoWriter writer_;
  cv::Size frame_size_;
  std::uint64_t frames_ = 0;
  bool finished_ = false;
};

}  // namespace judge
