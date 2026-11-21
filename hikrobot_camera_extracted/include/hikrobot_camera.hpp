#pragma once

#include "camera.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "MvCameraControl.h"

namespace hikrobot_camera {

// Convert SDK pixels to owned memory. Color output is BGR (0=B, 1=G, 2=R).
bool convert_frame_to_mat(const MV_FRAME_OUT& raw, cv::Mat& image);

class HikRobotCamera final : public CameraBase {
public:
  // -1 preserves the existing camera setting. Explicit overrides are restored
  // when the device is closed; white balance and frame rate are never changed.
  HikRobotCamera(double exposure_ms = -1.0, double gain = -1.0,
                 const std::string& vid_pid = {});
  ~HikRobotCamera() override;
  HikRobotCamera(const HikRobotCamera&) = delete;
  HikRobotCamera& operator=(const HikRobotCamera&) = delete;

  void read(cv::Mat& image,
            std::chrono::steady_clock::time_point& timestamp) override;
  bool read_for(cv::Mat& image, std::chrono::steady_clock::time_point& timestamp,
                std::chrono::milliseconds timeout);

private:
  struct Frame { cv::Mat image; std::chrono::steady_clock::time_point timestamp; };
  void capture_start();
  void capture_stop();
  void apply_overrides();
  void restore_settings();
  void set_float(const char* name, double value);
  void set_enum(const char* name, unsigned int value);

  double exposure_us_, gain_;
  struct SavedSetting {
    std::string auto_name, value_name;
    unsigned int auto_value;
    float value;
  };
  std::vector<SavedSetting> saved_settings_;
  bool device_open_ = false;
  bool grabbing_started_ = false;
  int vid_ = -1, pid_ = -1;
  void* handle_ = nullptr;
  std::thread capture_thread_, supervisor_thread_;
  std::atomic<bool> quit_{false}, capture_quit_{false}, capturing_{false};
  std::mutex mutex_;
  std::condition_variable condition_;
  std::deque<Frame> queue_;
};

}  // namespace hikrobot_camera
