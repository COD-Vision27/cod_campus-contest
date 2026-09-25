#pragma once

#include <chrono>
#include <opencv2/core.hpp>

namespace hikrobot_camera {

/** Minimal camera abstraction used by the extracted HikRobot driver. */
class CameraBase {
public:
  virtual ~CameraBase() = default;
  virtual void read(cv::Mat& image,
                    std::chrono::steady_clock::time_point& timestamp) = 0;
};

}  // namespace hikrobot_camera
