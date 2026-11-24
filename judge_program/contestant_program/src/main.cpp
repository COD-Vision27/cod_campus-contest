#include "judge/frame_protocol.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/opencv.hpp>


#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>


namespace {

struct Recognition {
  int color;
  int digit;
};

Recognition recognize(const cv::Mat& bgr) {
  // 1440 1080
  // 图像为 CV_8UC3、BGR：通道 0=蓝 B、1=绿 G、2=红 R，每通道 0..255。
  const cv::Vec3b pixel = bgr.at<cv::Vec3b>(bgr.rows / 2, bgr.cols / 2);
  [[maybe_unused]] const unsigned char blue = pixel[0];
  [[maybe_unused]] const unsigned char green = pixel[1];
  [[maybe_unused]] const unsigned char red = pixel[2];

  // 转 HSV 使用 cv::COLOR_BGR2HSV；模型需要 RGB 时使用 cv::COLOR_BGR2RGB。
  // Replace this function with the contestant's color and digit recognition.
  // color: 0 = red, 1 = blue.  
  // std::cout<<bgr.rows<<" "<<bgr.cols<<std::endl;
  cv::imshow("ts",bgr);
  cv::waitKey(1);
  return {0, 0};
}

}  // namespace

int main(int argc, char** argv) {
  const std::string output_path = argc > 1 ? argv[1] : "runtime/predictions.csv";
  const int fd = shm_open(judge::kDefaultSharedMemoryName, O_RDONLY, 0);
  if (fd < 0) {
    std::cerr << "shared memory is not ready; start vision_judge first\n";
    return 1;
  }
  struct stat info {};
  if (fstat(fd, &info) != 0) {
    close(fd);
    return 1;
  }
  void* mapping = mmap(nullptr, info.st_size, PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  if (mapping == MAP_FAILED) return 1;

  const auto* header = static_cast<const judge::SharedFrameHeader*>(mapping);
  const auto* pixels = reinterpret_cast<const unsigned char*>(header + 1);
  const auto pixel_capacity = static_cast<std::size_t>(info.st_size) - sizeof(*header);
  std::ofstream output(output_path, std::ios::app);
  if (!output) {
    std::cerr << "cannot open prediction output: " << output_path << '\n';
    munmap(mapping, info.st_size);
    return 1;
  }
  std::uint64_t last_frame_id = static_cast<std::uint64_t>(-1);

  while (true) {
    const std::uint64_t before = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    if ((before & 1U) || before == 0 || header->magic != judge::kFrameMagic) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    const auto frame_id = header->frame_id;
    const auto width = header->width;
    const auto height = header->height;
    const auto stride = header->stride;
    const auto data_size = header->data_size;
    if (header->version != judge::kFrameProtocolVersion ||
        header->header_size != sizeof(*header) ||
        header->pixel_format != judge::kPixelFormatBgr8 || width == 0 || height == 0 ||
        stride < width * 3U ||
        static_cast<std::uint64_t>(stride) * height != data_size ||
        data_size > pixel_capacity) {
      std::cerr << "invalid shared frame header\n";
      break;
    }
    std::vector<unsigned char> local(data_size);
    std::memcpy(local.data(), pixels, data_size);
    const std::uint64_t after = __atomic_load_n(&header->sequence, __ATOMIC_ACQUIRE);
    if (before != after || (after & 1U) || frame_id == last_frame_id) continue;
    last_frame_id = frame_id;

    // Shared memory pixels: B0,G0,R0,B1,G1,R1,...; row stride is in bytes.
    cv::Mat image(static_cast<int>(height), static_cast<int>(width), CV_8UC3,
                  local.data(), static_cast<std::size_t>(stride));
    const Recognition result = recognize(image);
    output << frame_id << ',' << result.color << ',' << result.digit << '\n';
    output.flush();
  }

  munmap(mapping, info.st_size);
  return 0;
}
