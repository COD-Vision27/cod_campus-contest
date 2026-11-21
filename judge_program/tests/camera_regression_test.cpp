#include "hikrobot_camera.hpp"

#include <array>
#include <cassert>
#include <chrono>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
std::mutex sdk_mutex;
const std::map<std::string, unsigned int> original_modes{
    {"ExposureAuto", 2}, {"GainAuto", 2}};
const std::map<std::string, float> original_values{
    {"ExposureTime", 7000.0f}, {"Gain", 4.0f}};
auto modes = original_modes;
auto values = original_values;
std::vector<std::string> writes;
int close_count = 0;
bool fail_start = false;
bool fail_gain_once = false;

void reset() {
  std::lock_guard lock(sdk_mutex);
  modes = original_modes;
  values = original_values;
  writes.clear();
  close_count = 0;
  fail_start = false;
  fail_gain_once = false;
}

void restored() {
  std::lock_guard lock(sdk_mutex);
  assert(modes == original_modes);
  assert(values == original_values);
  assert(close_count > 0);
  for (const auto& name : writes) {
    assert(name == "ExposureAuto" || name == "ExposureTime" ||
           name == "GainAuto" || name == "Gain");
  }
}

void test_pixels() {
  // Fill each physical Bayer plane with a different constant value. Correct
  // demosaicing must produce B=20,G=70,R=180 for all four sensor layouts.
  const std::array<MvGvspPixelType, 4> types{PixelType_Gvsp_BayerRG8,
      PixelType_Gvsp_BayerGR8, PixelType_Gvsp_BayerGB8, PixelType_Gvsp_BayerBG8};
  const std::array<std::array<unsigned char, 4>, 4> tiles{{
      {{180, 70, 70, 20}}, {{70, 180, 20, 70}},
      {{70, 20, 180, 70}}, {{20, 70, 70, 180}}}};
  for (std::size_t i = 0; i < types.size(); ++i) {
    std::vector<unsigned char> pixels(64);
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) pixels[y * 8 + x] = tiles[i][(y % 2) * 2 + x % 2];
    }
    MV_FRAME_OUT frame{};
    frame.pBufAddr = pixels.data();
    frame.stFrameInfo.nWidth = 8;
    frame.stFrameInfo.nHeight = 8;
    frame.stFrameInfo.enPixelType = types[i];
    cv::Mat image;
    assert(hikrobot_camera::convert_frame_to_mat(frame, image));
    assert(image.type() == CV_8UC3);
    assert(image.at<cv::Vec3b>(3, 3) == cv::Vec3b(20, 70, 180));
    pixels.assign(64, 0);
    assert(image.at<cv::Vec3b>(3, 3) == cv::Vec3b(20, 70, 180));
  }
  for (const auto type : {PixelType_Gvsp_RGB8_Packed, PixelType_Gvsp_BGR8_Packed}) {
    std::array<unsigned char, 3> pixels = type == PixelType_Gvsp_RGB8_Packed
        ? std::array<unsigned char, 3>{180, 70, 20}
        : std::array<unsigned char, 3>{20, 70, 180};
    MV_FRAME_OUT frame{};
    frame.pBufAddr = pixels.data();
    frame.stFrameInfo.nWidth = frame.stFrameInfo.nHeight = 1;
    frame.stFrameInfo.enPixelType = type;
    cv::Mat image;
    assert(hikrobot_camera::convert_frame_to_mat(frame, image));
    pixels.fill(0);
    assert(image.at<cv::Vec3b>(0, 0) == cv::Vec3b(20, 70, 180));
  }
}

void test_settings(double exposure, double gain) {
  reset();
  {
    hikrobot_camera::HikRobotCamera camera(exposure, gain);
    cv::Mat image;
    std::chrono::steady_clock::time_point timestamp;
    assert(camera.read_for(image, timestamp, std::chrono::seconds(2)));
    std::lock_guard lock(sdk_mutex);
    assert(values.at("ExposureTime") == (exposure < 0 ? 7000.0f : exposure * 1000));
    assert(values.at("Gain") == (gain < 0 ? 4.0f : gain));
    if (exposure < 0 && gain < 0) assert(writes.empty());
  }
  restored();
}

void test_start_failure(bool fail_setter) {
  reset();
  {
    std::lock_guard lock(sdk_mutex);
    fail_start = !fail_setter;
    fail_gain_once = fail_setter;
  }
  {
    hikrobot_camera::HikRobotCamera camera(3.0, 10.0);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (true) {
      {
        std::lock_guard lock(sdk_mutex);
        if (close_count > 0) break;
      }
      assert(std::chrono::steady_clock::now() < deadline);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  restored();
}
}  // namespace

// SDK doubles exercise the actual camera lifecycle without changing a device.
extern "C" {
int MV_CC_EnumDevices(unsigned int, MV_CC_DEVICE_INFO_LIST* list) {
  static MV_CC_DEVICE_INFO device{};
  list->nDeviceNum = 1;
  list->pDeviceInfo[0] = &device;
  return MV_OK;
}
int MV_CC_CreateHandle(void** handle, const MV_CC_DEVICE_INFO*) {
  *handle = &close_count;
  return MV_OK;
}
int MV_CC_OpenDevice(void*, unsigned int, unsigned short) { return MV_OK; }
int MV_CC_CloseDevice(void*) {
  std::lock_guard lock(sdk_mutex);
  ++close_count;
  return MV_OK;
}
int MV_CC_DestroyHandle(void*) { return MV_OK; }
int MV_CC_StartGrabbing(void*) {
  std::lock_guard lock(sdk_mutex);
  return fail_start ? -1 : MV_OK;
}
int MV_CC_StopGrabbing(void*) { return MV_OK; }
int MV_CC_GetImageBuffer(void*, MV_FRAME_OUT* frame, unsigned int) {
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  static unsigned char pixels[64]{};
  frame->pBufAddr = pixels;
  frame->stFrameInfo.nWidth = frame->stFrameInfo.nHeight = 8;
  frame->stFrameInfo.enPixelType = PixelType_Gvsp_Mono8;
  return MV_OK;
}
int MV_CC_FreeImageBuffer(void*, MV_FRAME_OUT*) { return MV_OK; }
int MV_CC_GetEnumValue(void*, const char* key, MVCC_ENUMVALUE* value) {
  std::lock_guard lock(sdk_mutex);
  value->nCurValue = modes.at(key);
  return MV_OK;
}
int MV_CC_GetFloatValue(void*, const char* key, MVCC_FLOATVALUE* value) {
  std::lock_guard lock(sdk_mutex);
  value->fCurValue = values.at(key);
  value->fMin = 0;
  value->fMax = 100000;
  return MV_OK;
}
int MV_CC_SetEnumValue(void*, const char* key, unsigned int value) {
  std::lock_guard lock(sdk_mutex);
  writes.emplace_back(key);
  modes.at(key) = value;
  return MV_OK;
}
int MV_CC_SetFloatValue(void*, const char* key, float value) {
  std::lock_guard lock(sdk_mutex);
  writes.emplace_back(key);
  if (std::string(key) == "Gain" && fail_gain_once) {
    fail_gain_once = false;
    return -1;
  }
  values.at(key) = value;
  return MV_OK;
}
}

int main() {
  test_pixels();
  test_settings(-1, -1);
  test_settings(3.0, -1);
  test_settings(-1, 10.0);
  test_settings(3.0, 10.0);
  test_start_failure(false);
  test_start_failure(true);
  std::cout << "PASS: Bayer/RGB/BGR channel order, default no-write and settings restoration\n";
}
