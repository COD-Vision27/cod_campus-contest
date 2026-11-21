#include "hikrobot_camera.hpp"

#include <iostream>
#include <cmath>
#include <stdexcept>
#include <unordered_map>
#include <opencv2/imgproc.hpp>

namespace hikrobot_camera {

HikRobotCamera::HikRobotCamera(double exposure_ms, double gain, const std::string& vid_pid)
    : exposure_us_(exposure_ms == -1.0 ? -1.0 : exposure_ms * 1000.0), gain_(gain) {
  if (!std::isfinite(exposure_us_) || !std::isfinite(gain_) ||
      (exposure_ms != -1.0 && exposure_ms <= 0.0) ||
      (gain != -1.0 && gain < 0.0)) {
    throw std::invalid_argument("exposure must be positive or -1; gain must be non-negative or -1");
  }
  const auto colon = vid_pid.find(':');
  if (colon != std::string::npos) {
    try { vid_ = std::stoi(vid_pid.substr(0, colon), nullptr, 16); pid_ = std::stoi(vid_pid.substr(colon + 1), nullptr, 16); }
    catch (...) { std::cerr << "Invalid vid_pid: " << vid_pid << '\n'; }
  }
  supervisor_thread_ = std::thread([this] {
    while (!quit_) {
      try {
        capture_start();
      } catch (const std::exception& error) {
        std::cerr << "HikRobot startup failed: " << error.what() << '\n';
      }
      while (!quit_ && capturing_) std::this_thread::sleep_for(std::chrono::milliseconds(100));
      capture_stop();
      if (!quit_) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  });
}

HikRobotCamera::~HikRobotCamera() {
  quit_ = true; capture_quit_ = true;
  condition_.notify_all();
  if (supervisor_thread_.joinable()) supervisor_thread_.join();
  capture_stop();
}

void HikRobotCamera::read(cv::Mat& image, std::chrono::steady_clock::time_point& timestamp) {
  std::unique_lock lock(mutex_);
  condition_.wait(lock, [this] { return quit_ || !queue_.empty(); });
  if (queue_.empty()) { image.release(); return; }
  image = std::move(queue_.front().image); timestamp = queue_.front().timestamp; queue_.pop_front();
}

bool HikRobotCamera::read_for(cv::Mat& image,
    std::chrono::steady_clock::time_point& timestamp, std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  if (!condition_.wait_for(lock, timeout, [this] { return quit_ || !queue_.empty(); }) ||
      queue_.empty()) {
    image.release();
    return false;
  }
  image = std::move(queue_.front().image);
  timestamp = queue_.front().timestamp;
  queue_.pop_front();
  return true;
}

bool convert_frame_to_mat(const MV_FRAME_OUT& raw, cv::Mat& image) {
  const auto& info = raw.stFrameInfo;
  image.release();
  if (!raw.pBufAddr || info.nWidth == 0 || info.nHeight == 0) return false;
  cv::Mat source(info.nHeight, info.nWidth, CV_8UC1, raw.pBufAddr);
  // MVS names row 0's first two pixels. OpenCV's historical two-letter
  // aliases describe the opposite corner: RGGB -> BayerBG2BGR, etc.
  // Use aliases available in OpenCV 4.5 as well as newer releases.
  static const std::unordered_map<MvGvspPixelType, int> bayer = {
      {PixelType_Gvsp_BayerGR8, cv::COLOR_BayerGB2BGR}, {PixelType_Gvsp_BayerRG8, cv::COLOR_BayerBG2BGR},
      {PixelType_Gvsp_BayerGB8, cv::COLOR_BayerGR2BGR}, {PixelType_Gvsp_BayerBG8, cv::COLOR_BayerRG2BGR}};
  if (auto it = bayer.find(info.enPixelType); it != bayer.end()) { cv::cvtColor(source, image, it->second); return true; }
  if (info.enPixelType == PixelType_Gvsp_Mono8) { image = source.clone(); return true; }
  if (info.enPixelType == PixelType_Gvsp_BGR8_Packed || info.enPixelType == PixelType_Gvsp_RGB8_Packed) {
    cv::Mat packed(info.nHeight, info.nWidth, CV_8UC3, raw.pBufAddr);
    if (info.enPixelType == PixelType_Gvsp_BGR8_Packed) image = packed.clone();
    else cv::cvtColor(packed, image, cv::COLOR_RGB2BGR);
    return true;
  }
  return false;
}

void HikRobotCamera::capture_start() {
  MV_CC_DEVICE_INFO_LIST list{};
  if (MV_CC_EnumDevices(MV_USB_DEVICE, &list) != MV_OK || !list.nDeviceNum) return;
  MV_CC_DEVICE_INFO* selected = nullptr;
  for (unsigned int i = 0; i < list.nDeviceNum; ++i) {
    const auto* device = list.pDeviceInfo[i];
    if (vid_ < 0 || pid_ < 0 || (device->SpecialInfo.stUsb3VInfo.idVendor == vid_ && device->SpecialInfo.stUsb3VInfo.idProduct == pid_)) { selected = list.pDeviceInfo[i]; break; }
  }
  if (!selected) return;
  if (MV_CC_CreateHandle(&handle_, selected) != MV_OK) return;
  if (MV_CC_OpenDevice(handle_) != MV_OK) return;
  device_open_ = true;
  apply_overrides();
  if (MV_CC_StartGrabbing(handle_) != MV_OK) return;
  grabbing_started_ = true;
  capture_quit_ = false; capturing_ = true;
  capture_thread_ = std::thread([this] {
    while (!capture_quit_) {
      MV_FRAME_OUT raw{};
      if (MV_CC_GetImageBuffer(handle_, &raw, 100) != MV_OK) break;
      try {
        cv::Mat image;
        if (convert_frame_to_mat(raw, image)) {
          std::lock_guard lock(mutex_);
          if (queue_.size() >= 1) queue_.pop_front();
          queue_.push_back({std::move(image), std::chrono::steady_clock::now()});
          condition_.notify_one();
        }
      } catch (const std::exception& error) {
        std::cerr << "HikRobot pixel conversion failed: " << error.what() << '\n';
      }
      MV_CC_FreeImageBuffer(handle_, &raw);
    }
    capturing_ = false;
  });
}

void HikRobotCamera::capture_stop() {
  capture_quit_ = true; if (capture_thread_.joinable()) capture_thread_.join();
  if (handle_) {
    if (grabbing_started_) MV_CC_StopGrabbing(handle_);
    if (device_open_) {
      restore_settings();
      MV_CC_CloseDevice(handle_);
    }
    MV_CC_DestroyHandle(handle_);
    handle_ = nullptr;
  }
  grabbing_started_ = false;
  device_open_ = false;
}
void HikRobotCamera::apply_overrides() {
  const auto apply = [this](const char* auto_name, const char* value_name, double value) {
    if (value < 0) return;
    MVCC_ENUMVALUE mode{};
    MVCC_FLOATVALUE original{};
    if (MV_CC_GetEnumValue(handle_, auto_name, &mode) != MV_OK ||
        MV_CC_GetFloatValue(handle_, value_name, &original) != MV_OK) {
      throw std::runtime_error(std::string("cannot snapshot camera setting: ") + value_name);
    }
    if (value < original.fMin || value > original.fMax) {
      throw std::invalid_argument(std::string("camera setting out of range: ") + value_name);
    }
    saved_settings_.push_back({auto_name, value_name, mode.nCurValue, original.fCurValue});
    set_enum(auto_name, 0);
    set_float(value_name, value);
  };
  apply("ExposureAuto", "ExposureTime", exposure_us_);
  apply("GainAuto", "Gain", gain_);
}

void HikRobotCamera::restore_settings() {
  const auto check = [](int status, const std::string& name) {
    if (status != MV_OK) {
      std::cerr << "HikRobot restore failed: " << name << " SDK code="
                << std::hex << static_cast<unsigned int>(status) << std::dec << '\n';
    }
  };
  for (auto it = saved_settings_.rbegin(); it != saved_settings_.rend(); ++it) {
    check(MV_CC_SetEnumValue(handle_, it->auto_name.c_str(), 0), it->auto_name);
    check(MV_CC_SetFloatValue(handle_, it->value_name.c_str(), it->value), it->value_name);
    check(MV_CC_SetEnumValue(handle_, it->auto_name.c_str(), it->auto_value), it->auto_name);
  }
  saved_settings_.clear();
}

void HikRobotCamera::set_float(const char* n, double v) {
  const int status = MV_CC_SetFloatValue(handle_, n, v);
  if (status != MV_OK) throw std::runtime_error(std::string("cannot set camera node: ") + n);
}
void HikRobotCamera::set_enum(const char* n, unsigned int v) {
  const int status = MV_CC_SetEnumValue(handle_, n, v);
  if (status != MV_OK) throw std::runtime_error(std::string("cannot set camera node: ") + n);
}

}  // namespace hikrobot_camera
