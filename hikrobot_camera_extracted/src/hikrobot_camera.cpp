#include "hikrobot_camera.hpp"

#include <iostream>
#include <unordered_map>
#include <opencv2/imgproc.hpp>

namespace hikrobot_camera {

HikRobotCamera::HikRobotCamera(double exposure_ms, double gain, const std::string& vid_pid)
    : exposure_us_(exposure_ms * 1000.0), gain_(gain) {
  const auto colon = vid_pid.find(':');
  if (colon != std::string::npos) {
    try { vid_ = std::stoi(vid_pid.substr(0, colon), nullptr, 16); pid_ = std::stoi(vid_pid.substr(colon + 1), nullptr, 16); }
    catch (...) { std::cerr << "Invalid vid_pid: " << vid_pid << '\n'; }
  }
  supervisor_thread_ = std::thread([this] {
    while (!quit_) {
      capture_start();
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

bool HikRobotCamera::convert_frame(const MV_FRAME_OUT& raw, cv::Mat& image) const {
  const auto& info = raw.stFrameInfo;
  cv::Mat source(info.nHeight, info.nWidth, CV_8UC1, raw.pBufAddr);
  static const std::unordered_map<MvGvspPixelType, int> bayer = {
      {PixelType_Gvsp_BayerGR8, cv::COLOR_BayerGR2BGR}, {PixelType_Gvsp_BayerRG8, cv::COLOR_BayerRG2BGR},
      {PixelType_Gvsp_BayerGB8, cv::COLOR_BayerGB2BGR}, {PixelType_Gvsp_BayerBG8, cv::COLOR_BayerBG2BGR}};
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
  if (MV_CC_CreateHandle(&handle_, selected) != MV_OK || MV_CC_OpenDevice(handle_) != MV_OK) return;
  set_enum("BalanceWhiteAuto", MV_BALANCEWHITE_AUTO_CONTINUOUS); set_enum("ExposureAuto", MV_EXPOSURE_AUTO_MODE_OFF);
  set_enum("GainAuto", MV_GAIN_MODE_OFF); set_float("ExposureTime", exposure_us_); set_float("Gain", gain_); MV_CC_SetFrameRate(handle_, 150);
  if (MV_CC_StartGrabbing(handle_) != MV_OK) return;
  capture_quit_ = false; capturing_ = true;
  capture_thread_ = std::thread([this] {
    while (!capture_quit_) {
      MV_FRAME_OUT raw{};
      if (MV_CC_GetImageBuffer(handle_, &raw, 100) != MV_OK) break;
      cv::Mat image; if (convert_frame(raw, image)) { std::lock_guard lock(mutex_); if (queue_.size() >= 1) queue_.pop_front(); queue_.push_back({std::move(image), std::chrono::steady_clock::now()}); condition_.notify_one(); }
      MV_CC_FreeImageBuffer(handle_, &raw);
    }
    capturing_ = false;
  });
}

void HikRobotCamera::capture_stop() {
  capture_quit_ = true; if (capture_thread_.joinable()) capture_thread_.join();
  if (handle_) { MV_CC_StopGrabbing(handle_); MV_CC_CloseDevice(handle_); MV_CC_DestroyHandle(handle_); handle_ = nullptr; }
}
void HikRobotCamera::set_float(const char* n, double v) { if (handle_) MV_CC_SetFloatValue(handle_, n, v); }
void HikRobotCamera::set_enum(const char* n, unsigned int v) { if (handle_) MV_CC_SetEnumValue(handle_, n, v); }

}  // namespace hikrobot_camera
