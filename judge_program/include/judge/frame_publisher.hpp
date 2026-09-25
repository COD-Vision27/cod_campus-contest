#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include <opencv2/core.hpp>

namespace judge {

class FramePublisher {
 public:
  FramePublisher(std::string name, std::size_t max_frame_bytes);
  ~FramePublisher();
  FramePublisher(const FramePublisher&) = delete;
  FramePublisher& operator=(const FramePublisher&) = delete;

  void publish(std::uint64_t frame_id, std::uint64_t timestamp_ns,
               const cv::Mat& bgr);

 private:
  std::string name_;
  std::size_t max_frame_bytes_;
  std::size_t mapping_size_;
  int fd_ = -1;
  void* mapping_ = nullptr;
};

}  // namespace judge
