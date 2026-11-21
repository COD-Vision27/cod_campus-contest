#pragma once

#include <cstddef>
#include <cstdint>

namespace judge {

inline constexpr char kDefaultSharedMemoryName[] = "/school_vision_frame";
inline constexpr std::uint32_t kFrameMagic = 0x4a46524d;  // "JFRM"
inline constexpr std::uint16_t kFrameProtocolVersion = 1;
// CV_8UC3, interleaved B,G,R bytes: channel 0=blue, 1=green, 2=red.
inline constexpr std::uint32_t kPixelFormatBgr8 = 1;
inline constexpr std::size_t kDefaultMaxFrameBytes = 16 * 1024 * 1024;

// sequence is odd while the writer is updating and even when the frame is stable.
// Access it with __atomic_load_n/__atomic_store_n when reading across processes.
struct alignas(64) SharedFrameHeader {
  std::uint32_t magic;
  std::uint16_t version;
  std::uint16_t header_size;
  std::uint64_t sequence;
  std::uint64_t frame_id;
  std::uint64_t capture_timestamp_ns;
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t stride;
  std::uint32_t data_size;
  std::uint32_t pixel_format;
  std::uint32_t reserved;
};

static_assert(sizeof(SharedFrameHeader) == 64, "shared frame header ABI changed");

}  // namespace judge
