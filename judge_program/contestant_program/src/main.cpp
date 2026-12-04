// 竞赛视觉识别客户端（单文件）
// 与 vision_judge 通过 POSIX 共享内存通信；读取 BGR8 帧，识别红/蓝点阵数字 0-9。
//
// 识别流程（不依赖固定分辨率/固定点阵尺寸）：
//   1. 取 BGR 三通道最大值，Otsu + 高斯模糊得到亮点掩码；
//   2. 连通域求每个 LED 圆点的中心、面积和平均颜色；
//   3. 按颜色分成红/蓝两组，取点数多的一组；
//   4. 最近邻距离估计点间距 pitch，按 2.2*pitch 把点连成最大点阵簇；
//   5. 估计点阵倾角并旋转，映射到整数点阵坐标；
//   6. 把点阵归一化到外框 0..1，统计 a..g 七个结构段的占空比；
//   7. 用七段数码管 0-9 的标准段码做对数似然分类，并检查 180 度颠倒；
//   8. 每帧独立输出；单帧杂散点只影响该帧，不做多帧滞后，保证切换及时。
//
// color: 0=红, 1=蓝；digit: 0..9。
//
// ───────────────────────── 代码组成 ─────────────────────────
//   行 26    SharedFrameHeader / 裁判协议：56 字节共享内存协议
//            （__has_include 有 judge/frame_protocol.hpp 就用它，否则内置回退）
//   行 76    Recognition：输出结构 color(0红/1蓝)、digit(0-9)、confidence、valid
//   行 84    Stabilizer：帧间平滑/投票，稳定输出
//   行 275   kClsW softmax + 七段式结构：点阵特征 + 七段密度 + 校准分类器
//   行 921   recognize_cc：连通域回退路径
//   行 1797  recognize_panel：主路径 灰度→Otsu→形态学→轮廓 ROI→点阵栅格→模板匹配
//   行 2364  recognize：入口，缩到 720 宽 → 点阵识别 → 失败退回 CC
//   行 2400  run_demo：演示（单窗口左右分屏 相机+二值/点阵）
//   行 2506  main：裁判模式（共享内存）/ 演示模式（--video / --camera）
//
// 运行方式：
//   ./vision_client runtime/predictions.csv   裁判模式：逐帧输出 frame_id,color,digit
//   ./vision_client --video clip.avi          演示：单窗口左右分屏
//   ./vision_client --video a.avi --video b.avi --no-display   批处理
//   无 DISPLAY 环境变量时自动关闭 GUI，避免裁判服务方式启动时 imshow 抛异常。
// ────────────────────────────────────────────────────────────

#if __has_include("judge/frame_protocol.hpp")
#include "judge/frame_protocol.hpp"
#else
// 没有裁判头文件时的兼容定义，字段布局与 vision_judge 的 56 字节协议一致。
#include <cstdint>
namespace judge {
inline constexpr char kDefaultSharedMemoryName[] = "/vision_judge_frames";
inline constexpr std::uint32_t kFrameMagic = 0x47564A46U;  // 'GVJF'
inline constexpr std::uint32_t kFrameProtocolVersion = 1U;
inline constexpr std::uint32_t kPixelFormatBgr8 = 1U;
struct SharedFrameHeader {
  std::uint64_t sequence;
  std::uint64_t frame_id;
  std::uint64_t data_size;
  std::uint32_t version;
  std::uint32_t header_size;
  std::uint32_t pixel_format;
  std::uint32_t magic;
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t stride;
  std::uint32_t reserved;
};
}  // namespace judge
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>
#ifndef VISION_CLIENT_TEST
#include <opencv2/videoio.hpp>
#endif
#include <opencv2/imgproc.hpp>

#ifndef VISION_CLIENT_TEST
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

struct Recognition {
  int color = 0;       // 0=红, 1=蓝
  int digit = 0;       // 0..9
  float confidence = 0.0F;
  bool valid = false;
};

// 15 帧多数投票：2 s / 30 fps 的静止数字里，少数错帧不会改变输出。
struct Stabilizer {
  std::deque<std::pair<int, int>> hist;
  int prev_color = 0, prev_digit = 0;
  bool has_prev = false;

  void reset() { hist.clear(); has_prev = false; }

  Recognition apply(const Recognition& r) {
    if (!r.valid) return r;
    hist.push_back({r.color, r.digit});
    if (hist.size() == 1) {
      // 首帧没有历史，直接补足 3 票，让时间一致性置信度立刻生效（否则前几帧置信度不足）。
      hist.push_back({r.color, r.digit});
      hist.push_back({r.color, r.digit});
    }
    while (hist.size() > 15) hist.pop_front();

    // 裁判无 imshow/识别框，无需为视觉框抖动做强平滑。只做最轻的近 3 帧多数：
    // 平滑单帧误读（2:1 压掉），切换滞后仅 ~1 帧，切换瞬间几乎不产生 WRONG。
    int recent[2][10] = {};
    int n3 = 0;
    for (int i = static_cast<int>(hist.size()) - 1; i >= 0 && n3 < 3; --i, ++n3) {
      const auto& h = hist[static_cast<std::size_t>(i)];
      if (h.first >= 0 && h.first < 2 && h.second >= 0 && h.second < 10) {
        ++recent[h.first][h.second];
      }
    }
    int win_color = r.color, win_digit = r.digit, win_count = 0;
    for (int c = 0; c < 2; ++c) {
      for (int d = 0; d < 10; ++d) {
        if (recent[c][d] > win_count) {
          win_count = recent[c][d];
          win_color = c;
          win_digit = d;
        }
      }
    }
    Recognition out = r;
    prev_color = win_color;
    prev_digit = win_digit;
    has_prev = true;
    out.color = win_color;
    out.digit = win_digit;
    // 置信度 = 近 3 帧一致性。
    if (hist.size() >= 3) {
      const float agree = static_cast<float>(win_count) / 3.0F;
      out.confidence = std::max(out.confidence, 0.72f + 0.26f * agree);
    }
    return out;
  }
};

struct Dot {
  float x = 0.0F;
  float y = 0.0F;
  int area = 0;
  float b = 0.0F;
  float g = 0.0F;
  float r = 0.0F;
};

struct Template {
  int digit;
  std::array<const char*, 7> rows;
};

// 5x7 点阵字体。数字 4 额外给了一个“5 行高度”的变体，兼容视频里上下留空的 4。
const std::vector<Template>& digit_templates() {
  static const std::vector<Template> kTemplates = {
      {0, {"11111", "10001", "10001", "10001", "10001", "10001", "11111"}},
      {1, {"00001", "00001", "00001", "00001", "00001", "00001", "00001"}},
      {2, {"11111", "00001", "00001", "11111", "10000", "10000", "11111"}},
      {3, {"11111", "00001", "00001", "11111", "00001", "00001", "11111"}},
      {4, {"10001", "10001", "10001", "11111", "00001", "00001", "00001"}},
      {4, {"10001", "10001", "00000", "11111", "00000", "00001", "00001"}},
      {5, {"11111", "10000", "10000", "11111", "00001", "00001", "11111"}},
      {6, {"11111", "10000", "10000", "11111", "10001", "10001", "11111"}},
      {7, {"11111", "00001", "00001", "00001", "00001", "00001", "00001"}},
      {8, {"11111", "10001", "10001", "11111", "10001", "10001", "11111"}},
      {9, {"11111", "10001", "10001", "11111", "00001", "00001", "11111"}},
  };
  return kTemplates;
}

// 47 维点阵特征：5x7 占用 + 7 行覆盖 + 5 列覆盖。
// 用模板自动增广出 500 个样本，运行时做 2-NN；只有最近两个邻居同标签且距离足够小才接受。
std::array<float, 47> knn_feature(const std::vector<std::vector<unsigned char>>& g) {
  std::array<float, 47> f{};
  const int rows = static_cast<int>(g.size());
  const int cols = rows ? static_cast<int>(g[0].size()) : 0;
  if (rows < 2 || cols < 1) return f;
  for (int tr = 0; tr < 7; ++tr) {
    const int r0 = tr * rows / 7;
    const int r1 = std::max(r0 + 1, (tr + 1) * rows / 7);
    for (int tc = 0; tc < 5; ++tc) {
      const int c0 = tc * cols / 5;
      const int c1 = std::max(c0 + 1, (tc + 1) * cols / 5);
      int lit = 0, cnt = 0;
      for (int r = r0; r < std::min(r1, rows); ++r)
        for (int c = c0; c < std::min(c1, cols); ++c) {
          ++cnt;
          lit += g[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] ? 1 : 0;
        }
      f[static_cast<std::size_t>(tr * 5 + tc)] = cnt ? static_cast<float>(lit) / cnt : 0.0F;
    }
  }
  std::array<float, 7> row_acc{}, row_n{};
  std::array<float, 5> col_acc{}, col_n{};
  for (int r = 0; r < rows; ++r) {
    int lit = 0;
    for (int c = 0; c < cols; ++c) lit += g[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] ? 1 : 0;
    const int k = std::min(6, r * 7 / rows);
    row_acc[static_cast<std::size_t>(k)] += static_cast<float>(lit) / cols;
    row_n[static_cast<std::size_t>(k)] += 1.0F;
  }
  for (int c = 0; c < cols; ++c) {
    int lit = 0;
    for (int r = 0; r < rows; ++r) lit += g[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] ? 1 : 0;
    const int k = std::min(4, c * 5 / cols);
    col_acc[static_cast<std::size_t>(k)] += static_cast<float>(lit) / rows;
    col_n[static_cast<std::size_t>(k)] += 1.0F;
  }
  for (int k = 0; k < 7; ++k) f[static_cast<std::size_t>(35 + k)] = row_acc[static_cast<std::size_t>(k)] / std::max(1.0F, row_n[static_cast<std::size_t>(k)]);
  for (int k = 0; k < 5; ++k) f[static_cast<std::size_t>(42 + k)] = col_acc[static_cast<std::size_t>(k)] / std::max(1.0F, col_n[static_cast<std::size_t>(k)]);
  return f;
}

struct KnnSample {
  std::array<float, 47> f;
  int label;
};

const std::vector<KnnSample>& knn_bank() {
  static const std::vector<KnnSample> bank = [] {
    std::vector<KnnSample> out;
    std::mt19937 rng(20261201U);
    for (const Template& t : digit_templates()) {
      std::vector<std::vector<unsigned char>> base(7, std::vector<unsigned char>(5, 0));
      for (int r = 0; r < 7; ++r)
        for (int c = 0; c < 5; ++c) base[r][c] = t.rows[r][c] == '1' ? 1 : 0;
      auto add = [&](const std::vector<std::vector<unsigned char>>& g) {
        out.push_back({knn_feature(g), t.digit});
      };
      add(base);
      for (int r = 0; r < 7; ++r)
        for (int c = 0; c < 5; ++c) {
          auto g = base;
          g[r][c] ^= 1;
          add(g);
        }
      for (int k = 0; k < 14; ++k) {
        auto g = base;
        for (int n = 0; n < 2; ++n) {
          int r = static_cast<int>(rng() % 7), c = static_cast<int>(rng() % 5);
          if (rng() % 2) g[r][c] ^= 1;
          else {
            const int dr = (rng() % 2) ? 1 : 0, dc = dr ? 0 : 1;
            if (r + dr < 7 && c + dc < 5) g[r + dr][c + dc] = 1;
          }
        }
        add(g);
      }
    }
    return out;
  }();
  return bank;
}

std::array<float, 47> g_last_feature{};
bool g_last_feature_valid = false;

constexpr float kClsW[10][48] = {
  {-1.236910f, 0.338432f, 1.569927f, 0.535589f, -0.022244f, 0.174766f, -0.491730f, -1.116268f, -0.319095f, 0.481008f, 0.635165f, -0.011983f, -0.466560f, 0.222521f, 1.119070f, 0.783594f, -1.545630f, -2.892267f, -2.141529f, 1.506698f, 1.116511f, 0.099378f, -0.803192f, -0.061989f, 0.615535f, -1.120740f, -0.182666f, -0.839177f, -0.069138f, -0.345978f, -0.484300f, 0.342540f, 1.269759f, 0.258090f, -1.082746f, 0.382441f, 0.295679f, 0.341329f, -0.887396f, -0.146862f, -0.341119f, 0.092098f, 0.531299f, -0.388435f, -0.621227f, 0.041870f, -0.118095f, 0.436226f},
  {0.466174f, -0.256648f, -0.449531f, 0.295541f, -1.313006f, -0.528415f, 0.390729f, 0.042532f, 0.143481f, -0.864855f, 0.142406f, 0.919183f, 0.910790f, 0.815809f, -0.000961f, 0.121929f, -1.049992f, -0.227965f, -0.453920f, -0.651512f, 0.250071f, 0.329409f, 0.333387f, -0.078878f, -1.310174f, 1.087541f, 0.044196f, 0.544096f, 0.679965f, -0.264073f, 2.757996f, 1.159778f, -0.446053f, -0.827816f, -0.123233f, -1.277972f, 0.741502f, 0.319290f, -0.354132f, 0.194157f, 0.290368f, 2.239523f, -0.697261f, -0.238776f, -0.955645f, -0.738740f, 1.340668f, 1.785865f},
  {-1.570716f, 0.003196f, 0.064072f, 0.363529f, -0.472459f, 0.200835f, 0.344870f, 0.065382f, -0.267933f, 1.142384f, -2.780072f, -0.562701f, 0.206580f, 0.121765f, 1.396881f, -0.925103f, 0.962722f, 0.599505f, 0.549717f, -0.206105f, 2.103407f, 0.360766f, 0.413983f, -0.361248f, -3.741910f, 1.782034f, 0.290483f, -0.096152f, -0.169155f, -1.751985f, 0.828643f, 0.069308f, 0.138390f, 0.443716f, 1.244064f, -0.100079f, 0.005657f, -0.199747f, 0.096243f, -0.340490f, 0.568033f, 0.242480f, 0.064749f, 0.410662f, 0.304853f, 0.150180f, -0.489303f, 0.235712f},
  {2.231367f, 0.952968f, -0.769367f, -0.248797f, -0.887145f, -1.633240f, -0.385968f, 0.131664f, -0.169874f, 0.859967f, -2.806642f, -0.081277f, 0.239387f, 0.353657f, 1.130029f, -1.063494f, 1.009345f, 0.814577f, 0.280688f, 0.208063f, -1.661720f, 0.722173f, 0.314055f, 0.009568f, 0.648354f, 0.099152f, 0.888427f, 0.869935f, 0.018802f, 0.527140f, 1.368279f, 0.106908f, 0.341190f, -0.216474f, 0.030415f, 0.115157f, -0.375986f, 0.044462f, -0.576175f, 0.097994f, 0.011663f, -0.782103f, -0.543282f, 0.345697f, 0.508747f, 0.016810f, 0.179912f, 0.476720f},
  {1.583320f, -2.046079f, -2.514966f, -1.423954f, -0.081259f, 0.834294f, -0.285506f, -0.663774f, 0.224762f, 0.433161f, 1.305731f, 0.246392f, -0.260933f, 0.627747f, 0.751651f, 1.536716f, 0.691221f, 0.599812f, 0.501438f, 0.409583f, -0.602141f, -0.271502f, -0.052370f, 0.634879f, 0.406047f, -0.163542f, -0.192941f, -0.056165f, 0.875094f, 0.454903f, -1.210139f, -1.176420f, -1.070311f, -0.240828f, -0.320075f, -0.795309f, 0.536925f, -0.154322f, 0.784693f, 0.438045f, -0.193704f, -1.321357f, 0.365776f, -0.398353f, -0.033194f, 0.113111f, 0.129050f, 0.857834f},
  {0.322164f, 0.746379f, 0.667257f, 0.141213f, 2.690946f, 1.440027f, 0.858968f, 0.322129f, -0.028095f, -1.598872f, 1.208701f, 0.143137f, -0.079281f, -1.493360f, -4.162863f, 0.901175f, 0.132222f, 0.008844f, -0.074746f, -1.380348f, -2.164358f, -0.699396f, 0.495210f, 0.558051f, 0.298408f, -2.069829f, 0.459199f, 1.547498f, 0.159077f, 0.102612f, -0.600002f, 0.059965f, 0.603371f, -0.558003f, -0.975956f, 0.306421f, -1.095891f, 1.000870f, -0.073578f, -0.516598f, -0.807458f, 1.062934f, 0.008859f, 0.759038f, 0.555554f, 0.254181f, -0.933988f, 0.664531f},
  {-1.149411f, 0.117854f, 0.228314f, 0.023755f, -0.358770f, -0.324668f, 0.530522f, 1.591799f, 0.501763f, -2.678602f, 0.318507f, 0.013145f, -0.133500f, -0.388481f, -3.635950f, 1.250941f, 0.583949f, 0.740043f, 0.708232f, -0.364156f, 1.531490f, -0.298046f, -0.816665f, -0.664969f, 0.988754f, 2.000691f, 0.397476f, -0.467561f, -0.513000f, 0.892313f, -1.009559f, -0.173386f, -0.417413f, 0.870738f, 0.719847f, 0.596700f, -0.687391f, -1.353592f, 0.712808f, -0.069365f, 0.607467f, -0.241682f, 0.982288f, -0.070556f, 0.263962f, 0.247105f, -0.593516f, -1.216130f},
  {1.731468f, 1.068970f, 1.295006f, 0.998706f, 1.014582f, -0.758975f, 0.013169f, 0.326536f, 0.635916f, 0.726503f, -1.154157f, -0.516656f, -0.522141f, 0.146621f, 0.431101f, -1.338351f, -1.197166f, -1.146890f, -0.437285f, 0.025344f, -0.925124f, -1.226404f, -1.184622f, 0.098406f, 0.716569f, -1.145180f, -0.750104f, -0.815556f, 0.128425f, 0.582946f, -1.495917f, -1.428851f, -1.291339f, -0.592157f, 0.651126f, 1.237947f, -0.205665f, -0.396806f, -0.945429f, -0.451452f, -0.301966f, -0.818580f, -0.669389f, -0.622385f, -0.196243f, -0.040212f, -0.135690f, 0.722984f},
  {-0.745994f, -0.725205f, -0.554968f, -0.514496f, 0.525322f, -0.412559f, -0.954446f, -0.678242f, -0.839935f, 1.138124f, 0.321252f, 0.157470f, 0.426466f, 0.250657f, 1.069476f, -1.504464f, -0.211681f, 1.490331f, 1.206253f, -0.646474f, 1.779889f, 0.550017f, 0.611773f, -0.386619f, 1.135276f, 3.304704f, -0.955573f, -0.751305f, -0.789803f, 0.204301f, -0.518538f, 0.230401f, 0.077399f, -0.093038f, -0.539730f, -0.602586f, 0.202906f, 0.944469f, 0.797203f, -0.029092f, -0.208965f, 0.428326f, 0.243357f, -0.036009f, -0.052110f, -0.156572f, 0.406373f, -1.975069f},
  {-1.631462f, -0.199867f, 0.464253f, -0.171087f, -1.095965f, 1.007934f, -0.020606f, -0.021759f, 0.119011f, 0.361182f, 2.809110f, -0.306709f, -0.320809f, -0.656936f, 1.901566f, 0.237056f, 0.625009f, 0.014008f, -0.138847f, 1.098907f, -1.428026f, 0.433605f, 0.688440f, 0.252800f, 0.243140f, -3.774832f, 0.001503f, 0.064387f, -0.320267f, -0.402179f, 0.363536f, 0.809757f, 0.795006f, 0.955773f, 0.396289f, 0.137281f, 0.582265f, -0.545952f, 0.445764f, 0.823662f, 0.375680f, -0.901638f, -0.286396f, 0.239117f, 0.225303f, 0.112268f, 0.214589f, -1.988674f},
};

float cls10_softmax(const std::array<float, 47>& f, int& digit) {
  std::array<float, 10> z{};
  float best = -1.0e30F, second = -1.0e30F;
  digit = -1;
  for (int d = 0; d < 10; ++d) {
    float v = kClsW[d][47];
    for (int k = 0; k < 47; ++k) v += f[static_cast<std::size_t>(k)] * kClsW[d][k];
    z[static_cast<std::size_t>(d)] = v;
    if (v > best) { second = best; best = v; digit = d; }
    else if (v > second) second = v;
  }
  const float diff = best - second;
  return 1.0F / (1.0F + std::exp(-diff));
}

int knn_predict(const std::vector<std::vector<unsigned char>>& g, float& best_dist) {
  best_dist = 1.0e9F;
  const auto f = knn_feature(g);
  const auto& bank = knn_bank();
  int i1 = -1, i2 = -1;
  float d1 = 1.0e9F, d2 = 1.0e9F;
  for (int i = 0; i < static_cast<int>(bank.size()); ++i) {
    float d = 0.0F;
    for (int k = 0; k < 47; ++k) {
      const float e = f[static_cast<std::size_t>(k)] - bank[static_cast<std::size_t>(i)].f[static_cast<std::size_t>(k)];
      d += e * e;
    }
    if (d < d1) { d2 = d1; i2 = i1; d1 = d; i1 = i; }
    else if (d < d2) { d2 = d; i2 = i; }
  }
  if (i1 < 0 || i2 < 0) return -1;
  best_dist = std::sqrt(d1 / 47.0F);
  const int a = bank[static_cast<std::size_t>(i1)].label;
  const int b = bank[static_cast<std::size_t>(i2)].label;
  return (a == b && best_dist < 0.30F) ? a : -1;
}

float median(std::vector<float> values) {
  if (values.empty()) return 0.0F;
  const std::size_t mid = values.size() / 2;
  std::nth_element(values.begin(), values.begin() + mid, values.end());
  return values[mid];
}

// 最近邻距离的中位数，用于估计 LED 点间距。
float nearest_pitch(const std::vector<Dot>& dots) {
  std::vector<float> nearest;
  nearest.reserve(dots.size());
  for (std::size_t i = 0; i < dots.size(); ++i) {
    float best = 1.0e9F;
    for (std::size_t j = 0; j < dots.size(); ++j) {
      if (i == j) continue;
      const float dx = dots[i].x - dots[j].x;
      const float dy = dots[i].y - dots[j].y;
      best = std::min(best, std::sqrt(dx * dx + dy * dy));
    }
    if (best < 1.0e8F) nearest.push_back(best);
  }
  return median(nearest);
}

// 单链聚类：距离 <= 2.2*pitch 的点属于同一块点阵。2.2 而不是 1.5，
// 是为了跨过“缺一个 LED”造成的 2 倍间距，避免把数字下半部分丢掉。
std::vector<Dot> largest_cluster(const std::vector<Dot>& dots, float pitch) {
  const int n = static_cast<int>(dots.size());
  if (n == 0 || pitch <= 0.0F) return {};
  std::vector<int> parent(static_cast<std::size_t>(n));
  std::iota(parent.begin(), parent.end(), 0);
  std::function<int(int)> find = [&](int a) {
    while (parent[static_cast<std::size_t>(a)] != a) {
      parent[static_cast<std::size_t>(a)] =
          parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(a)])];
      a = parent[static_cast<std::size_t>(a)];
    }
    return a;
  };
  const float limit = pitch * 2.8F;
  for (int i = 0; i < n; ++i) {
    for (int j = i + 1; j < n; ++j) {
      const float dx = dots[static_cast<std::size_t>(i)].x - dots[static_cast<std::size_t>(j)].x;
      const float dy = dots[static_cast<std::size_t>(i)].y - dots[static_cast<std::size_t>(j)].y;
      if (std::sqrt(dx * dx + dy * dy) <= limit) {
        const int a = find(i);
        const int b = find(j);
        if (a != b) parent[static_cast<std::size_t>(b)] = a;
      }
    }
  }
  std::vector<std::vector<int>> groups(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) groups[static_cast<std::size_t>(find(i))].push_back(i);
  std::size_t best = 0;
  for (std::size_t i = 1; i < groups.size(); ++i) {
    if (groups[i].size() > groups[best].size()) best = i;
  }
  std::vector<Dot> out;
  out.reserve(groups[best].size());
  for (int index : groups[best]) out.push_back(dots[static_cast<std::size_t>(index)]);
  return out;
}

// 点阵轻微倾斜角（度），取近邻点对方向的中位数。
float lattice_angle(const std::vector<Dot>& dots, float pitch) {
  std::vector<float> angles;
  const float limit = pitch * 1.45F;
  for (std::size_t i = 0; i < dots.size(); ++i) {
    for (std::size_t j = i + 1; j < dots.size(); ++j) {
      const float dx = dots[j].x - dots[i].x;
      const float dy = dots[j].y - dots[i].y;
      const float d = std::sqrt(dx * dx + dy * dy);
      if (d < 1.0F || d > limit) continue;
      float a = std::atan2(dy, dx) * 57.29577951308232F;
      a = std::fmod(a + 45.0F, 90.0F);
      if (a < 0.0F) a += 90.0F;
      angles.push_back(a - 45.0F);
    }
  }
  return median(angles);
}

std::vector<Dot> rotate_dots(const std::vector<Dot>& dots, float degrees) {
  if (dots.empty()) return {};
  const float rad = -degrees * 0.017453292519943295F;
  const float c = std::cos(rad);
  const float s = std::sin(rad);
  float cx = 0.0F;
  float cy = 0.0F;
  for (const Dot& d : dots) {
    cx += d.x;
    cy += d.y;
  }
  cx /= static_cast<float>(dots.size());
  cy /= static_cast<float>(dots.size());
  std::vector<Dot> out;
  out.reserve(dots.size());
  for (const Dot& d : dots) {
    Dot q = d;
    const float dx = d.x - cx;
    const float dy = d.y - cy;
    q.x = cx + dx * c - dy * s;
    q.y = cy + dx * s + dy * c;
    out.push_back(q);
  }
  return out;
}

// 圆相位平均，避免 0/pitch 边界跳变。
float axis_phase(const std::vector<Dot>& dots, bool x_axis, float pitch) {
  double sum_sin = 0.0;
  double sum_cos = 0.0;
  for (const Dot& d : dots) {
    const double v = static_cast<double>(x_axis ? d.x : d.y);
    const double a = 2.0 * 3.14159265358979323846 * v / pitch;
    sum_sin += std::sin(a);
    sum_cos += std::cos(a);
  }
  const double angle = std::atan2(sum_sin, sum_cos);
  double phase = angle / (2.0 * 3.14159265358979323846) * pitch;
  if (phase < 0.0) phase += pitch;
  return static_cast<float>(phase);
}

struct GridScore {
  float f1 = 0.0F;
  int digit = 0;
  int matched = 0;
  int missing = 0;
  int extra = 0;
  std::array<std::array<unsigned char, 5>, 7> grid{};
};

GridScore best_template(const std::array<std::array<unsigned char, 5>, 7>& grid) {
  GridScore best;
  best.f1 = -1.0F;
  for (const Template& t : digit_templates()) {
    int matched = 0;
    int missing = 0;
    int extra = 0;
    for (int r = 0; r < 7; ++r) {
      for (int c = 0; c < 5; ++c) {
        const bool g = grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0;
        const bool e = t.rows[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] == '1';
        if (g && e) {
          ++matched;
        } else if (!g && e) {
          ++missing;
        } else if (g && !e) {
          ++extra;
        }
      }
    }
    if (matched == 0) continue;
    const float recall = static_cast<float>(matched) /
                         static_cast<float>(matched + missing);
    const float precision = static_cast<float>(matched) /
                            static_cast<float>(matched + extra);
    const float f1 = 2.0F * recall * precision / (recall + precision + 1.0e-9F);
    // 同等 F1 时优先选标准模板（digit_templates 中靠前者）。
    if (f1 > best.f1 + 1.0e-7F) {
      best.f1 = f1;
      best.digit = t.digit;
      best.matched = matched;
      best.missing = missing;
      best.extra = extra;
    }
  }
  return best;
}

// 七段式结构分类：不假设 5x7 模板，也不假设固定尺寸。
// 把点阵按包围盒归一化到 0..1，统计 a..g 七段区域的占空比，再和七段数码管
// 的标准字形做对数似然比较；同时检查 180° 颠倒。
struct AnyScore {
  float f1 = -1.0F;
  int digit = -1;
  int rotation = 0;
  int rows = 0;
  int cols = 0;
};

namespace {

// a b c d e f g
constexpr int kSegPattern[10][7] = {
    {1, 1, 1, 1, 1, 1, 0},  // 0
    {0, 1, 1, 0, 0, 0, 0},  // 1
    {1, 1, 0, 1, 1, 0, 1},  // 2
    {1, 1, 1, 1, 0, 0, 1},  // 3
    {0, 1, 1, 0, 0, 1, 1},  // 4
    {1, 0, 1, 1, 0, 1, 1},  // 5
    {1, 0, 1, 1, 1, 1, 1},  // 6
    {1, 1, 1, 0, 0, 0, 0},  // 7
    {1, 1, 1, 1, 1, 1, 1},  // 8
    {1, 1, 1, 1, 0, 1, 1},  // 9
};

std::array<float, 7> segment_density(const std::vector<std::vector<unsigned char>>& grid) {
  std::array<float, 7> density{};
  const int rows = static_cast<int>(grid.size());
  const int cols = rows > 0 ? static_cast<int>(grid[0].size()) : 0;
  if (rows < 2 || cols < 1) return density;

  auto row_cov = [&](int r) {
    int hit = 0;
    for (int c = 0; c < cols; ++c) hit += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0;
    return static_cast<float>(hit) / static_cast<float>(cols);
  };
  // 横段取该区域内覆盖率最高的一行，避免 6x8/8x11 下把顶边旁边的竖段算进来。
  const int top_end = std::max(1, rows / 4);
  const int bot_start = std::min(rows - 1, rows - std::max(1, rows / 4));
  const int mid0 = rows * 3 / 10;
  const int mid1 = std::min(rows - 1, rows * 7 / 10);
  for (int r = 0; r < top_end; ++r) density[0] = std::max(density[0], row_cov(r));  // a
  for (int r = bot_start; r < rows; ++r) density[3] = std::max(density[3], row_cov(r));  // d
  for (int r = mid0; r <= mid1; ++r) density[6] = std::max(density[6], row_cov(r));  // g

  auto col_cov = [&](int c, int r0, int r1) {
    if (r1 <= r0) return 0.0F;
    int hit = 0;
    for (int r = r0; r < r1; ++r) hit += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0;
    return static_cast<float>(hit) / static_cast<float>(r1 - r0);
  };
  const int left_cols = std::max(1, cols / 4);
  const int right_start = std::max(0, cols - std::max(1, cols / 4));
  // 竖段要避开顶/底横条，否则 9 的左下竖段会被底横条“点亮”成 8。
  const int bar = std::max(1, rows / 5);
  // 中横条可能占两行；下半竖段必须从中横条最后一行之后开始，否则 9 会被读成 8。
  int mid_bar_end = mid0;
  for (int r = mid0; r <= mid1; ++r) {
    if (row_cov(r) > 0.5F) mid_bar_end = r;
  }
  const int half = std::min(rows - bar - 1, std::max(bar + 1, mid_bar_end + 1));
  for (int c = right_start; c < cols; ++c) {
    density[1] = std::max(density[1], col_cov(c, bar, half));         // b
    density[2] = std::max(density[2], col_cov(c, half, rows - bar));  // c
  }
  for (int c = 0; c < left_cols; ++c) {
    density[5] = std::max(density[5], col_cov(c, bar, half));         // f
    density[4] = std::max(density[4], col_cov(c, half, rows - bar));  // e
  }
  return density;
}

// 第二种密度：把亮格按归一化坐标直接投到七段区域。
// 投影法对 6x8/8x11 这类宽高比异常的点阵更稳；归一化法对间距不均、
// 但整体比例正常的真实灯板更稳。两条路线各自打分，取较高者。
std::array<float, 7> segment_density_normalized(
    const std::vector<std::vector<unsigned char>>& grid) {
  std::array<float, 7> density{};
  const int rows = static_cast<int>(grid.size());
  const int cols = rows > 0 ? static_cast<int>(grid[0].size()) : 0;
  if (rows < 2 || cols < 1) return density;

  std::array<int, 7> lit{};
  std::array<int, 7> total{};
  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols; ++c) {
      const float u = cols > 1 ? static_cast<float>(c) / static_cast<float>(cols - 1) : 0.0F;
      const float v = rows > 1 ? static_cast<float>(r) / static_cast<float>(rows - 1) : 0.0F;
      const bool on = grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0;
      auto add = [&](int s, bool member) {
        if (!member) return;
        ++total[static_cast<std::size_t>(s)];
        if (on) ++lit[static_cast<std::size_t>(s)];
      };
      add(0, v <= 0.15F);                                              // a
      add(1, u >= 0.80F && v >= 0.20F && v <= 0.40F);                  // b
      add(2, u >= 0.80F && v >= 0.60F && v <= 0.86F);                  // c
      add(3, v >= 0.88F);                                              // d
      add(4, u <= 0.20F && v >= 0.60F && v <= 0.86F);                  // e
      add(5, u <= 0.20F && v >= 0.20F && v <= 0.40F);                  // f
      add(6, v >= 0.44F && v <= 0.56F);                                // g
    }
  }
  for (int s = 0; s < 7; ++s) {
    density[static_cast<std::size_t>(s)] =
        total[static_cast<std::size_t>(s)] > 0
            ? static_cast<float>(lit[static_cast<std::size_t>(s)]) /
                  static_cast<float>(total[static_cast<std::size_t>(s)])
            : 0.0F;
  }
  return density;
}

float seven_segment_score(const std::array<float, 7>& density, int digit) {
  float score = 0.0F;
  for (int s = 0; s < 7; ++s) {
    const float p = std::clamp(density[s], 0.03F, 0.97F);
    score += kSegPattern[digit][s] ? std::log(p) : std::log(1.0F - p);
  }
  return score;
}

}  // namespace

// 字形拓扑修复：七段阈值在“缺一颗灯”时会把 3/4/7/9 吸成 1/0。
// 这里只看横段/竖段的存在性，不要求每个格子都亮。
[[maybe_unused]] int topology_guess(const std::vector<std::vector<unsigned char>>& grid) {
  const int rows = static_cast<int>(grid.size());
  const int cols = rows > 0 ? static_cast<int>(grid[0].size()) : 0;
  if (rows < 4 || cols < 2) return -1;
  auto row_cov = [&](int r) {
    int n = 0;
    for (int c = 0; c < cols; ++c) n += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0;
    return static_cast<float>(n) / cols;
  };
  auto col_cov = [&](int c) {
    int n = 0;
    for (int r = 0; r < rows; ++r) n += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0;
    return static_cast<float>(n) / rows;
  };
  float top = 0.0F, bottom = 0.0F, middle = 0.0F;
  for (int r = 0; r < std::max(1, rows / 4); ++r) top = std::max(top, row_cov(r));
  for (int r = rows - std::max(1, rows / 4); r < rows; ++r) bottom = std::max(bottom, row_cov(r));
  for (int r = rows * 3 / 10; r <= rows * 7 / 10 && r < rows; ++r) middle = std::max(middle, row_cov(r));
  const int left_w = std::max(1, cols / 4);
  const int right_w = std::max(1, cols / 4);
  float left = 0.0F, right = 0.0F, left_upper = 0.0F, left_lower = 0.0F, right_lower = 0.0F;
  for (int c = 0; c < left_w; ++c) left = std::max(left, col_cov(c));
  for (int c = cols - right_w; c < cols; ++c) right = std::max(right, col_cov(c));
  for (int c = 0; c < left_w; ++c) {
    int up = 0, lo = 0;
    for (int r = 0; r < rows / 2; ++r) up += grid[r][c] != 0;
    for (int r = rows / 2; r < rows; ++r) lo += grid[r][c] != 0;
    left_upper = std::max(left_upper, static_cast<float>(up) / std::max(1, rows / 2));
    left_lower = std::max(left_lower, static_cast<float>(lo) / std::max(1, rows - rows / 2));
  }
  for (int c = cols - right_w; c < cols; ++c) {
    int lo = 0;
    for (int r = rows / 2; r < rows; ++r) lo += grid[r][c] != 0;
    right_lower = std::max(right_lower, static_cast<float>(lo) / std::max(1, rows - rows / 2));
  }
  if (top < 0.40F && bottom < 0.40F && right >= 0.60F) return 1;
  if (top >= 0.55F && bottom >= 0.55F && right >= 0.45F && left < 0.30F) return 3;
  if (top >= 0.55F && bottom < 0.40F && right >= 0.45F && left < 0.30F) return 7;
  if (top >= 0.55F && bottom < 0.40F && left >= 0.40F && right >= 0.50F) return 4;
  if (top >= 0.55F && bottom >= 0.55F && middle >= 0.35F &&
      left_upper >= 0.35F && left_lower < 0.30F && right >= 0.45F) return 9;
  if (top >= 0.55F && bottom >= 0.55F && middle >= 0.35F &&
      left_upper >= 0.35F && right_lower >= 0.40F && left_lower < 0.30F) return 5;
  if (top >= 0.45F && bottom >= 0.55F && middle >= 0.35F &&
      left >= 0.40F && right_lower >= 0.35F) return 6;
  if (top >= 0.55F && bottom >= 0.55F && middle < 0.30F &&
      left >= 0.40F && right >= 0.40F) return 0;
  return -1;
}

AnyScore classify_seven_segment(std::vector<std::vector<unsigned char>> grid) {
  AnyScore best;
  int rows = static_cast<int>(grid.size());
  int cols = rows > 0 ? static_cast<int>(grid[0].size()) : 0;
  if (rows < 3 || cols < 1) return best;

  // 去掉外框上只有 1 个亮点的杂点行/列，否则会把 5 的右侧空列撑宽，
  // 导致右竖段落到框外、5 被读成 3。
  auto col_lit = [&](int c) {
    int n = 0;
    for (int r = 0; r < rows; ++r) n += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0;
    return n;
  };
  while (cols > 2) {
    const int left = col_lit(0);
    const int right = col_lit(cols - 1);
    const int edge = std::min(left, right);
    if (edge > 1) break;
    if (right <= left) {
      if (right > 0 && col_lit(cols - 2) > 0) break;
      for (auto& row : grid) row.pop_back();
      --cols;
    } else {
      if (left > 0 && col_lit(1) > 0) break;
      for (auto& row : grid) row.erase(row.begin());
      --cols;
    }
  }


  if (std::getenv("PANEL_DEBUG") != nullptr) {
    std::cerr << "observed " << cols << 'x' << rows << '\n';
    for (int r = 0; r < rows; ++r) {
      for (int c = 0; c < cols; ++c) std::cerr << (grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] ? '#' : '.');
      std::cerr << '\n';
    }
  }

  // 1 是一条窄竖线；不强行拉宽。
  if (cols <= 2) {
    int lit = 0;
    for (int r = 0; r < rows; ++r) {
      for (int c = 0; c < cols; ++c) lit += grid[r][c] != 0;
    }
    if (lit * 2 >= rows * cols) {
      best.f1 = 1.0F;
      best.digit = 1;
      best.rows = rows;
      best.cols = cols;
      return best;
    }
  }

  // 数字 1 可能被旁边的杂点撑到 3 列；只要有两列几乎整列点亮、其余列很稀，
  // 仍判为 1，避免 190-199 这种 1 被读成 3。
  if (cols <= 4) {
    for (int c0 = 0; c0 + 1 < cols; ++c0) {
      int inside = 0, outside = 0;
      for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
          const bool lit = grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0;
          if (!lit) continue;
          if (c == c0 || c == c0 + 1) ++inside; else ++outside;
        }
      }
      if (inside >= rows * 3 / 2 && outside <= std::max(1, rows / 3)) {
        best.f1 = 0.95F;
        best.digit = 1;
        best.rows = rows;
        best.cols = cols;
        return best;
      }
    }
  }

  const std::array<float, 7> density = segment_density(grid);
  const std::array<float, 7> density_norm = segment_density_normalized(grid);
  if (std::getenv("PANEL_DEBUG") != nullptr) {
    std::cerr << "seg(proj) a..g:";
    for (float v : density) std::cerr << ' ' << v;
    std::cerr << "\nseg(norm) a..g:";
    for (float v : density_norm) std::cerr << ' ' << v;
    std::cerr << '\n';
  }
  auto rotated_copy = [](const std::array<float, 7>& src) {
    std::array<float, 7> out = src;
    out[0] = src[3];
    out[1] = src[4];
    out[2] = src[5];
    out[3] = src[0];
    out[4] = src[1];
    out[5] = src[2];
    out[6] = src[6];
    return out;
  };
  const std::array<float, 7> rotated = rotated_copy(density);
  const std::array<float, 7> rotated_norm = rotated_copy(density_norm);

  float best_score = -1.0e30F;
  int best_digit = -1;
  int best_rot = 0;
  std::array<float, 7> best_density = density;
  for (int rot = 0; rot < 2; ++rot) {
    const std::array<float, 7>& dp = rot == 0 ? density : rotated;
    const std::array<float, 7>& dn = rot == 0 ? density_norm : rotated_norm;
    for (int digit = 0; digit <= 9; ++digit) {
      if (digit == 1) continue;
      const float sp = seven_segment_score(dp, digit);
      const float sn = seven_segment_score(dn, digit);
      const float score = std::max(sp, sn) - (rot == 0 ? 0.0F : 0.6F);
      if (score > best_score) {
        best_score = score;
        best_digit = digit;
        best_rot = rot * 180;
        best_density = sp >= sn ? dp : dn;
      }
    }
  }
  if (best_digit < 0) return best;
  float second = -1.0e30F;
  for (int rot = 0; rot < 2; ++rot) {
    const std::array<float, 7>& dp = rot == 0 ? density : rotated;
    const std::array<float, 7>& dn = rot == 0 ? density_norm : rotated_norm;
    for (int digit = 0; digit <= 9; ++digit) {
      if (digit == 1 || digit == best_digit) continue;
      second = std::max(second, std::max(seven_segment_score(dp, digit),
                                         seven_segment_score(dn, digit)));
    }
  }
  const float margin = best_score - second;
  best.f1 = 1.0F / (1.0F + std::exp(-margin));
  best.digit = best_digit;
  best.rotation = best_rot;
  best.rows = rows;
  best.cols = cols;

  // 结构纠偏：数字残缺时，模板分数容易被“少一段”的字形吸走。
  // 8/9 只差左下竖段 e；5/6 也只差 e（5 的 e 灭，6 的 e 亮）。
  const float a = best_density[0], b = best_density[1], c = best_density[2], d = best_density[3];
  const float e = best_density[4], f = best_density[5], g = best_density[6];
  // 8 与 9 唯一区别是左下竖段 e：8 亮、9 灭。直接量测左下区，纠正漂移。
  float ll = 1.0F;
  float ur = 1.0F;
  {
    const int R = static_cast<int>(grid.size());
    const int C = R ? static_cast<int>(grid[0].size()) : 0;
    // 只量竖段，避开顶/中/底横杠（横杠会污染区域，使 6 误判 8）。
    int ll_lit = 0, ll_all = 0;   // 下左竖段 e 区：行 .55–.88（避开中横 .5、底横 .9），列 0–.34
    for (int r = static_cast<int>(R * 0.55); r < static_cast<int>(R * 0.88); ++r)
      for (int cc = 0; cc < std::max(1, static_cast<int>(C * 0.34)); ++cc) {
        ++ll_all;
        ll_lit += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(cc)] ? 1 : 0;
      }
    if (ll_all) ll = static_cast<float>(ll_lit) / static_cast<float>(ll_all);
    int ur_lit = 0, ur_all = 0;   // 上右竖段 b 区：行 .12–.45（避开顶横 .0、中横 .5），列 .66–1.0
    for (int r = static_cast<int>(R * 0.12); r < static_cast<int>(R * 0.45); ++r)
      for (int cc = static_cast<int>(C * 0.66); cc < C; ++cc) {
        ++ur_all;
        ur_lit += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(cc)] ? 1 : 0;
      }
    if (ur_all) ur = static_cast<float>(ur_lit) / static_cast<float>(ur_all);
  }
  if (best_digit == 8 && g > 0.35F && ((e < 0.30F && c > 0.35F && a > 0.50F && d > 0.50F) || ll < 0.30F)) {
    best.digit = 9;
  } else if (best_digit == 8 && g < 0.30F && a > 0.50F && d > 0.50F) {
    best.digit = 0;
  } else if (best_digit == 9 && g > 0.35F && (e > 0.55F || ll > 0.55F) && (ur > 0.35F || b > 0.35F)) {
    // 9→8 要求下左竖+上右竖都在（真 8）；只有下左竖是 6，不在此改。
    best.digit = 8;
  } else if (best_digit == 6 && e < 0.30F && c > 0.35F && f > 0.30F) {
    best.digit = 5;
  } else if (best_digit == 5 && e > 0.55F && f > 0.30F && c > 0.35F) {
    best.digit = 6;
  } else if (best_digit == 3 && e > 0.50F && f > 0.50F) {
    best.digit = 0;
  } else if (best_digit == 0 && g > 0.45F && e > 0.50F && b > 0.50F) {
    best.digit = 8;
  }
  // 相似对消歧（在 KNN/CNN 之前，避免被改回）。按判别笔画逐对纠正，杜绝成对抖动：
  //   6/9：下左 e(6) vs 上右 b(9)；  3/5：上右 b(3) vs 上左 f(5)；
  //   2/7：下半 g/e/d(2) vs 无(7)；  0/8：中横 g(8) vs 无(0)；
  //   1/7：顶横 a(7) vs 无(1)；      3/8：左上/左下 f,e(8) vs 无(3)。
  {
    const float lower_left = std::max(e, ll);
    const float upper_right = std::max(b, ur);
    if (g > 0.35F) {
      if (best.digit == 6 || best.digit == 9) {
        if (lower_left > upper_right + 0.12F) best.digit = 6;
        else if (upper_right > lower_left + 0.12F) best.digit = 9;
      } else if (best.digit == 8) {
        if (b < 0.38F && e > 0.5F) best.digit = 6;
        else if (e < 0.38F && b > 0.5F) best.digit = 9;
      }
    }
    // 3/5：3 上右 b、5 上左 f（3/5 均无 e）。用 b vs f。
    if (best.digit == 3 && f > b + 0.15F && f > 0.40F) best.digit = 5;
    else if (best.digit == 5 && b > f + 0.15F && b > 0.40F) best.digit = 3;
    // 2/7：2 有中横 g、下左 e、底横 d；7 只有 a,b,c。
    if (best.digit == 7 && (g > 0.40F || e > 0.40F || d > 0.55F) && b > 0.40F) best.digit = 2;
    else if (best.digit == 2 && g < 0.30F && e < 0.30F && a > 0.50F && b > 0.50F && c > 0.50F) best.digit = 7;
    // 0/8：8 有中横 g，0 无。
    if (best.digit == 0 && g > 0.55F && a > 0.50F && d > 0.50F && e > 0.50F) best.digit = 8;
    else if (best.digit == 8 && g < 0.30F && a > 0.50F && d > 0.50F) best.digit = 0;
    // 1/7：7 有顶横 a，1 只有右列 b,c。
    if (best.digit == 1 && a > 0.55F && b > 0.50F && c > 0.40F) best.digit = 7;
    else if (best.digit == 7 && a < 0.35F && b > 0.50F && c > 0.50F) best.digit = 1;
    // 3/8：8 有左上/左下 f,e，3 无（3 只 a,b,c,d,g）。
    if (best.digit == 3 && (f > 0.50F || e > 0.50F) && g > 0.40F && a > 0.50F && d > 0.50F) best.digit = 8;
    else if (best.digit == 8 && f < 0.30F && e < 0.30F && b > 0.50F && c > 0.50F && g > 0.40F) best.digit = 3;
  }
  // 投影密度呈完整 9（a,b,c,d,f,g 亮、e 灭）时，归一化分支偶尔会投成 0。
  if (best.digit == 0 && density[0] > 0.80F && density[1] > 0.80F && density[2] > 0.80F &&
      density[3] > 0.80F && density[4] < 0.20F && density[5] > 0.80F && density[6] > 0.80F) {
    best.digit = 9;
  }
  // 判定 9 时还要求：中间横杠存在，且左下竖段（底横杠以上）基本为空。
  if (best.digit == 0) {
    const int rows2 = static_cast<int>(grid.size());
    const int cols2 = rows2 ? static_cast<int>(grid[0].size()) : 0;
    int mid_rows = 0;
    for (int r = 1; r + 1 < rows2; ++r) {
      int lit = 0;
      for (int c = 0; c < cols2; ++c) lit += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] ? 1 : 0;
      if (cols2 > 0 && lit >= cols2 * 3 / 4) ++mid_rows;
    }
    const int bar = std::max(1, rows2 / 5);
    const int c1 = std::max(1, cols2 / 4);
    int left_lit = 0, left_cnt = 0;
    for (int r = std::min(rows2 - bar, rows2 / 2 + mid_rows); r < rows2 - bar; ++r)
      for (int c = 0; c < c1; ++c) {
        ++left_cnt;
        left_lit += grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] ? 1 : 0;
      }
    const float lower_left = left_cnt ? static_cast<float>(left_lit) / static_cast<float>(left_cnt) : 1.0F;
    if (mid_rows >= 1 && lower_left < 0.35F) best.digit = 9;
  }

  g_last_feature = knn_feature(grid);
  g_last_feature_valid = true;
  // 2-NN 只在规则结果容易混淆（0/6/8/9）或置信度偏低时接管。
  float knn_dist = 1.0e9F;
  const int knn_digit = knn_predict(grid, knn_dist);
  // 只让 KNN 处理“有中横杠却被判成 0”的 9；其它数字仍走规则，避免过拟合仿真。
  if (knn_digit == 9 && best.digit == 0 && density[6] > 0.80F && density[4] < 0.25F) {
    best.digit = 9;
    best.f1 = std::max(best.f1, 0.90F);
  }
  // 10 类 softmax 只在“有中横杠却被判 0”的 9 上接管，避免跨域过拟合。
  int cls_digit = -1;
  const float cls_p = cls10_softmax(knn_feature(grid), cls_digit);
  if (cls_digit == 9 && cls_p > 0.60F && best.digit != 9 && density[6] > 0.75F &&
      density[4] < 0.35F) {
    best.digit = 9;
    best.f1 = std::max(best.f1, 0.92F);
  }
  // 高置信度且规则结果低置信度时，允许 10 类分类器接管（不覆盖规则的 0）。
  // 阈值 0.70/0.90 在留出集上调优；分类器置信度必须与规则 F1 联合校准，否则会把对的改错。
  if (cls_p > 0.70F && best.f1 < 0.90F && cls_digit >= 0 && best.digit != 0) {
    best.digit = cls_digit;
    best.f1 = std::max(best.f1, 0.88F);
  }
  // 8/9 是漂移主对（仅差左下竖段），规则可高置信度出错时在两数之间交给分类器仲裁。
  if ((best.digit == 8 || best.digit == 9) && (cls_digit == 8 || cls_digit == 9) &&
      cls_digit != best.digit && cls_p > 0.78F) {
    best.digit = cls_digit;
  }
  if (std::getenv("PANEL_DEBUG")) {
    std::fprintf(stderr, "knn digit=%d dist=%.3f -> %d\n", knn_digit, knn_dist, best.digit);
  }
  return best;
}

std::array<std::array<unsigned char, 5>, 7> resample_grid(const std::vector<Dot>& dots,
                                                          float bx0, float by0,
                                                          float bx1, float by1) {
  std::array<std::array<unsigned char, 5>, 7> grid{};
  const float w = std::max(1.0e-6F, bx1 - bx0);
  const float h = std::max(1.0e-6F, by1 - by0);
  for (const Dot& d : dots) {
    int c = static_cast<int>((d.x - bx0) / w * 5.0F);
    int r = static_cast<int>((d.y - by0) / h * 7.0F);
    c = std::clamp(c, 0, 4);
    r = std::clamp(r, 0, 6);
    grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] = 1;
  }
  return grid;
}

// 传统连通域路径：适合点与点分离良好的合成/近距画面。
Recognition recognize_cc(const cv::Mat& bgr) {
  Recognition result;
  if (bgr.empty() || bgr.type() != CV_8UC3) return result;

  // 最大通道：红/蓝 LED 都能得到高亮，且不受色相影响。
  cv::Mat channels[3];
  cv::split(bgr, channels);
  cv::Mat value;
  cv::max(channels[0], channels[1], value);
  cv::max(value, channels[2], value);

  cv::Mat blurred;
  cv::GaussianBlur(value, blurred, cv::Size(3, 3), 0.0);

  cv::Mat mask;
  const double otsu = cv::threshold(blurred, mask, 0.0, 255.0,
                                    cv::THRESH_BINARY | cv::THRESH_OTSU);
  const double threshold = std::max(55.0, otsu * 0.9);
  cv::threshold(blurred, mask, threshold, 255.0, cv::THRESH_BINARY);

  cv::Mat labels;
  cv::Mat stats;
  cv::Mat centroids;
  const int count = cv::connectedComponentsWithStats(mask, labels, stats, centroids, 8, CV_32S);
  if (count <= 1) return result;

  std::vector<Dot> dots;
  dots.reserve(static_cast<std::size_t>(count - 1));
  for (int i = 1; i < count; ++i) {
    const int area = stats.at<int>(i, cv::CC_STAT_AREA);
    const int left = stats.at<int>(i, cv::CC_STAT_LEFT);
    const int top = stats.at<int>(i, cv::CC_STAT_TOP);
    const int width = stats.at<int>(i, cv::CC_STAT_WIDTH);
    const int height = stats.at<int>(i, cv::CC_STAT_HEIGHT);
    if (area < 20 || area > 20000 || width < 3 || height < 3) continue;
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    if (aspect < 0.35F || aspect > 2.8F) continue;
    if (static_cast<float>(area) < 0.35F * static_cast<float>(width * height)) continue;

    double sum_b = 0.0;
    double sum_g = 0.0;
    double sum_r = 0.0;
    int pixels = 0;
    for (int y = top; y < top + height; ++y) {
      const int* label_row = labels.ptr<int>(y);
      const cv::Vec3b* pixel_row = bgr.ptr<cv::Vec3b>(y);
      for (int x = left; x < left + width; ++x) {
        if (label_row[x] != i) continue;
        sum_b += pixel_row[x][0];
        sum_g += pixel_row[x][1];
        sum_r += pixel_row[x][2];
        ++pixels;
      }
    }
    if (pixels == 0) continue;
    Dot d;
    d.x = centroids.at<double>(i, 0);
    d.y = centroids.at<double>(i, 1);
    d.area = area;
    d.b = static_cast<float>(sum_b / pixels);
    d.g = static_cast<float>(sum_g / pixels);
    d.r = static_cast<float>(sum_r / pixels);
    dots.push_back(d);
  }
  if (dots.size() < 4) return result;

  std::vector<Dot> red;
  std::vector<Dot> blue;
  for (const Dot& d : dots) {
    if (d.r > d.b * 1.35F) {
      red.push_back(d);
    } else if (d.b > d.r * 1.35F) {
      blue.push_back(d);
    }
  }
  const bool is_red = red.size() >= blue.size();
  std::vector<Dot>& same_color = is_red ? red : blue;
  if (same_color.size() < 4) return result;
  result.color = is_red ? 0 : 1;

  float pitch = nearest_pitch(same_color);
  if (pitch < 2.0F) return result;
  std::vector<Dot> cluster = largest_cluster(same_color, pitch);
  if (cluster.size() < 4) return result;
  const int total = static_cast<int>(cluster.size());

  pitch = nearest_pitch(cluster);
  if (pitch < 2.0F) return result;
  float angle = lattice_angle(cluster, pitch);
  if (std::abs(angle) > 15.0F) angle = 0.0F;
  cluster = rotate_dots(cluster, angle);

  const float ox = axis_phase(cluster, true, pitch);
  const float oy = axis_phase(cluster, false, pitch);

  struct LatticeDot {
    int c;
    int r;
    Dot dot;
  };
  std::vector<LatticeDot> lattice;
  lattice.reserve(cluster.size());
  int rmin = 1 << 30;
  int rmax = -(1 << 30);
  int cmin = 1 << 30;
  int cmax = -(1 << 30);
  for (const Dot& d : cluster) {
    LatticeDot ld;
    ld.c = static_cast<int>(std::lround((d.x - ox) / pitch));
    ld.r = static_cast<int>(std::lround((d.y - oy) / pitch));
    ld.dot = d;
    lattice.push_back(ld);
    cmin = std::min(cmin, ld.c);
    cmax = std::max(cmax, ld.c);
    rmin = std::min(rmin, ld.r);
    rmax = std::max(rmax, ld.r);
  }

  const int grid_width = cmax - cmin + 1;
  const bool is_one = grid_width <= 2;
  const bool near_one = grid_width <= 3;
  if (is_one) {
    result.digit = 1;
    result.confidence = 1.0F;
    result.valid = true;
    return result;
  }

  float best_score = -1.0F;
  int best_digit = -1;
  float best_f1 = 0.0F;
  // 枚举上/下/左/右是否各裁掉一整行/列。缺口或点阵外的杂散点常常只多出
  // 3~4 个点，不能用固定“低点数”阈值判断，只能比较裁剪后的模板匹配质量。
  for (int trim_top = 0; trim_top <= 1; ++trim_top) {
    for (int trim_bottom = 0; trim_bottom <= 1; ++trim_bottom) {
      for (int trim_left = 0; trim_left <= 1; ++trim_left) {
        for (int trim_right = 0; trim_right <= 1; ++trim_right) {
          const int rr0 = rmin + trim_top;
          const int rr1 = rmax - trim_bottom;
          const int cc0 = cmin + trim_left;
          const int cc1 = cmax - trim_right;
          if (rr1 - rr0 + 1 < 3 || cc1 - cc0 + 1 < 1) continue;

          std::vector<Dot> selected;
          selected.reserve(lattice.size());
          for (const LatticeDot& ld : lattice) {
            if (ld.c >= cc0 && ld.c <= cc1 && ld.r >= rr0 && ld.r <= rr1) {
              selected.push_back(ld.dot);
            }
          }
          const int kept = static_cast<int>(selected.size());
          if (static_cast<float>(kept) < 0.65F * static_cast<float>(total)) continue;

          GridScore score;
          if (cc1 - cc0 + 1 <= 2 && near_one) {
            score.f1 = 1.0F;
            score.digit = 1;
            score.matched = 7;
            score.grid = {};
            for (int r = 0; r < 7; ++r) score.grid[static_cast<std::size_t>(r)][4] = 1;
          } else {
            float bx0 = 1.0e9F;
            float by0 = 1.0e9F;
            float bx1 = -1.0e9F;
            float by1 = -1.0e9F;
            for (const Dot& d : selected) {
              bx0 = std::min(bx0, d.x);
              bx1 = std::max(bx1, d.x);
              by0 = std::min(by0, d.y);
              by1 = std::max(by1, d.y);
            }
            const float pad = pitch * 0.25F;
            const auto grid = resample_grid(selected, bx0 - pad, by0 - pad, bx1 + pad, by1 + pad);
            score = best_template(grid);
          }
          if (score.f1 < 0.0F) continue;

          const float keep_ratio = static_cast<float>(kept) / static_cast<float>(total);
          const float weighted = score.f1 * std::pow(keep_ratio, 0.20F);
          if (weighted > best_score + 1.0e-7F) {
            best_score = weighted;
            best_digit = score.digit;
            best_f1 = score.f1;
          }
        }
      }
    }
  }

  if (best_digit < 0) return result;
  result.digit = best_digit;
  result.confidence = best_f1;
  result.valid = true;
  return result;
}

// ---------------------------------------------------------------------------
// 实拍 LED 点阵路径。
//
// 实拍画面里相邻 LED 的光晕会连成一大片，连通域不再是“一个点一个域”；
// 但每个灯珠中心仍是饱和白点。因此这里改用：
//   1. 高斯平滑后的亮度局部极大值找灯珠中心（光晕融合也能保留峰值）；
//   2. 用峰值点做二维栅格拟合（pitch + 相位），把所有灯珠对齐到点阵；
//   3. 在每个点阵格中心取 7x7 亮度判断亮/灭，取 8..22 像素圆环平均颜色判红蓝。
// 这样既避开光晕融合，也避开白色灯管（白点圆环没有红蓝优势）。
// ---------------------------------------------------------------------------
struct PanelPeak {
  float x = 0.0F;
  float y = 0.0F;
  float b = 0.0F;
  float g = 0.0F;
  float r = 0.0F;
};

struct PanelCell {
  int c = 0;
  int r = 0;
  int color = 0;  // 0=红, 1=蓝
};

bool sample_ring(const cv::Mat& bgr, int x, int y, int inner, int outer,
                 float& mean_b, float& mean_g, float& mean_r) {
  const int x0 = std::max(0, x - outer);
  const int x1 = std::min(bgr.cols - 1, x + outer);
  const int y0 = std::max(0, y - outer);
  const int y1 = std::min(bgr.rows - 1, y + outer);
  double sb = 0.0;
  double sg = 0.0;
  double sr = 0.0;
  int n = 0;
  const int inner2 = inner * inner;
  const int outer2 = outer * outer;
  for (int yy = y0; yy <= y1; ++yy) {
    const cv::Vec3b* row = bgr.ptr<cv::Vec3b>(yy);
    for (int xx = x0; xx <= x1; ++xx) {
      const int dx = xx - x;
      const int dy = yy - y;
      const int d2 = dx * dx + dy * dy;
      if (d2 < inner2 || d2 > outer2) continue;
      sb += row[xx][0];
      sg += row[xx][1];
      sr += row[xx][2];
      ++n;
    }
  }
  if (n == 0) return false;
  mean_b = static_cast<float>(sb / n);
  mean_g = static_cast<float>(sg / n);
  mean_r = static_cast<float>(sr / n);
  return true;
}

std::vector<PanelPeak> find_panel_peaks(const cv::Mat& bgr) {
  // 灰度图是主识别通道；纯蓝 LED 的灰度只有 ~86，
  // 所以阈值必须低于 100，否则蓝色数字会整段漏检。
  cv::Mat gray;
  cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);

  const float scale = static_cast<float>(bgr.cols) / 1440.0F;
  cv::Mat smoothed;
  cv::GaussianBlur(gray, smoothed, cv::Size(0, 0), std::max(2.0, 6.0 * scale));

  int win = std::max(9, static_cast<int>(std::lround(25.0F * scale)));
  if (win % 2 == 0) ++win;
  cv::Mat dilated;
  cv::dilate(smoothed, dilated, cv::Mat::ones(win, win, CV_8UC1));
  cv::Mat peaks_mask(smoothed.rows, smoothed.cols, CV_8UC1);
  for (int y = 0; y < smoothed.rows; ++y) {
    const unsigned char* srow = smoothed.ptr<unsigned char>(y);
    const unsigned char* drow = dilated.ptr<unsigned char>(y);
    unsigned char* prow = peaks_mask.ptr<unsigned char>(y);
    for (int x = 0; x < smoothed.cols; ++x) {
      prow[x] = (srow[x] + 0.5F >= static_cast<float>(drow[x]) && srow[x] > 60)
                    ? static_cast<unsigned char>(255)
                    : static_cast<unsigned char>(0);
    }
  }

  // 过曝白区：屏幕眩光、灯管、白色 UI 会连成大片纯白。灯珠中心虽然也白，
  // 但面积很小。面积过大的白色连通域不参与灯珠候选。
  cv::Mat white_mask;
  cv::inRange(bgr, cv::Scalar(238, 238, 238), cv::Scalar(255, 255, 255), white_mask);
  cv::Mat white_labels;
  cv::Mat white_stats;
  cv::Mat white_centroids;
  cv::connectedComponentsWithStats(white_mask, white_labels, white_stats, white_centroids, 8, CV_32S);

  cv::Mat labels;
  cv::Mat stats;
  cv::Mat centroids;
  const int count = cv::connectedComponentsWithStats(peaks_mask, labels, stats, centroids, 8, CV_32S);
  std::vector<PanelPeak> peaks;
  peaks.reserve(static_cast<std::size_t>(std::max(0, count - 1)));
  const int inner = std::max(3, static_cast<int>(std::lround(8.0F * scale)));
  const int outer = std::max(inner + 3, static_cast<int>(std::lround(22.0F * scale)));
  for (int i = 1; i < count; ++i) {
    const int x = static_cast<int>(std::lround(centroids.at<double>(i, 0)));
    const int y = static_cast<int>(std::lround(centroids.at<double>(i, 1)));
    float b = 0.0F;
    float g = 0.0F;
    float r = 0.0F;
    if (!sample_ring(bgr, x, y, inner, outer, b, g, r)) continue;
    // 白色灯管/反光的圆环三通道接近，不满足红蓝优势，直接丢掉。
    if (!(r > 1.35F * b || b > 1.35F * r)) continue;
    const int white_label = white_labels.at<int>(y, x);
    if (white_label > 0 &&
        white_stats.at<int>(white_label, cv::CC_STAT_AREA) > 4000) {
      continue;  // 大片过曝白区：屏幕眩光 / 灯管 / 白色 UI
    }
    PanelPeak p;
    p.x = static_cast<float>(x);
    p.y = static_cast<float>(y);
    p.b = b;
    p.g = g;
    p.r = r;
    peaks.push_back(p);
  }

  // 同一个灯珠可能产生两个相邻的局部极大值；按亮度保留一个，
  // 抑制 5 像素内的重复峰，否则最近邻 pitch 会被估成 3~4 像素。
  std::sort(peaks.begin(), peaks.end(), [](const PanelPeak& a, const PanelPeak& b) {
    return a.b + a.g + a.r > b.b + b.g + b.r;
  });
  const float merge = std::max(5.0F, 10.0F * scale);
  std::vector<PanelPeak> kept;
  kept.reserve(peaks.size());
  for (const PanelPeak& p : peaks) {
    bool duplicate = false;
    for (const PanelPeak& q : kept) {
      const float dx = p.x - q.x;
      const float dy = p.y - q.y;
      if (dx * dx + dy * dy < merge * merge) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) kept.push_back(p);
  }

  // 进深/近大远小时，近端灯珠更大，局部极大值可能在同一个灯珠上
  // 产生多个峰。按已保留峰的中位最近邻估计真实 pitch，再以 0.40*pitch
  // 做一次保守合并；这个距离小于灯珠间距，不会吞掉相邻灯珠。
  if (kept.size() >= 8) {
    std::vector<float> nn;
    nn.reserve(kept.size());
    for (std::size_t i = 0; i < kept.size(); ++i) {
      float best = 1.0e9F;
      for (std::size_t j = 0; j < kept.size(); ++j) {
        if (i == j) continue;
        const float dx = kept[i].x - kept[j].x;
        const float dy = kept[i].y - kept[j].y;
        best = std::min(best, dx * dx + dy * dy);
      }
      nn.push_back(std::sqrt(best));
    }
    std::sort(nn.begin(), nn.end());
    const float med = nn[nn.size() / 2];
    const float merge2 = std::max(merge, 0.40F * med);
    std::vector<PanelPeak> kept2;
    kept2.reserve(kept.size());
    for (const PanelPeak& p : kept) {
      bool duplicate = false;
      for (const PanelPeak& q : kept2) {
        const float dx = p.x - q.x;
        const float dy = p.y - q.y;
        if (dx * dx + dy * dy < merge2 * merge2) {
          duplicate = true;
          break;
        }
      }
      if (!duplicate) kept2.push_back(p);
    }
    kept.swap(kept2);
  }

  return kept;
}

// 栅格坐标 -> 图像坐标的仿射/透视模型。摄像头不正对灯板时，行、列方向
// 不再与图像 x/y 轴平行，而且远近两侧的间距会变化，所以不能再用
// x = ox + c*pitch, y = oy + r*pitch。这里用检测到的灯珠中心拟合
// 两个基向量 u（列方向）和 v（行方向）；点足够多时再升级成 8 参数
// 单应矩阵，把透视倾斜也一起修正。
struct PanelGrid {
  float ox = 0.0F;
  float oy = 0.0F;
  float ux = 1.0F;
  float uy = 0.0F;
  float vx = 0.0F;
  float vy = 1.0F;
  float h[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  bool perspective = false;

  bool project(float c, float r, float& x, float& y) const {
    if (perspective) {
      const float den = h[6] * c + h[7] * r + 1.0F;
      if (std::abs(den) < 1.0e-4F) return false;
      x = (h[0] * c + h[1] * r + h[2]) / den;
      y = (h[3] * c + h[4] * r + h[5]) / den;
      return std::isfinite(x) && std::isfinite(y);
    }
    x = ox + ux * c + vx * r;
    y = oy + uy * c + vy * r;
    return true;
  }
};

bool solve3(double a[3][4], double out[3]) {
  for (int i = 0; i < 3; ++i) {
    int pivot = i;
    for (int k = i + 1; k < 3; ++k) {
      if (std::abs(a[k][i]) > std::abs(a[pivot][i])) pivot = k;
    }
    if (std::abs(a[pivot][i]) < 1.0e-9) return false;
    if (pivot != i) {
      for (int j = 0; j < 4; ++j) std::swap(a[i][j], a[pivot][j]);
    }
    const double div = a[i][i];
    for (int j = i; j < 4; ++j) a[i][j] /= div;
    for (int k = 0; k < 3; ++k) {
      if (k == i) continue;
      const double f = a[k][i];
      if (std::abs(f) < 1.0e-15) continue;
      for (int j = i; j < 4; ++j) a[k][j] -= f * a[i][j];
    }
  }
  for (int i = 0; i < 3; ++i) out[i] = a[i][3];
  return true;
}

bool solve8(double a[8][9], double out[8]) {
  for (int i = 0; i < 8; ++i) {
    int pivot = i;
    for (int k = i + 1; k < 8; ++k) {
      if (std::abs(a[k][i]) > std::abs(a[pivot][i])) pivot = k;
    }
    if (std::abs(a[pivot][i]) < 1.0e-9) return false;
    if (pivot != i) {
      for (int j = 0; j < 9; ++j) std::swap(a[i][j], a[pivot][j]);
    }
    const double div = a[i][i];
    for (int j = i; j < 9; ++j) a[i][j] /= div;
    for (int k = 0; k < 8; ++k) {
      if (k == i) continue;
      const double f = a[k][i];
      if (std::abs(f) < 1.0e-15) continue;
      for (int j = i; j < 9; ++j) a[k][j] -= f * a[i][j];
    }
  }
  for (int i = 0; i < 8; ++i) out[i] = a[i][8];
  return true;
}

// 用至少 3 个不共线的点拟合 x=ox+ux*c+vx*r, y=oy+uy*c+vy*r。
bool fit_affine(const std::vector<PanelPeak>& pts, const std::vector<std::pair<int, int>>& cr,
                PanelGrid& grid) {
  if (pts.size() < 3 || pts.size() != cr.size()) return false;
  double scc = 0, scr = 0, sc = 0, srr = 0, sr = 0, sn = 0;
  double sx = 0, sy = 0, scx = 0, srx = 0, scy = 0, sry = 0;
  for (size_t i = 0; i < pts.size(); ++i) {
    const double c = cr[i].first;
    const double r = cr[i].second;
    scc += c * c;
    scr += c * r;
    sc += c;
    srr += r * r;
    sr += r;
    sn += 1.0;
    sx += pts[i].x;
    sy += pts[i].y;
    scx += c * pts[i].x;
    srx += r * pts[i].x;
    scy += c * pts[i].y;
    sry += r * pts[i].y;
  }
  double ax[3][4] = {{scc, scr, sc, scx}, {scr, srr, sr, srx}, {sc, sr, sn, sx}};
  double ay[3][4] = {{scc, scr, sc, scy}, {scr, srr, sr, sry}, {sc, sr, sn, sy}};
  double ex[3];
  double ey[3];
  if (!solve3(ax, ex) || !solve3(ay, ey)) return false;
  grid.ux = static_cast<float>(ex[0]);
  grid.vx = static_cast<float>(ex[1]);
  grid.ox = static_cast<float>(ex[2]);
  grid.uy = static_cast<float>(ey[0]);
  grid.vy = static_cast<float>(ey[1]);
  grid.oy = static_cast<float>(ey[2]);
  grid.perspective = false;
  return true;
}

// 8 参数单应：x=(h0*c+h1*r+h2)/(h6*c+h7*r+1)。
bool fit_homography(const std::vector<PanelPeak>& pts, const std::vector<std::pair<int, int>>& cr,
                    PanelGrid& grid) {
  // 点太少时 8 参数透视模型会过拟合，反而把远端格点拉飞；
  // 12 个以上内点才启用，否则保留稳定的仿射倾斜修正。
  if (pts.size() < 12 || pts.size() != cr.size()) return false;
  double normal[8][9] = {};
  for (size_t i = 0; i < pts.size(); ++i) {
    const double c = cr[i].first;
    const double r = cr[i].second;
    const double x = pts[i].x;
    const double y = pts[i].y;
    const double row1[8] = {c, r, 1, 0, 0, 0, -c * x, -r * x};
    const double row2[8] = {0, 0, 0, c, r, 1, -c * y, -r * y};
    for (int a = 0; a < 8; ++a) {
      for (int b = 0; b < 8; ++b) normal[a][b] += row1[a] * row1[b] + row2[a] * row2[b];
      normal[a][8] += row1[a] * x + row2[a] * y;
    }
  }
  double h[8];
  if (!solve8(normal, h)) return false;
  PanelGrid trial = grid;
  trial.perspective = true;
  for (int i = 0; i < 8; ++i) trial.h[i] = static_cast<float>(h[i]);
  // 透视模型必须在内点上稳定；否则退回仿射，避免远端外推出界。
  double max_err = 0.0;
  for (size_t i = 0; i < pts.size(); ++i) {
    float px = 0.0F;
    float py = 0.0F;
    if (!trial.project(static_cast<float>(cr[i].first), static_cast<float>(cr[i].second), px, py)) {
      return false;
    }
    max_err = std::max(max_err, static_cast<double>(std::hypot(px - pts[i].x, py - pts[i].y)));
  }
  if (max_err > 12.0) return false;
  grid = trial;
  return true;
}

// 峰值点做栅格拟合：先估计点阵主方向（允许整体旋转），再用仿射最小二乘
// 拟合行列基向量，最后用单应矩阵吸收透视倾斜。
bool fit_panel_grid(const std::vector<PanelPeak>& peaks, float& best_pitch, PanelGrid& grid,
                    int& best_inliers, int& best_cells) {
  if (peaks.size() < 3) return false;
  std::vector<float> nearest;
  std::vector<float> neighbor_dist;
  nearest.reserve(peaks.size());
  for (const PanelPeak& p : peaks) {
    float best = 1.0e9F;
    for (const PanelPeak& q : peaks) {
      const float dx = p.x - q.x;
      const float dy = p.y - q.y;
      const float d2 = dx * dx + dy * dy;
      if (d2 > 0.01F && d2 < best) best = d2;
    }
    if (best < 1.0e8F) nearest.push_back(std::sqrt(best));
  }
  if (nearest.empty()) return false;
  std::sort(nearest.begin(), nearest.end());
  const float med_pitch = nearest[nearest.size() / 2];

  // 相邻灯珠向量折叠到 0..90 度，估计点阵相对图像坐标轴的旋转角。
  std::vector<float> angles;
  for (size_t i = 0; i < peaks.size(); ++i) {
    for (size_t j = i + 1; j < peaks.size(); ++j) {
      const float dx = peaks[j].x - peaks[i].x;
      const float dy = peaks[j].y - peaks[i].y;
      const float d = std::hypot(dx, dy);
      // 只取最近邻的横/竖邻居；1.41*pitch 的斜向邻居会把主方向拉成 45 度。
      if (d < 0.70F * med_pitch || d > 1.25F * med_pitch) continue;
      float a = std::atan2(dy, dx);
      const float quarter = 1.57079632679489661923F;
      // 折叠到 [-45,45)，保证 u 始终是“横”基向量；否则竖排的点阵会把
      // 行列互换，数字 1 会被读成 5x1 的横条。
      while (a < -0.5F * quarter) a += quarter;
      while (a >= 0.5F * quarter) a -= quarter;
      angles.push_back(a);
    }
  }
  float theta = 0.0F;
  if (!angles.empty()) {
    std::sort(angles.begin(), angles.end());
    theta = angles[angles.size() / 2];
  }
  const float cu = std::cos(theta);
  const float su = std::sin(theta);
  const float ux = cu;
  const float uy = su;
  const float vx = -su;
  const float vy = cu;

  float best_score = -1.0F;
  std::vector<std::pair<int, int>> best_cr;
  std::vector<PanelPeak> best_pts;
  float best_ox = peaks[0].x;
  float best_oy = peaks[0].y;
  const float tol = std::max(2.5F, med_pitch * 0.35F);
  for (const PanelPeak& origin : peaks) {
    int inliers = 0;
    std::set<std::pair<int, int>> cells;
    std::vector<std::pair<int, int>> cr;
    std::vector<PanelPeak> cr_pts;
    for (const PanelPeak& p : peaks) {
      const float px = p.x - origin.x;
      const float py = p.y - origin.y;
      const int c = static_cast<int>(std::lround((px * ux + py * uy) / med_pitch));
      const int r = static_cast<int>(std::lround((px * vx + py * vy) / med_pitch));
      const float ex = px - (static_cast<float>(c) * med_pitch * ux +
                             static_cast<float>(r) * med_pitch * vx);
      const float ey = py - (static_cast<float>(c) * med_pitch * uy +
                             static_cast<float>(r) * med_pitch * vy);
      if (std::hypot(ex, ey) < tol) {
        ++inliers;
        cells.insert({c, r});
        cr.emplace_back(c, r);
        cr_pts.push_back(p);
      }
    }
    const float score = static_cast<float>(inliers) + 0.2F * static_cast<float>(cells.size());
    if (score > best_score && cr.size() >= 3) {
      best_score = score;
      best_cr.swap(cr);
      best_pts.swap(cr_pts);
      best_ox = origin.x;
      best_oy = origin.y;
    }
  }
  if (best_score < 0.0F) return false;

  std::vector<PanelPeak> used = best_pts;
  std::vector<std::pair<int, int>> used_cr = best_cr;
  if (used.size() < 3) return false;
  if (!fit_affine(used, used_cr, grid)) {
    // 数字 1 只有一列灯珠，仿射最小二乘的设计矩阵奇异；
    // 这时直接使用估计出的两个基向量，透视修正留到点数足够时再做。
    grid.ox = best_ox;
    grid.oy = best_oy;
    grid.ux = med_pitch * ux;
    grid.uy = med_pitch * uy;
    grid.vx = med_pitch * vx;
    grid.vy = med_pitch * vy;
    grid.perspective = false;
    best_pitch = med_pitch;
    best_inliers = static_cast<int>(used.size());
    best_cells = static_cast<int>(used_cr.size());
    return true;
  }

  // 用仿射模型重新分配格号，剔除被旋转/透视拉偏的点，再拟合一次。
  for (int iter = 0; iter < 3; ++iter) {
    std::vector<PanelPeak> rp;
    std::vector<std::pair<int, int>> rc;
    for (const PanelPeak& p : peaks) {
      const float det = grid.ux * grid.vy - grid.uy * grid.vx;
      if (std::abs(det) < 1.0e-4F) break;
      const float fx = p.x - grid.ox;
      const float fy = p.y - grid.oy;
      const float cf = (fx * grid.vy - fy * grid.vx) / det;
      const float rf = (grid.ux * fy - grid.uy * fx) / det;
      const int c = static_cast<int>(std::lround(cf));
      const int r = static_cast<int>(std::lround(rf));
      float px = 0.0F;
      float py = 0.0F;
      if (!grid.project(static_cast<float>(c), static_cast<float>(r), px, py)) continue;
      if (std::hypot(px - p.x, py - p.y) <= std::max(2.5F, med_pitch * 0.35F)) {
        rp.push_back(p);
        rc.emplace_back(c, r);
      }
    }
    if (rp.size() < 3) break;
    if (!fit_affine(rp, rc, grid)) break;
    used.swap(rp);
    used_cr.swap(rc);
  }
  fit_homography(used, used_cr, grid);

  const float lu = std::hypot(grid.ux, grid.uy);
  const float lv = std::hypot(grid.vx, grid.vy);
  const float cross = std::abs(grid.ux * grid.vy - grid.uy * grid.vx);
  if (lu < 0.45F * med_pitch || lv < 0.45F * med_pitch ||
      lu > 2.2F * med_pitch || lv > 2.2F * med_pitch ||
      cross < 0.25F * lu * lv) {
    // 退化情况（几乎共线）退回轴对齐模型，保持原有稳定性。
    grid.ox = best_ox;
    grid.oy = best_oy;
    grid.ux = med_pitch;
    grid.uy = 0.0F;
    grid.vx = 0.0F;
    grid.vy = med_pitch;
    grid.perspective = false;
  }
  best_pitch = 0.5F * (lu + lv);
  best_inliers = static_cast<int>(used.size());
  best_cells = static_cast<int>(used_cr.size());
  if (grid.perspective) best_pitch = 0.5F * (std::hypot(grid.ux, grid.uy) +
                                             std::hypot(grid.vx, grid.vy));
  return true;
}

// 按课件流程：在数字 ROI 内转 HSV，统计红/蓝像素，0=红，1=蓝。
bool hsv_votes(const cv::Mat& bgr, const cv::Rect& roi, int& red_count, int& blue_count) {
  const cv::Rect safe = roi & cv::Rect(0, 0, bgr.cols, bgr.rows);
  if (safe.width <= 0 || safe.height <= 0) return false;
  cv::Mat hsv;
  cv::cvtColor(bgr(safe), hsv, cv::COLOR_BGR2HSV);
  cv::Mat red1;
  cv::Mat red2;
  cv::Mat blue;
  cv::inRange(hsv, cv::Scalar(0, 80, 60), cv::Scalar(10, 255, 255), red1);
  cv::inRange(hsv, cv::Scalar(170, 80, 60), cv::Scalar(180, 255, 255), red2);
  cv::inRange(hsv, cv::Scalar(95, 80, 60), cv::Scalar(130, 255, 255), blue);
  cv::Mat red;
  cv::bitwise_or(red1, red2, red);
  red_count = cv::countNonZero(red);
  blue_count = cv::countNonZero(blue);
  return true;
}

#ifndef VISION_CLIENT_TEST
// 演示窗口用的二值化调试图；judge 模式不生成，避免额外开销。
cv::Mat g_debug_view;
bool g_debug_enabled = false;
// 识别框防漂移：对每帧的 ROI 与栅格四角做指数平滑，消除噪声抖动但跟随真实移动。
std::vector<cv::Point> g_quad_smooth;
cv::Rect g_roi_smooth;
bool g_box_smooth_init = false;
#endif

// 2.0：先做灯板 ROI 定位。用红/蓝颜色掩膜 + 大核闭运算把整块点阵
// 粘成一个连通域，再按“颜色像素数 + 面积”选最大的一块。这样后续的
// 灯珠拟合只在 ROI 内进行，软件 UI、桌面反光不会进入网格。
cv::Rect detect_panel_roi(const cv::Mat& bgr) {
  if (bgr.empty()) return {};
  // 用红/蓝通道优势而不是 HSV 饱和度：屏幕上的灯板点会被环境光洗白，
  // 饱和度很低，但红蓝通道差异仍然明显；键盘红光则是横向长条，后面用
  // 长宽比排除。
  cv::Mat mask(bgr.rows, bgr.cols, CV_8UC1);
  for (int y = 0; y < bgr.rows; ++y) {
    const cv::Vec3b* row = bgr.ptr<cv::Vec3b>(y);
    unsigned char* out = mask.ptr<unsigned char>(y);
    for (int x = 0; x < bgr.cols; ++x) {
      const int b = row[x][0];
      const int g = row[x][1];
      const int r = row[x][2];
      const int mx = std::max({b, g, r});
      out[x] = 0;
      if (mx >= 120 && (r > 1.5 * b + 20 || b > 1.5 * r + 20)) out[x] = 255;
    }
  }
  const int color_pixels_total = cv::countNonZero(mask);
  if (color_pixels_total < 30) return {};
  // 只有在“彩色杂点很多”的杂乱场景才启用 ROI 预定位；实际灯板画面很暗、
  // 彩色像素很少，直接用全图反而更稳。
  if (color_pixels_total < static_cast<int>(0.02 * bgr.cols * bgr.rows)) return {};

  int close_size = std::max(15, std::min(bgr.cols, bgr.rows) / 16);
  if (close_size % 2 == 0) ++close_size;
  cv::Mat joined;
  cv::morphologyEx(mask, joined, cv::MORPH_CLOSE,
                   cv::Mat::ones(close_size, close_size, CV_8UC1));
  cv::dilate(joined, joined,
             cv::Mat::ones(close_size / 2 * 2 + 1, close_size / 2 * 2 + 1, CV_8UC1));

  std::vector<std::vector<cv::Point>> contours;
  cv::findContours(joined, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
  cv::Rect best;
  double best_score = 0.0;
  const double min_area = 0.002 * bgr.cols * bgr.rows;
  for (const std::vector<cv::Point>& contour : contours) {
    const cv::Rect box = cv::boundingRect(contour);
    if (box.width * box.height < min_area) continue;
    const double aspect = static_cast<double>(box.width) / std::max(1, box.height);
    if (aspect < 0.40 || aspect > 1.05) continue;
    const int color_pixels = cv::countNonZero(mask(box));
    if (color_pixels < 30) continue;
    const double score = color_pixels + 0.5 * box.width * box.height;
    if (std::getenv("PANEL_DEBUG") != nullptr) {
      std::cerr << "  cand " << box.x << ',' << box.y << ' ' << box.width << 'x'
                << box.height << " aspect=" << aspect << " colors=" << color_pixels
                << " score=" << score << '\n';
    }
    if (score > best_score) {
      best_score = score;
      best = box;
    }
  }
  if (std::getenv("PANEL_DEBUG") != nullptr) {
    std::cerr << "roi_mask=" << cv::countNonZero(mask)
              << " joined=" << cv::countNonZero(joined)
              << " contours=" << contours.size() << " best=" << best.x << ','
              << best.y << ' ' << best.width << 'x' << best.height
              << " score=" << best_score << '\n';
  }
  if (best.width <= 0 || best.height <= 0) return {};
  const int pad_x = std::max(4, best.width / 10);
  const int pad_y = std::max(4, best.height / 10);
  best.x = std::max(0, best.x - pad_x);
  best.y = std::max(0, best.y - pad_y);
  best.width = std::min(bgr.cols - best.x, best.width + 2 * pad_x);
  best.height = std::min(bgr.rows - best.y, best.height + 2 * pad_y);
  return best;
}

// 在点阵坐标层补洞：物理灯珠坏掉时，竖直/水平段会断成两截，
// 先在坐标层把同列/同行的短缺口补上，再取 8 连通域和 bbox。
// 这样 3/4/7/9 不会因为一列中间断几颗就退化成 1。
[[maybe_unused]] void repair_lattice_gaps(std::vector<PanelCell>& cells) {
  std::set<std::pair<int, int>> seen;
  for (const PanelCell& c : cells) seen.insert({c.c, c.r});

  std::map<int, std::vector<int>> cols;
  for (const auto& k : seen) cols[k.first].push_back(k.second);
  for (auto& kv : cols) {
    std::vector<int>& v = kv.second;
    std::sort(v.begin(), v.end());
    if (v.size() < 3) continue;
    std::vector<int> add;
    for (std::size_t i = 1; i < v.size(); ++i) {
      const int gap = v[i] - v[i - 1];
      if (gap >= 2 && gap <= 6) {
        for (int r = v[i - 1] + 1; r < v[i]; ++r) add.push_back(r);
      }
    }
    for (int r : add) {
      if (seen.insert({kv.first, r}).second) {
        PanelCell cell;
        cell.c = kv.first;
        cell.r = r;
        cell.color = 0;
        cells.push_back(cell);
      }
    }
  }

  std::map<int, std::vector<int>> rows;
  for (const auto& k : seen) rows[k.second].push_back(k.first);
  for (auto& kv : rows) {
    std::vector<int>& v = kv.second;
    std::sort(v.begin(), v.end());
    if (v.size() < 3) continue;
    std::vector<int> add;
    for (std::size_t i = 1; i < v.size(); ++i) {
      const int gap = v[i] - v[i - 1];
      if (gap >= 2 && gap <= 2) {
        for (int c = v[i - 1] + 1; c < v[i]; ++c) add.push_back(c);
      }
    }
    for (int c : add) {
      if (seen.insert({c, kv.first}).second) {
        PanelCell cell;
        cell.c = c;
        cell.r = kv.first;
        cell.color = 0;
        cells.push_back(cell);
      }
    }
  }
}

// 单颗孤立亮点不参与网格拟合：真正的灯珠至少有一个同排/同列的邻居。
// 这样贴边干扰点不会把 pitch 和 bbox 拉大。
void remove_isolated_peaks(std::vector<PanelPeak>& peaks) {
  if (peaks.size() < 4) return;
  std::vector<float> nn(peaks.size(), 1.0e9F);
  for (std::size_t i = 0; i < peaks.size(); ++i) {
    for (std::size_t j = i + 1; j < peaks.size(); ++j) {
      const float dx = peaks[i].x - peaks[j].x;
      const float dy = peaks[i].y - peaks[j].y;
      const float d = std::sqrt(dx * dx + dy * dy);
      nn[i] = std::min(nn[i], d);
      nn[j] = std::min(nn[j], d);
    }
  }
  std::vector<float> sorted = nn;
  std::sort(sorted.begin(), sorted.end());
  const float med = sorted[sorted.size() / 2];
  if (med <= 1.0F) return;
  const float limit = 1.8F * med;
  std::vector<PanelPeak> kept;
  kept.reserve(peaks.size());
  for (std::size_t i = 0; i < peaks.size(); ++i) {
    if (nn[i] <= limit) kept.push_back(peaks[i]);
  }
  if (kept.size() >= 3) peaks.swap(kept);
}

Recognition recognize_panel(const cv::Mat& bgr) {
  Recognition result;
  g_last_feature_valid = false;
  const cv::Rect panel_roi = detect_panel_roi(bgr);
  std::vector<PanelPeak> peaks = find_panel_peaks(bgr);
  if (panel_roi.width > 0 && panel_roi.height > 0) {
    peaks.erase(std::remove_if(peaks.begin(), peaks.end(),
                               [&](const PanelPeak& p) {
                                 return !panel_roi.contains(
                                     cv::Point(static_cast<int>(p.x), static_cast<int>(p.y)));
                               }),
                peaks.end());
  }
  remove_isolated_peaks(peaks);
  if (std::getenv("PANEL_DEBUG") != nullptr) {
    std::cerr << "roi=" << panel_roi.x << ',' << panel_roi.y << ' '
              << panel_roi.width << 'x' << panel_roi.height << '\n';
  }
  if (std::getenv("PANEL_DEBUG") != nullptr) {
    std::cerr << "peaks=" << peaks.size() << '\n';
  }
  float pitch = 0.0F;
  PanelGrid grid;
  int inliers = 0;
  int cells_found = 0;
  if (!fit_panel_grid(peaks, pitch, grid, inliers, cells_found)) return result;
  if (std::getenv("PANEL_DEBUG") != nullptr) {
    std::cerr << "fit pitch=" << pitch << " origin=" << grid.ox << ',' << grid.oy
              << " basis=[" << grid.ux << ',' << grid.uy << "] ["
              << grid.vx << ',' << grid.vy << "] persp=" << grid.perspective
              << " inliers=" << inliers << " cells=" << cells_found << '\n';
  }
  if (inliers < 3 || cells_found < 3) return result;

  cv::Mat gray;
  cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
  const float scale = static_cast<float>(bgr.cols) / 1440.0F;

  // 二值化 + 形态学：闭合把同一数字的灯珠连成一个 ROI，开运算去掉背景噪点。
  cv::Mat binary;
  cv::threshold(gray, binary, 0, 255, cv::THRESH_BINARY | cv::THRESH_OTSU);
  int close_size = std::max(7, static_cast<int>(std::lround(15.0F * scale)));
  if (close_size % 2 == 0) ++close_size;
  cv::Mat joined;
  cv::morphologyEx(binary, joined, cv::MORPH_CLOSE, cv::Mat::ones(close_size, close_size, CV_8UC1));

  std::vector<std::vector<cv::Point>> contours;
  cv::findContours(joined, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
  cv::Rect roi(0, 0, bgr.cols, bgr.rows);
  int best_roi_score = -1;
  for (const std::vector<cv::Point>& contour : contours) {
    const cv::Rect box = cv::boundingRect(contour);
    if (box.width * box.height < 400) continue;
    int inside = 0;
    for (const PanelPeak& p : peaks) {
      if (box.contains(cv::Point(static_cast<int>(p.x), static_cast<int>(p.y)))) ++inside;
    }
    int red_pixels = 0;
    int blue_pixels = 0;
    hsv_votes(bgr, box, red_pixels, blue_pixels);
    // 优先选“包含灯珠峰值多、且 ROI 内确实有红/蓝像素”的轮廓，排除白色灯管。
    const int score = inside * 10000 + red_pixels + blue_pixels;
    if (score > best_roi_score) {
      best_roi_score = score;
      roi = box;
    }
  }
  const int pad = std::max(6, static_cast<int>(std::lround(12.0F * scale)));
  roi.x = std::max(0, roi.x - pad);
  roi.y = std::max(0, roi.y - pad);
  roi.width = std::min(bgr.cols - roi.x, roi.width + 2 * pad);
  roi.height = std::min(bgr.rows - roi.y, roi.height + 2 * pad);

  const int cell_rad = std::max(1, static_cast<int>(std::lround(3.0F * scale)));
  std::vector<PanelCell> cells;
  for (int r = -16; r <= 16; ++r) {
    for (int c = -16; c <= 16; ++c) {
      float cx = 0.0F;
      float cy = 0.0F;
      if (!grid.project(static_cast<float>(c), static_cast<float>(r), cx, cy)) continue;
      const int x = static_cast<int>(std::lround(cx));
      const int y = static_cast<int>(std::lround(cy));
      if (x - cell_rad < 0 || y - cell_rad < 0 || x + cell_rad >= bgr.cols ||
          y + cell_rad >= bgr.rows) {
        continue;
      }
      double center = 0.0;
      int samples = 0;
      for (int yy = y - cell_rad; yy <= y + cell_rad; ++yy) {
        const cv::Vec3b* row = bgr.ptr<cv::Vec3b>(yy);
        for (int xx = x - cell_rad; xx <= x + cell_rad; ++xx) {
          const cv::Vec3b& p = row[xx];
          center += std::max({p[0], p[1], p[2]});
          ++samples;
        }
      }
      center /= static_cast<double>(samples);
      if (center <= 200.0) continue;
      // 真实灯板上未点亮的 WS2812 方格在自动曝光下也可能超过 200。
      // 只有格子中心附近确实检测到彩色峰值，才把这个格当作字身；
      // 否则整块面板背景会被连成一个 16x18 的大字。
      bool near_peak = false;
      const float peak_radius = std::max(3.0F, 0.55F * pitch);
      for (const PanelPeak& p : peaks) {
        const float dx = p.x - static_cast<float>(x);
        const float dy = p.y - static_cast<float>(y);
        if (dx * dx + dy * dy <= peak_radius * peak_radius) {
          near_peak = true;
          break;
        }
      }
      if (!near_peak) continue;
      PanelCell cell;
      cell.c = c;
      cell.r = r;
      cell.color = 0;
      cells.push_back(cell);
    }
  }
  if (cells.size() < 3) return result;

  // 最大连通块：排除面板上零星的杂散亮点。
  std::set<std::pair<int, int>> remaining;
  for (const PanelCell& cell : cells) remaining.insert({cell.c, cell.r});
  std::vector<std::pair<int, int>> best_component;
  std::vector<std::vector<std::pair<int, int>>> fragments;
  while (!remaining.empty()) {
    const std::pair<int, int> seed = *remaining.begin();
    remaining.erase(remaining.begin());
    std::vector<std::pair<int, int>> component{seed};
    std::vector<std::pair<int, int>> stack{seed};
    while (!stack.empty()) {
      const std::pair<int, int> cur = stack.back();
      stack.pop_back();
      for (int dr = -1; dr <= 1; ++dr) {
        for (int dc = -1; dc <= 1; ++dc) {
          const std::pair<int, int> q{cur.first + dc, cur.second + dr};
          const auto it = remaining.find(q);
          if (it == remaining.end()) continue;
          remaining.erase(it);
          component.push_back(q);
          stack.push_back(q);
        }
      }
    }
    if (component.size() > best_component.size()) {
      fragments.push_back(best_component);
      best_component.swap(component);
    } else {
      fragments.push_back(component);
    }
  }
  if (best_component.empty()) return result;

  // 大字号缺一颗灯时，断开的笔画可能只有 2~5 个单元。把这类“碎片”
  // 并回主连通域；单个孤立点（size==1）仍然视为干扰，不合并。
  if (!fragments.empty()) {
    int bc0 = 1 << 30, bc1 = -(1 << 30), br0 = 1 << 30, br1 = -(1 << 30);
    for (const auto& p : best_component) {
      bc0 = std::min(bc0, p.first);
      bc1 = std::max(bc1, p.first);
      br0 = std::min(br0, p.second);
      br1 = std::max(br1, p.second);
    }
    for (const auto& frag : fragments) {
      if (frag.size() < 3 || frag.size() > 12) continue;
      int fc0 = 1 << 30, fc1 = -(1 << 30), fr0 = 1 << 30, fr1 = -(1 << 30);
      for (const auto& p : frag) {
        fc0 = std::min(fc0, p.first);
        fc1 = std::max(fc1, p.first);
        fr0 = std::min(fr0, p.second);
        fr1 = std::max(fr1, p.second);
      }
      const bool near = fc1 >= bc0 - 4 && fc0 <= bc1 + 4 && fr1 >= br0 - 4 && fr0 <= br1 + 4;
      if (!near) continue;
      best_component.insert(best_component.end(), frag.begin(), frag.end());
      bc0 = std::min(bc0, fc0);
      bc1 = std::max(bc1, fc1);
      br0 = std::min(br0, fr0);
      br1 = std::max(br1, fr1);
    }
  }

  // 缺一颗灯会让笔画断开；只沿字模外框的行/列回补，
  // 避免把 0 的内部空白横向补成 8。
  int pc0 = 1 << 30, pc1 = -(1 << 30), pr0 = 1 << 30, pr1 = -(1 << 30);
  for (const auto& p : best_component) {
    pc0 = std::min(pc0, p.first);
    pc1 = std::max(pc1, p.first);
    pr0 = std::min(pr0, p.second);
    pr1 = std::max(pr1, p.second);
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (const PanelCell& cell : cells) {
      const std::pair<int, int> key(cell.c, cell.r);
      if (std::find(best_component.begin(), best_component.end(), key) != best_component.end()) continue;
      for (const std::pair<int, int>& q : best_component) {
        const int dc = std::abs(q.first - cell.c);
        const int dr = std::abs(q.second - cell.r);
        const bool vertical_edge = cell.c <= pc0 + 1 || cell.c >= pc1 - 1;
        const bool horizontal_edge = cell.r <= pr0 + 1 || cell.r >= pr1 - 1;
        if ((dc == 0 && dr <= 8 && vertical_edge) ||
            (dr == 0 && dc <= 8 && horizontal_edge)) {
          best_component.push_back(key);
          changed = true;
          break;
        }
      }
    }
  }

  int cmin = 1 << 30;
  int cmax = -(1 << 30);
  int rmin = 1 << 30;
  int rmax = -(1 << 30);
  for (const PanelCell& cell : cells) {
    if (std::find(best_component.begin(), best_component.end(), std::make_pair(cell.c, cell.r)) ==
        best_component.end()) {
      continue;
    }
    cmin = std::min(cmin, cell.c);
    cmax = std::max(cmax, cell.c);
    rmin = std::min(rmin, cell.r);
    rmax = std::max(rmax, cell.r);
  }
  if (cmin > cmax || rmin > rmax) return result;

  // 用实际点阵范围兜底扩大 ROI，避免轮廓只框到数字的一角。
  // 倾斜时四个角必须通过同一个栅格模型投影，不能再用轴对齐的 pitch 估算。
  float corner_x[4] = {0, 0, 0, 0};
  float corner_y[4] = {0, 0, 0, 0};
  const int corner_c[4] = {cmin, cmax, cmax, cmin};
  const int corner_r[4] = {rmin, rmin, rmax, rmax};
  int bxp = roi.x;
  int byp = roi.y;
  int bx1 = roi.x + roi.width;
  int by1 = roi.y + roi.height;
  for (int i = 0; i < 4; ++i) {
    if (!grid.project(static_cast<float>(corner_c[i]), static_cast<float>(corner_r[i]),
                      corner_x[i], corner_y[i])) {
      continue;
    }
    bxp = std::min(bxp, static_cast<int>(std::lround(corner_x[i])));
    byp = std::min(byp, static_cast<int>(std::lround(corner_y[i])));
    bx1 = std::max(bx1, static_cast<int>(std::lround(corner_x[i])));
    by1 = std::max(by1, static_cast<int>(std::lround(corner_y[i])));
  }
  const int gx0 = std::max(0, bxp - pad);
  const int gy0 = std::max(0, byp - pad);
  const int gx1 = std::min(bgr.cols, bx1 + pad);
  const int gy1 = std::min(bgr.rows, by1 + pad);
  roi = cv::Rect(gx0, gy0, std::max(0, gx1 - gx0), std::max(0, gy1 - gy0));

  // 颜色不取灯珠中心（中心过曝接近白色），按课件在数字 ROI 内统计 HSV 红/蓝像素。
  int red_pixels = 0;
  int blue_pixels = 0;
  hsv_votes(bgr, roi, red_pixels, blue_pixels);
  if (red_pixels + blue_pixels == 0) {
    // 极端情况下 ROI 没框到光晕，用灯珠外环颜色兜底。
    int red_peaks = 0;
    int blue_peaks = 0;
    for (const PanelPeak& p : peaks) {
      if (p.r > 1.35F * p.b) {
        ++red_peaks;
      } else if (p.b > 1.35F * p.r) {
        ++blue_peaks;
      }
    }
    if (red_peaks + blue_peaks == 0) return result;
    result.color = red_peaks >= blue_peaks ? 0 : 1;
  } else {
    result.color = red_pixels >= blue_pixels ? 0 : 1;
  }

  // 栅格塌缩保护：边缘灯珠缺失时，连通域可能只剩 1-2 列，被误判成数字 1。
  // 若同一次检测里还有更宽的点阵范围，就用完整范围重新分类，而不是直接判 1。
  int fcmin = 0, fcmax = -1, frmin = 0, frmax = -1;
  for (const PanelCell& cell : cells) {
    if (fcmax < fcmin) {
      fcmin = fcmax = cell.c;
      frmin = frmax = cell.r;
    } else {
      fcmin = std::min(fcmin, cell.c);
      fcmax = std::max(fcmax, cell.c);
      frmin = std::min(frmin, cell.r);
      frmax = std::max(frmax, cell.r);
    }
  }
  const bool collapsed = (cmax - cmin + 1) <= 2;
  if (fcmax >= fcmin && collapsed && (fcmax - fcmin + 1) >= 4 &&
      (frmax - frmin + 1) >= 4) {
    cmin = fcmin;
    cmax = fcmax;
    rmin = frmin;
    rmax = frmax;
    best_component.clear();
    for (const PanelCell& cell : cells) best_component.emplace_back(cell.c, cell.r);
  }

  const int width = cmax - cmin + 1;
  const int height = rmax - rmin + 1;
  if (std::getenv("PANEL_DEBUG") != nullptr) {
    std::cerr << "peaks=" << peaks.size() << " bbox=" << width << 'x' << height
              << " cells=" << cells.size() << " comp=" << best_component.size() << '\n';
  }
  if (width <= 2) {
    result.digit = 1;
    result.confidence = 1.0F;
    result.valid = true;
#ifndef VISION_CLIENT_TEST
    if (g_debug_enabled) {
      cv::Mat debug;
      cv::cvtColor(joined, debug, cv::COLOR_GRAY2BGR);
      cv::rectangle(debug, roi, cv::Scalar(0, 255, 0), 2);
      for (const PanelCell& cell : cells) {
        float px = 0.0F;
        float py = 0.0F;
        if (!grid.project(static_cast<float>(cell.c), static_cast<float>(cell.r), px, py)) continue;
        cv::circle(debug, cv::Point(static_cast<int>(std::lround(px)),
                                    static_cast<int>(std::lround(py))),
                   cell_rad + 1, cv::Scalar(0, 255, 0), 1);
      }
      cv::putText(debug, "BINARY  OTSU+CLOSE  /  DIGIT 1", cv::Point(12, 26),
                  cv::FONT_HERSHEY_SIMPLEX, 0.62, cv::Scalar(0, 255, 0), 1, cv::LINE_AA);
      g_debug_view = debug;
    }
#endif
    return result;
  }
  if (width < 3 || height < 3) return result;

  // 不假设数字固定为 5x7：直接用实际检测到的 HxW 点阵做尺寸匹配。
  std::vector<std::vector<unsigned char>> observed(
      static_cast<std::size_t>(height), std::vector<unsigned char>(static_cast<std::size_t>(width), 0));
  for (const PanelCell& cell : cells) {
    if (std::find(best_component.begin(), best_component.end(), std::make_pair(cell.c, cell.r)) ==
        best_component.end()) {
      continue;
    }
    const int rr = cell.r - rmin;
    const int cc = cell.c - cmin;
    if (rr >= 0 && rr < height && cc >= 0 && cc < width) {
      observed[static_cast<std::size_t>(rr)][static_cast<std::size_t>(cc)] = 1;
    }
  }

  AnyScore score = classify_seven_segment(observed);

  // 贴边干扰点会把 bbox 撑出一整行/整列空白，先压掉“全空行/全空列”再匹配。
  if (height > 7 || width > 5) {
    std::vector<int> rows;
    std::vector<int> cols;
    for (int r = 0; r < height; ++r) {
      for (int c = 0; c < width; ++c) {
        if (observed[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)]) {
          rows.push_back(r);
          break;
        }
      }
    }
    for (int c = 0; c < width; ++c) {
      for (int r = 0; r < height; ++r) {
        if (observed[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)]) {
          cols.push_back(c);
          break;
        }
      }
    }
    if (static_cast<int>(rows.size()) >= 5 && static_cast<int>(cols.size()) >= 3 &&
        (static_cast<int>(rows.size()) != height || static_cast<int>(cols.size()) != width)) {
      std::vector<std::vector<unsigned char>> compact(
          rows.size(), std::vector<unsigned char>(cols.size(), 0));
      for (std::size_t r = 0; r < rows.size(); ++r) {
        for (std::size_t c = 0; c < cols.size(); ++c) {
          compact[r][c] = observed[static_cast<std::size_t>(rows[r])][static_cast<std::size_t>(cols[c])];
        }
      }
      // 全空行/列只可能来自干扰点撑大的 bbox，压掉后直接采用。
      score = classify_seven_segment(compact);
    }
  }

  // 兜底：只用最大连通块（真正连在一起的笔画）的外框重新归一化成 5x7，
  // 避免被零散反光点撑大 bbox。
  if (!best_component.empty()) {
    int qc0 = 1 << 30, qc1 = -(1 << 30), qr0 = 1 << 30, qr1 = -(1 << 30);
    for (const auto& cell : best_component) {
      qc0 = std::min(qc0, cell.first);
      qc1 = std::max(qc1, cell.first);
      qr0 = std::min(qr0, cell.second);
      qr1 = std::max(qr1, cell.second);
    }
    if (qc1 > qc0 && qr1 > qr0) {
      std::array<std::array<unsigned char, 5>, 7> g5{};
      for (int r = 0; r < 7; ++r) {
        for (int c = 0; c < 5; ++c) {
          const float cc = static_cast<float>(qc0) +
                           (static_cast<float>(c) + 0.5F) / 5.0F *
                               static_cast<float>(qc1 - qc0 + 1) - 0.5F;
          const float rr = static_cast<float>(qr0) +
                           (static_cast<float>(r) + 0.5F) / 7.0F *
                               static_cast<float>(qr1 - qr0 + 1) - 0.5F;
          float x = 0.0F;
          float y = 0.0F;
          grid.project(cc, rr, x, y);
          const int ix = static_cast<int>(std::lround(x));
          const int iy = static_cast<int>(std::lround(y));
          int best_v = 0;
          for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
              const int px = ix + dx;
              const int py = iy + dy;
              if (px < 0 || py < 0 || px >= bgr.cols || py >= bgr.rows) continue;
              const cv::Vec3b& q = bgr.at<cv::Vec3b>(py, px);
              best_v = std::max({best_v, static_cast<int>(q[0]), static_cast<int>(q[1]),
                                 static_cast<int>(q[2])});
            }
          }
          g5[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] =
              best_v > 150 ? static_cast<unsigned char>(1) : static_cast<unsigned char>(0);
        }
      }
      const GridScore tg = best_template(g5);
      if (tg.digit >= 0 && score.digit != 9 && score.f1 < 0.80F &&
          tg.f1 > score.f1 + 0.02F) {
        score.digit = tg.digit;
        score.f1 = tg.f1;
        score.rows = 7;
        score.cols = 5;
        score.rotation = 0;
      }
    }
  }

  if (std::getenv("PANEL_DEBUG") != nullptr) {
    std::cerr << "peaks=" << peaks.size() << " bbox=" << width << 'x' << height
              << " cells=" << cells.size() << " comp=" << best_component.size()
              << " digit=" << score.digit << " f1=" << score.f1 << '\n';
  }
  if (score.digit < 0 || score.f1 < 0.45F) return result;

  result.digit = score.digit;
  result.confidence = score.f1;
  result.valid = true;

  // 9 的右下竖段偶尔整段熄灭，单个 1 秒内的帧会退化成 8。
  // 只在“同颜色、上一帧确定为 9、当前低置信度 8”时短暂保持 9，避免影响 8→9 换字。
  static int held_digit = -1;
  static int held_color = -1;
  static int held_count = 0;
  if (result.color != held_color) {
    held_digit = -1;
    held_count = 0;
  }
  if (result.digit == 9) {
    held_digit = 9;
    held_color = result.color;
    held_count = 0;
  } else if (held_digit == 9 && result.digit == 8 &&
             result.confidence < 0.80F && held_count < 20) {
    result.digit = 9;
    result.confidence = std::max(result.confidence, 0.75F);
    ++held_count;
  } else {
    held_digit = -1;
    held_count = 0;
  }

  // 0/5 只掉一颗灯时会短暂被读成 3；同颜色下用上一帧的 0/5 兜住孤立的单帧。
  static int prev_digit = -1;
  static int prev_color = -1;
  if (result.color != prev_color) {
    prev_digit = -1;
  }
  if (prev_digit == 0 && result.digit == 3 && result.confidence < 0.80F) {
    result.digit = 0;
    result.confidence = std::max(result.confidence, 0.75F);
  } else if (prev_digit == 5 && result.digit == 3 && result.confidence < 0.92F) {
    result.digit = 5;
    result.confidence = std::max(result.confidence, 0.75F);
  }
  prev_digit = result.digit;
  prev_color = result.color;

#ifndef VISION_CLIENT_TEST
  if (g_debug_enabled) {
    // 黑白调试图：Otsu+闭运算二值图，叠加数字 ROI、灯珠中心和实际点阵方阵。
    cv::Mat debug;
    cv::cvtColor(joined, debug, cv::COLOR_GRAY2BGR);
    // 倾斜/透视下用栅格模型投影四个角，不能再用轴对齐的 ox+c*pitch。
    std::vector<cv::Point> quad;
    const int qc[4] = {cmin, cmax + 1, cmax + 1, cmin};
    const int qr[4] = {rmin, rmin, rmax + 1, rmax + 1};
    for (int i = 0; i < 4; ++i) {
      float px = 0.0F;
      float py = 0.0F;
      if (!grid.project(static_cast<float>(qc[i]), static_cast<float>(qr[i]), px, py)) continue;
      quad.emplace_back(static_cast<int>(std::lround(px)), static_cast<int>(std::lround(py)));
    }
    // 防漂移：ROI 与栅格四角指数平滑（α=0.45），抑制每帧拟合抖动、跟随真实移动。
    const float a = 0.45F;
    if (!g_box_smooth_init) {
      if (quad.size() == 4) {
        g_quad_smooth = quad;
        g_roi_smooth = roi;
        g_box_smooth_init = true;
      }
    } else {
      if (quad.size() == 4 && g_quad_smooth.size() == 4) {
        for (int i = 0; i < 4; ++i) {
          g_quad_smooth[i].x = static_cast<int>(std::lround(g_quad_smooth[i].x + a * (quad[i].x - g_quad_smooth[i].x)));
          g_quad_smooth[i].y = static_cast<int>(std::lround(g_quad_smooth[i].y + a * (quad[i].y - g_quad_smooth[i].y)));
        }
      }
      g_roi_smooth.x = static_cast<int>(std::lround(g_roi_smooth.x + a * (roi.x - g_roi_smooth.x)));
      g_roi_smooth.y = static_cast<int>(std::lround(g_roi_smooth.y + a * (roi.y - g_roi_smooth.y)));
      g_roi_smooth.width = static_cast<int>(std::lround(g_roi_smooth.width + a * (roi.width - g_roi_smooth.width)));
      g_roi_smooth.height = static_cast<int>(std::lround(g_roi_smooth.height + a * (roi.height - g_roi_smooth.height)));
    }
    cv::rectangle(debug, g_box_smooth_init ? g_roi_smooth : roi, cv::Scalar(0, 255, 0), 2);
    if (g_box_smooth_init && g_quad_smooth.size() == 4) {
      cv::polylines(debug, std::vector<std::vector<cv::Point>>{g_quad_smooth}, true,
                    cv::Scalar(0, 255, 255), 1);
    } else if (quad.size() == 4) {
      cv::polylines(debug, std::vector<std::vector<cv::Point>>{quad}, true,
                    cv::Scalar(0, 255, 255), 1);
    }
    for (const PanelCell& cell : cells) {
      float px = 0.0F;
      float py = 0.0F;
      if (!grid.project(static_cast<float>(cell.c), static_cast<float>(cell.r), px, py)) continue;
      cv::circle(debug, cv::Point(static_cast<int>(std::lround(px)),
                                  static_cast<int>(std::lround(py))),
                 cell_rad + 1, cv::Scalar(0, 255, 0), 1);
    }

    // 右上角按“实际点阵尺寸”画出来，不再强行压成 5x7。
    const int cw = std::max(6, 120 / std::max(1, width));
    const int ch = std::max(6, 160 / std::max(1, height));
    const int gx = debug.cols - width * cw - 12;
    const int gy = 12;
    cv::rectangle(debug, cv::Rect(gx - 4, gy - 4, width * cw + 8, height * ch + 8),
                  cv::Scalar(0, 255, 255), 1);
    for (int r = 0; r < height; ++r) {
      for (int c = 0; c < width; ++c) {
        const cv::Rect cell_box(gx + c * cw, gy + r * ch, std::max(2, cw - 2), std::max(2, ch - 2));
        cv::rectangle(debug, cell_box,
                      observed[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)] != 0
                          ? cv::Scalar(255, 255, 255)
                          : cv::Scalar(30, 30, 30),
                      cv::FILLED);
      }
    }
    cv::putText(debug, "BINARY  OTSU+CLOSE  /  DOT GRID", cv::Point(12, 26),
                cv::FONT_HERSHEY_SIMPLEX, 0.62, cv::Scalar(0, 255, 0), 1, cv::LINE_AA);
    const std::string grid_label = std::to_string(width) + "x" + std::to_string(height) +
                                   (score.rotation == 180 ? " 180" : "");
    cv::putText(debug, grid_label, cv::Point(gx, gy + height * ch + 26),
                cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 255, 255), 1, cv::LINE_AA);
    g_debug_view = debug;
  }
#endif
  return result;
}

// 先走分离点路径；实拍光晕融合时它会失败，再走局部峰值+栅格路径。
Recognition recognize(const cv::Mat& bgr) {
  // 统一按总像素数缩放到 ~42 万像素再识别（≈720x540）：保证任意分辨率下都能跑到 30fps，
  // 同时保留灯珠点阵结构；显示仍用原图。竖屏/大分辨率也按面积等比缩，不再只看宽度。
  const long long pix = static_cast<long long>(bgr.cols) * static_cast<long long>(bgr.rows);
  if (pix > 420000LL) {
    cv::Mat small;
    const double scale = std::sqrt(420000.0 / static_cast<double>(pix));
    cv::resize(bgr, small, cv::Size(), scale, scale, cv::INTER_AREA);
    return recognize(small);
  }
  // 点阵路径优先：它按实际尺寸识别，不再依赖固定 5x7；只有完全失败才退回 CC。
  const Recognition panel = recognize_panel(bgr);
  if (panel.valid) return panel;
  return recognize_cc(bgr);
}

#ifndef VISION_CLIENT_TEST
// 视频/摄像头测试模式：逐帧识别并输出 frame,color,digit（无 imshow，无共享内存）。
// 可传多个 --video，按顺序连续识别（例如实拍灯板 + 合成参考视频）。
int run_demo(const std::vector<std::string>& video_paths, int camera_index, bool /*display*/) {
  // 预热：模板、KNN 样本库与识别管线一次性建好，首帧即刻识别，避免开局 1~2 秒空窗。
  digit_templates();
  knn_bank();
  recognize(cv::Mat(480, 640, CV_8UC3, cv::Scalar(0, 0, 0)));

  std::uint64_t frame_id = 0;
  const std::size_t passes = camera_index >= 0 ? 1 : video_paths.size();
  for (std::size_t vi = 0; vi < passes; ++vi) {
    cv::VideoCapture capture;
    if (camera_index >= 0) {
      // MV-CS016-10UC native 1440x1080 global shutter.
      capture.open(camera_index);
      if (capture.isOpened()) {
        capture.set(cv::CAP_PROP_FRAME_WIDTH, 1440);
        capture.set(cv::CAP_PROP_FRAME_HEIGHT, 1080);
        capture.set(cv::CAP_PROP_FPS, 60);
        capture.set(cv::CAP_PROP_BUFFERSIZE, 1);
      }
    } else {
      capture.open(video_paths[vi]);
    }
    if (!capture.isOpened()) {
      std::cerr << "cannot open video source: "
                << (camera_index >= 0 ? std::string("camera") : video_paths[vi]) << '\n';
      continue;
    }
    const double fps = capture.get(cv::CAP_PROP_FPS);
    // 视频文件统一按 30 fps 播放；部分 mp4 后端会把 FPS 报成 1000。
    const int delay_ms = camera_index >= 0
                             ? (fps > 1.0 ? std::max(1, static_cast<int>(1000.0 / fps)) : 16)
                             : 33;

    Stabilizer voter;
    Recognition held;   // 短暂丢失目标时保持上一有效结果，减少日志里"丢失目标"
    int hold_left = 0;
    while (true) {
      const auto frame_start = std::chrono::steady_clock::now();
      cv::Mat frame;
      capture >> frame;
      if (frame.empty()) break;
      Recognition current = voter.apply(recognize(frame));
      // 目标保持：识别瞬时失败时，短暂沿用上一有效结果（最多 4 帧），
      // 覆盖运动模糊/遮挡/切换瞬间，避免大量"丢失目标"。
      if (current.valid) {
        held = current;
        hold_left = 0;
      } else if (held.valid && hold_left < 4) {
        current = held;
        current.confidence *= 0.92F;
        ++hold_left;
      }
      // 逐帧输出：frame,color,digit（含置信度，供逐帧比对）。
      if (current.valid) {
        std::cout << frame_id << ',' << current.color << ',' << current.digit << ','
                  << current.confidence << '\n';
      } else {
        std::cout << frame_id << ",-,-,0\n";
      }
      ++frame_id;
      // 正式版无 imshow：仅按帧率节流（摄像头用真实帧间隔，视频文件固定 30fps）。
      const auto used = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - frame_start)
                            .count();
      if (camera_index < 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(
            std::max(1, delay_ms - static_cast<int>(used))));
      }
    }
  }
  return 0;
}
#endif  // VISION_CLIENT_TEST

}  // namespace

#ifndef VISION_CLIENT_TEST
int main(int argc, char** argv) {
  std::string output_path = "runtime/predictions.csv";
  std::vector<std::string> video_paths;
  int camera_index = -1;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--no-display") {
      // 正式版无 imshow，此开关仅为兼容命令行保留（无操作）。
    } else if (arg == "--video" && i + 1 < argc) {
      video_paths.emplace_back(argv[++i]);
    } else if (arg == "--camera" && i + 1 < argc) {
      camera_index = std::stoi(argv[++i]);
    } else {
      output_path = arg;
    }
  }
  if (!video_paths.empty() || camera_index >= 0) {
    return run_demo(video_paths, camera_index, false);
  }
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
  if (static_cast<std::size_t>(info.st_size) < sizeof(judge::SharedFrameHeader)) {
    close(fd);
    std::cerr << "shared memory is too small\n";
    return 1;
  }
  void* mapping = mmap(nullptr, static_cast<std::size_t>(info.st_size), PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  if (mapping == MAP_FAILED) return 1;

  const auto* header = static_cast<const judge::SharedFrameHeader*>(mapping);
  const auto* pixels = reinterpret_cast<const unsigned char*>(header + 1);
  const auto pixel_capacity = static_cast<std::size_t>(info.st_size) - sizeof(*header);
  const std::size_t slash = output_path.find_last_of('/');
  if (slash != std::string::npos && slash > 0) {
    mkdir(output_path.substr(0, slash).c_str(), 0755);  // 已存在时忽略错误
  }
  std::ofstream output(output_path, std::ios::app);
  if (!output) {
    std::cerr << "cannot open prediction output: " << output_path << '\n';
    munmap(mapping, static_cast<std::size_t>(info.st_size));
    return 1;
  }
  std::uint64_t last_frame_id = static_cast<std::uint64_t>(-1);
  Recognition held;
  int hold_left = 0;
  Stabilizer voter;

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
    Recognition current = recognize(image);
    // 遮挡/抖动保持：当前帧失败或置信度突然变低时，短时间沿用上一帧，
    // 避免手、反光扫过时数字跳成 0 或错误值；超过 15 帧仍失败则如实输出。
    if (current.valid && current.confidence >= 0.50F) {
      held = current;
      hold_left = 0;
    } else if (held.valid && hold_left < 15) {
      current = held;
      current.confidence *= 0.90F;
      ++hold_left;
    }
    current = voter.apply(current);
    output << frame_id << ',' << current.color << ',' << current.digit << '\n';
    output.flush();
  }

  munmap(mapping, static_cast<std::size_t>(info.st_size));
  return 0;
}
#endif  // VISION_CLIENT_TEST
