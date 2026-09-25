#include "judge/frame_publisher.hpp"

#include "judge/frame_protocol.hpp"

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace judge {

FramePublisher::FramePublisher(std::string name, std::size_t max_frame_bytes)
    : name_(std::move(name)),
      max_frame_bytes_(max_frame_bytes),
      mapping_size_(sizeof(SharedFrameHeader) + max_frame_bytes_) {
  fd_ = shm_open(name_.c_str(), O_CREAT | O_RDWR, 0640);
  if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "shm_open");
  if (fchmod(fd_, 0640) != 0) {
    const int error = errno;
    close(fd_);
    shm_unlink(name_.c_str());
    throw std::system_error(error, std::generic_category(), "fchmod");
  }
  if (ftruncate(fd_, static_cast<off_t>(mapping_size_)) != 0) {
    const int error = errno;
    close(fd_);
    shm_unlink(name_.c_str());
    throw std::system_error(error, std::generic_category(), "ftruncate");
  }
  mapping_ = mmap(nullptr, mapping_size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
  if (mapping_ == MAP_FAILED) {
    const int error = errno;
    close(fd_);
    shm_unlink(name_.c_str());
    mapping_ = nullptr;
    throw std::system_error(error, std::generic_category(), "mmap");
  }
  std::memset(mapping_, 0, sizeof(SharedFrameHeader));
  auto* header = static_cast<SharedFrameHeader*>(mapping_);
  header->magic = kFrameMagic;
  header->version = kFrameProtocolVersion;
  header->header_size = sizeof(SharedFrameHeader);
  header->pixel_format = kPixelFormatBgr8;
}

FramePublisher::~FramePublisher() {
  if (mapping_) munmap(mapping_, mapping_size_);
  if (fd_ >= 0) close(fd_);
  shm_unlink(name_.c_str());
}

void FramePublisher::publish(std::uint64_t frame_id, std::uint64_t timestamp_ns,
                             const cv::Mat& bgr) {
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    throw std::invalid_argument("published image must be non-empty CV_8UC3 BGR");
  }
  const std::size_t row_bytes = static_cast<std::size_t>(bgr.cols) * 3;
  const std::size_t bytes = row_bytes * static_cast<std::size_t>(bgr.rows);
  if (bytes > max_frame_bytes_) throw std::length_error("frame exceeds shared memory capacity");

  auto* header = static_cast<SharedFrameHeader*>(mapping_);
  auto* destination = reinterpret_cast<unsigned char*>(header + 1);
  const std::uint64_t updating = __atomic_load_n(&header->sequence, __ATOMIC_RELAXED) + 1;
  __atomic_store_n(&header->sequence, updating | 1U, __ATOMIC_RELEASE);
  header->frame_id = frame_id;
  header->capture_timestamp_ns = timestamp_ns;
  header->width = static_cast<std::uint32_t>(bgr.cols);
  header->height = static_cast<std::uint32_t>(bgr.rows);
  header->stride = static_cast<std::uint32_t>(row_bytes);
  header->data_size = static_cast<std::uint32_t>(bytes);
  header->pixel_format = kPixelFormatBgr8;
  for (int row = 0; row < bgr.rows; ++row) {
    std::memcpy(destination + static_cast<std::size_t>(row) * row_bytes,
                bgr.ptr(row), row_bytes);
  }
  __atomic_store_n(&header->sequence, (updating | 1U) + 1, __ATOMIC_RELEASE);
}

}  // namespace judge
