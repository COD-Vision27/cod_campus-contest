#pragma once

#include "camera.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "MvCameraControl.h"

namespace hikrobot_camera {

class HikRobotCamera final : public CameraBase {
public:
  HikRobotCamera(double exposure_ms, double gain,
                 const std::string& vid_pid = {});
  ~HikRobotCamera() override;
  HikRobotCamera(const HikRobotCamera&) = delete;
  HikRobotCamera& operator=(const HikRobotCamera&) = delete;

  void read(cv::Mat& image,
            std::chrono::steady_clock::time_point& timestamp) override;

private:
  struct Frame { cv::Mat image; std::chrono::steady_clock::time_point timestamp; };
  void capture_start();
  void capture_stop();
  bool convert_frame(const MV_FRAME_OUT& raw, cv::Mat& image) const;
  void set_float(const char* name, double value);
  void set_enum(const char* name, unsigned int value);

  double exposure_us_, gain_;
  int vid_ = -1, pid_ = -1;
  void* handle_ = nullptr;
  std::thread capture_thread_, supervisor_thread_;
  std::atomic<bool> quit_{false}, capture_quit_{false}, capturing_{false};
  std::mutex mutex_;
  std::condition_variable condition_;
  std::deque<Frame> queue_;
};

}  // namespace hikrobot_camera
