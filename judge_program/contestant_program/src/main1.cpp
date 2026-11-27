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

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <set>
#include <utility>

namespace {

struct Recognition {
  int color;
  int digit;
};

Recognition recognize(const cv::Mat& bgr) {
  // ͼ��Ϊ CV_8UC3��BGR��ͨ�� 0=�� B��1=�� G��2=�� R��ÿͨ�� 0..255��
  // ת HSV ʹ�� cv::COLOR_BGR2HSV��ģ����Ҫ RGB ʱʹ�� cv::COLOR_BGR2RGB��
  // color: 0 = red, 1 = blue.
  const bool debugMode = false;

  struct Tpl {
    int digit;
    int h;
    int w;
    const char* rows[16];
  };

  static const Tpl TEMPLATES[] = {
    {0, 8, 5, {
      "11111","10001","10001","11111",
      "10001","10001","11111","01111"
    }},
    {1, 6, 2, {"11","11","11","01","10","11"}},
    {1, 7, 2, {"11","11","01","11","11","11","11"}},
    {2, 14, 10, {
      "1111111111","1111111111","0000000011","0000000011",
      "0000000011","0000000011","1111111111","1111111111",
      "1100000000","1100000000","1100000000","1100000000",
      "0111111111","1111111111"
    }},
    {3, 7, 5, {
      "11111","00001","00001","11111","00001","00001","11111"
    }},
    {4, 5, 5, {"10001","10001","11111","00001","00001"}},
    {4, 6, 6, {"100001","100001","111111","111111","000001","000001"}},
    {5, 8, 5, {
      "11111","10001","10001","10001",
      "10001","10000","11011","11011"
    }},
    {5, 11, 8, {
      "11111111","11111111","00000011","00000011",
      "00000011","11111111","11000000","11000000",
      "11000000","11111111","11101111"
    }},
    {5, 8, 6, {
      "111111","100000","100000","111111",
      "111111","000001","000001","111111"
    }},
    {5, 11, 8, {
      "11111111","11111111","11000000","11000000",
      "11000000","11111111","00000011","00000011",
      "00000011","11111111","11111111"
    }},
    {6, 14, 10, {
      "1111111111","1111111111","1100000000","1100000000",
      "1100000000","1100000000","1111111111","1111111111",
      "1100000011","1100000011","1100000011","1100000011",
      "1111111111","1111111111"
    }},
    {7, 12, 10, {
      "1111111110","1111111111","0000000011","0000000011",
      "0000000011","0000000011","0000000011","0000000011",
      "0000000011","0000000010","0000000011","0000000011"
    }},
    {7, 6, 5, {
      "11111","00001","00001","00001","00001","00001"
    }},
    {8, 14, 10, {
      "1111111111","1111111111","1100000011","1100000011",
      "1100000011","1100000011","1111111111","1111111111",
      "1110000011","1100000011","1100000011","1100000011",
      "1111111111","1111111111"
    }},
    {9, 14, 10, {
      "1111111111","1111111111","1100000011","1100000011",
      "1100000011","1100000011","1111111111","1111111111",
      "0000000011","0000010011","0000000011","0000000011",
      "1111111111","1111111111"
    }},
    {9, 7, 5, {"10111","10011","10001","11111","00001","00001","11111"}},
    {9, 8, 6, {
      "111111","100001","100001","111111",
      "111111","000000","000001","111111"
    }},
    {9, 11, 8, {
      "11111111","11111111","11000011","11000011",
      "11000001","11111111","00000011","00000011",
      "00000011","11111111","11111111"
    }},
    {9, 11, 8, {
      "11111111","11111011","11000011","11000011",
      "11000011","11111111","00000011","00000011",
      "00000011","11111111","11111111"
    }}
  };

  const int TEMPLATE_COUNT = (int)(sizeof(TEMPLATES) / sizeof(TEMPLATES[0]));

  // ==================== ���� ====================
  const int    SMOOTH_WINDOW = 7;
  const double MATCH_THRESH  = 0.18;
  const int    MIN_POINTS    = 5;
  const int    AREA_MAX      = 5000;

  // ==================== ���Ƶ����� ====================
  auto detectSpacing = [&](const std::vector<cv::Point2f>& pts) -> double {
    if (pts.size() < 4) return 0.0;

    std::vector<double> nn;
    for (size_t i = 0; i < pts.size(); ++i) {
      double best = 1e18;
      for (size_t j = 0; j < pts.size(); ++j) {
        if (i == j) continue;
        double dx = pts[i].x - pts[j].x;
        double dy = pts[i].y - pts[j].y;
        double d = std::sqrt(dx * dx + dy * dy);
        if (d < best) best = d;
      }
      if (best > 3.0) nn.push_back(best);
    }

    if (nn.empty()) return 0.0;
    std::sort(nn.begin(), nn.end());
    return nn[nn.size() / 2];
  };

  // ==================== ��ȡ������ ====================
  auto getCenters = [&](const cv::Mat& mask) -> std::vector<cv::Point2f> {
    std::vector<cv::Point2f> centers;
    cv::Mat labels, stats, centroids;
    int count = cv::connectedComponentsWithStats(
        mask, labels, stats, centroids, 8, CV_32S);

    for (int i = 1; i < count; ++i) {
      int area = stats.at<int>(i, cv::CC_STAT_AREA);
      if (area < 8 || area > AREA_MAX) continue;
      centers.emplace_back(
          static_cast<float>(centroids.at<double>(i, 0)),
          static_cast<float>(centroids.at<double>(i, 1)));
    }
    return centers;
  };

  // ==================== �ɵ�����ԭ 0/1 ���� ====================
  auto extractGrid = [&](const std::vector<cv::Point2f>& pts,
                         double spacing) -> cv::Mat {
    if (pts.empty() || spacing <= 0) return cv::Mat();

    auto robustPhase = [&](bool useX) {
      double bestPhase = 0.0;
      double bestErr   = 1e100;
      int steps  = std::max(1, static_cast<int>(spacing * 4));
      double limit = spacing * 0.20;

      for (int k = 0; k < steps; ++k) {
        double phase = k / 4.0;
        double err = 0.0;
        for (const auto& p : pts) {
          double v   = useX ? p.x : p.y;
          double idx = std::round((v - phase) / spacing);
          double d   = v - phase - idx * spacing;
          err += std::min(d * d, limit * limit);
        }
        if (err < bestErr) { bestErr = err; bestPhase = phase; }
      }
      return bestPhase;
    };

    double px = robustPhase(true);
    double py = robustPhase(false);

    std::set<std::pair<int, int>> gridset;
    for (const auto& p : pts) {
      int c = static_cast<int>(std::round((p.x - px) / spacing));
      int r = static_cast<int>(std::round((p.y - py) / spacing));
      gridset.insert({r, c});
    }

    std::set<std::pair<int, int>> visited;
    std::vector<std::pair<int, int>> bestComponent;

    for (const auto& start : gridset) {
      if (visited.count(start)) continue;

      std::vector<std::pair<int, int>> component;
      std::vector<std::pair<int, int>> q;
      q.push_back(start);
      visited.insert(start);

      for (size_t i = 0; i < q.size(); ++i) {
        int r = q[i].first;
        int c = q[i].second;
        component.push_back({r, c});

        for (int dr = -1; dr <= 1; ++dr) {
          for (int dc = -1; dc <= 1; ++dc) {
            if (dr == 0 && dc == 0) continue;
            std::pair<int, int> next = {r + dr, c + dc};
            if (gridset.count(next) && !visited.count(next)) {
              visited.insert(next);
              q.push_back(next);
            }
          }
        }
      }
      if (component.size() > bestComponent.size())
        bestComponent = component;
    }

    if (static_cast<int>(bestComponent.size()) < MIN_POINTS)
      return cv::Mat();

    int r0 = 100000, r1 = -100000;
    int c0 = 100000, c1 = -100000;
    for (const auto& p : bestComponent) {
      r0 = std::min(r0, p.first);
      r1 = std::max(r1, p.first);
      c0 = std::min(c0, p.second);
      c1 = std::max(c1, p.second);
    }

    int H = r1 - r0 + 1;
    int W = c1 - c0 + 1;
    if (H <= 0 || W <= 0 || H > 100 || W > 100) return cv::Mat();

    cv::Mat grid = cv::Mat::zeros(H, W, CV_8U);
    for (const auto& p : bestComponent)
      grid.at<unsigned char>(p.first - r0, p.second - c0) = 1;
    return grid;
  };

  // ==================== �������� ====================
  auto resizeGrid = [&](const cv::Mat& g, int th, int tw) -> cv::Mat {
    if (g.empty() || th <= 0 || tw <= 0) return cv::Mat();

    int H = g.rows, W = g.cols;
    cv::Mat out = cv::Mat::zeros(th, tw, CV_8U);

    for (int r = 0; r < th; ++r) {
      for (int c = 0; c < tw; ++c) {
        int y0 = static_cast<int>(r * H / static_cast<double>(th));
        int y1 = std::max(
            static_cast<int>((r + 1) * H / static_cast<double>(th)),
            y0 + 1);
        int x0 = static_cast<int>(c * W / static_cast<double>(tw));
        int x1 = std::max(
            static_cast<int>((c + 1) * W / static_cast<double>(tw)),
            x0 + 1);

        bool any = false;
        for (int y = std::min(y0, H); y < std::min(y1, H) && !any; ++y) {
          for (int x = std::min(x0, W); x < std::min(x1, W); ++x) {
            if (g.at<unsigned char>(y, x)) { any = true; break; }
          }
        }
        out.at<unsigned char>(r, c) = any ? 1 : 0;
      }
    }
    return out;
  };

  // ==================== ģ��ƥ�� ====================
  auto gridDist = [&](const cv::Mat& g, const Tpl& tpl) -> double {
    if (g.empty()) return 1.0;

    int H = g.rows, W = g.cols;

    std::vector<int> topOptions = {0}, bottomOptions = {0};
    std::vector<int> leftOptions = {0}, rightOptions = {0};

    if (H == tpl.h + 1) {
      if (cv::countNonZero(g.row(0)) <= 1)     topOptions.push_back(1);
      if (cv::countNonZero(g.row(H - 1)) <= 1) bottomOptions.push_back(1);
    }
    if (W == tpl.w + 1) {
      if (cv::countNonZero(g.col(0)) <= 1)     leftOptions.push_back(1);
      if (cv::countNonZero(g.col(W - 1)) <= 1) rightOptions.push_back(1);
    }

    double bestDist = 1.0;

    for (int top : topOptions) {
      for (int bottom : bottomOptions) {
        if (top + bottom > 1) continue;
        for (int left : leftOptions) {
          for (int right : rightOptions) {
            if (left + right > 1) continue;

            cv::Mat candidate = g(cv::Rect(
                left, top, W - left - right, H - top - bottom)).clone();

            cv::Mat gg =
                (candidate.rows == tpl.h && candidate.cols == tpl.w)
                ? candidate
                : resizeGrid(candidate, tpl.h, tpl.w);
            if (gg.empty()) continue;

            int diff = 0;
            for (int r = 0; r < tpl.h; ++r) {
              for (int c = 0; c < tpl.w; ++c) {
                int expect = tpl.rows[r][c] == '1' ? 1 : 0;
                if (gg.at<unsigned char>(r, c) != expect) diff++;
              }
            }

            double score = diff / static_cast<double>(tpl.h * tpl.w);
            bestDist = std::min(bestDist, score);
          }
        }
      }
    }
    return bestDist;
  };

  // ==================== ��֡ʶ�� ====================
  auto recognizeOnce = [&](const cv::Mat& bgr) -> Recognition {
    if (bgr.empty() || bgr.type() != CV_8UC3) {
      if (debugMode) std::cerr << "ͼ����Ч\n";
      return {-1, -1};
    }

    cv::Mat hsv;
    cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);

    cv::Mat red1, red2, redMask, blueMask;
    cv::inRange(hsv, cv::Scalar(0, 65, 65),
                cv::Scalar(20, 255, 255), red1);
    cv::inRange(hsv, cv::Scalar(160, 65, 65),
                cv::Scalar(180, 255, 255), red2);
    cv::bitwise_or(red1, red2, redMask);
    cv::inRange(hsv, cv::Scalar(90, 65, 65),
                cv::Scalar(140, 255, 255), blueMask);

    std::vector<cv::Point2f> redC  = getCenters(redMask);
    std::vector<cv::Point2f> blueC = getCenters(blueMask);

    int color = -1;
    std::vector<cv::Point2f> centers;

    if (!redC.empty() && redC.size() > blueC.size() * 1.3) {
      color = 0; centers = redC;
    } else if (!blueC.empty() && blueC.size() > redC.size() * 1.3) {
      color = 1; centers = blueC;
    } else {
      if (debugMode)
        std::cerr << "��ɫ�ж�ʧ�� red=" << redC.size()
                  << " blue=" << blueC.size() << "\n";
      return {-1, -1};
    }

    if (static_cast<int>(centers.size()) < MIN_POINTS) {
      if (debugMode) std::cerr << "��������\n";
      return {color, -1};
    }

    double spacing = detectSpacing(centers);
    if (spacing < 1.0) {
      if (debugMode) std::cerr << "����������ʧ��\n";
      return {color, -1};
    }

    cv::Mat grid = extractGrid(centers, spacing);
    if (grid.empty()) {
      if (debugMode)
        std::cerr << "������ȡʧ�� points=" << centers.size()
                  << " spacing=" << spacing << "\n";
      return {color, -1};
    }

    int bestDigit = -1;
    double bestScore = 1e9;
    for (int i = 0; i < TEMPLATE_COUNT; ++i) {
      double score = gridDist(grid, TEMPLATES[i]);
      if (score < bestScore) {
        bestScore = score;
        bestDigit = TEMPLATES[i].digit;
      }
    }

    if (debugMode) {
      std::cerr << "color=" << color
                << " points=" << centers.size()
                << " spacing=" << spacing
                << " grid=" << grid.rows << "x" << grid.cols
                << " best=" << bestDigit
                << " score=" << bestScore << "\n";
    }

    if (bestScore > MATCH_THRESH) return {color, -1};
    return {color, bestDigit};
  };

  // ==================== ʱ��ƽ������֡״̬�� static�� ====================
  static std::deque<Recognition> hist;
  Recognition cur = recognizeOnce(bgr);
  hist.push_back(cur);
  if (hist.size() > static_cast<size_t>(SMOOTH_WINDOW))
    hist.pop_front();

  std::map<std::pair<int, int>, int> cnt;
  for (const auto& item : hist) {
    if ((item.color == 0 || item.color == 1) &&
        item.digit >= 0 && item.digit <= 9) {
      cnt[{item.color, item.digit}]++;
    }
  }
  if (cnt.empty()) return {-1, -1};

  int maxVotes = 0;
  for (const auto& item : cnt)
    maxVotes = std::max(maxVotes, item.second);

  if ((cur.color == 0 || cur.color == 1) &&
      cur.digit >= 0 && cur.digit <= 9) {
    auto it = cnt.find({cur.color, cur.digit});
    if (it != cnt.end() && it->second >= maxVotes - 1)
      return cur;
  }

  for (const auto& item : cnt) {
    if (item.second == maxVotes)
      return {item.first.first, item.first.second};
  }
  return {-1, -1};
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
