#include "judge/frame_protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/opencv.hpp>


#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>


namespace {

// -----------------------------------------------------------------------------
// 全局配置
// -----------------------------------------------------------------------------
namespace cfg {

constexpr int   kInputSize     = 28;     // 网络输入边长，必须与训练一致
constexpr bool  kLetterbox     = true;   // 等比补黑边
constexpr float kDetectRatio   = 0.28f;  // 二值化阈值 = 最大灰度 * 该比例
constexpr int   kMinBlobArea   = 12;     // 单个灯珠的最小像素面积
constexpr int   kMinDigitArea  = 220;    // 合并后数字块的最小面积
constexpr float kMergeGap      = 1.5f;   // 合并窗口 = kMergeGap × 灯珠尺寸中位数（固定值）
constexpr float kRefineRatio   = 0.45f;  // 框内二次精修的阈值（去掉暗噪点/弱光晕）
constexpr float kMinFill       = 0.08f;  // 精修后面积占比下限，低于此值放弃精修
constexpr int   kMinRelArea    = 10;     // 只保留面积 ≥ 最大块 1/kMinRelArea 的候选（滤掉单颗灯珠）
constexpr int   kMinSide       = 12;     // 数字块最小边长
constexpr float kContainConf   = 0.50f;  // 大框吞并小框时，大框置信度下限
// ---- 抗干扰（比赛组会在数字上额外点灯，导致 5 短暂像 9）----
constexpr float kConfHigh  = 0.90f;      // ≥ 此值视为"确定"，可更新历史
constexpr float kGhostConf = 0.90f;      // 判为 9 且次优是 5 时，低于此值视为"5 被加了干扰灯"

}  // namespace cfg

// =============================================================================
//  1. 分类器：加载 ONNX，做预处理 + 前向
// =============================================================================
class DigitCNN {
public:
    explicit DigitCNN(const std::string& onnxPath) {
        net_ = cv::dnn::readNetFromONNX(onnxPath);
        net_.setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
        net_.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
        // 单张推理，不启用 OpenCL，避免小尺寸张量的额外开销
    }

    // 输入：整幅 BGR 图 + 数字区域矩形（你已有的轮廓定位结果）
    // 输出：预测数字 0~9；conf 返回置信度；dbg 返回送进网络的 28x28 图（方便排查）
    int predict(const cv::Mat& bgr, const cv::Rect& roi,
                float* conf = nullptr, cv::Mat* dbg = nullptr,
                int* second = nullptr) const {
        cv::Mat input = makeInput(bgr, roi);
        if (input.empty()) {
            if (conf) *conf = 0.0f;
            if (second) *second = -1;
            return -1;
        }
        if (dbg) *dbg = input.clone();

        // 已经是 28x28 的 float32，scale=1.0 即可；不做 swapRB（灰度不需要）
        cv::Mat blob;
        cv::dnn::blobFromImage(input, blob, 1.0,
                               cv::Size(cfg::kInputSize, cfg::kInputSize),
                               cv::Scalar(), /*（不交换红蓝）swapRB=*/false, /*（不短边匹配再裁）crop=*/false);//执行完后，blob 是一个 4 维数组，形状为 [1, C, H, W]，[单张图，灰度图，长28，宽28]
        net_.setInput(blob);// // ① 把 28×28 张量喂给网络
        cv::Mat prob = net_.forward();          // 1 x 10，ONNX 里已做 softmax// ② 前向推理 → 1×10 概率

        cv::Mat flat = prob.reshape(1, 1);      // 1 行 10 列
        double maxVal = 0.0;
        cv::Point maxLoc;
        cv::minMaxLoc(flat, nullptr, &maxVal, nullptr, &maxLoc);// ④ 找最大值的下标，不要最小值
        if (conf) *conf = static_cast<float>(maxVal); // ⑤ 写回置信度
        if (second) {
            // 找次优类别：用于区分"哪一对数字在竞争"
            int best2 = -1;
            float v2 = -1.0f;
            for (int i = 0; i < flat.cols; ++i) {
                const float v = flat.at<float>(0, i);
                if (i != maxLoc.x && v > v2) { v2 = v; best2 = i; }
            }
            *second = best2;
        }
        return maxLoc.x;// ⑥ 返回数字 0~9
    }

    // ---- 预处理：与 Python 训练侧严格一致 ----
    static cv::Mat makeInput(const cv::Mat& bgr, const cv::Rect& roi) {
        cv::Rect r = roi & cv::Rect(0, 0, bgr.cols, bgr.rows);
        if (r.width < 2 || r.height < 2) return cv::Mat();

        cv::Mat gray;
        cv::cvtColor(bgr(r), gray, cv::COLOR_BGR2GRAY);   // 红/蓝 LED 统一转灰度，bgr(r) 返回的是该区域的浅拷贝（共享数据，不复制像素）

        // 亮度归一化：抵消 LED 颜色（红/蓝）差异和整体曝光差异
        double mn = 0.0, mx = 0.0;
        cv::minMaxLoc(gray, &mn, &mx);//遍历整个单通道矩阵，找出最小值和最大值
        if (mx < 1.0) return cv::Mat();                   // 全黑 ROI，直接放弃

        cv::Mat f;
        gray.convertTo(f, CV_32F, 1.0 / mx);              // [0,1]

        if (cfg::kLetterbox) {
            const int s = std::max(f.rows, f.cols);
            cv::Mat sq(s, s, CV_32F, cv::Scalar(0.0f));//新建一张 s × s 的全黑画布（32 位浮点，所有像素填 0.0）
            const int oy = (s - f.rows) / 2;
            const int ox = (s - f.cols) / 2;
            f.copyTo(sq(cv::Rect(ox, oy, f.cols, f.rows)));
            f = sq;
        }

        cv::Mat resized;
        cv::resize(f, resized, cv::Size(cfg::kInputSize, cfg::kInputSize),
                   0, 0, cv::INTER_AREA);                 //INTER_AREA 是基于像素面积关系的重采样，专门针对图像缩小优化，抑制缩小时的摩尔纹和锯齿
        return resized;                                   // 1 通道 float32 [0,1]
    }//cfg存放常量

private:
    mutable cv::dnn::Net net_;   // setInput/forward 会改内部状态，故用 mutable 以保持接口 const
};

// =============================================================================
//  2. 定位辅助：把点阵的"一颗颗灯珠"合并成数字块
// gap 是固定的绝对像素值（由灯珠尺寸中位数换算），不能随框变大而变大，
// 否则合并框会级联膨胀，把远处的噪点甚至相邻数字一起吞掉。
static bool boxesNear(const cv::Rect& a, const cv::Rect& b, float gap) {
    const bool nearX = !(a.x > b.br().x + gap || b.x > a.br().x + gap);//cv::Rect::br() 返回矩形的右下角点（bottom-right）
    const bool nearY = !(a.y > b.br().y + gap || b.y > a.br().y + gap);
    return nearX && nearY;
}

// 用更高阈值把框里的"暗噪点 / 弱光晕"剔掉，只保留真正的灯珠区域。
// 真实场景里数字上方/下方常有余光、屏幕反光，不精修会把框撑大。
static cv::Rect refineBox(const cv::Mat& gray, const cv::Rect& box,
                          float hiRatio = cfg::kRefineRatio,
                          float minFill = cfg::kMinFill) {
    const cv::Rect r = box & cv::Rect(0, 0, gray.cols, gray.rows);
    if (r.width < 4 || r.height < 4) return box;

    cv::Mat sub = gray(r);
    double mn = 0.0, mx = 0.0;
    cv::minMaxLoc(sub, &mn, &mx);
    if (mx < 20.0) return box;

    cv::Mat m = (sub > mx * hiRatio);           // 0 / 255 掩码动态阈值
    std::vector<cv::Point> pts;                 
    cv::findNonZero(m, pts);                    //把掩码 m 中所有非零像素（即 255）的坐标收集到 pts 里
    if (pts.size() < 8) return box;

    const cv::Rect refined = cv::boundingRect(pts);//计算点集 pts（前面提取的所有高亮前景点）的最小外接正矩形
    if (refined.area() < minFill * r.area()) return box;   
    return cv::Rect(r.x + refined.x, r.y + refined.y,
                    refined.width, refined.height);//坐标还原
}

// -----------------------------------------------------------------------------
// 少灯补救：缺口把数字切成两半时，补一个"合并候选"
// -----------------------------------------------------------------------------
// 合并窗口只跨约 0 个灯距，一旦缺口 ≥ 1 个灯距，数字会被切成两块分别送去识别，
// 两块都会认错。这里对"投影对齐 + 靠得够近"的两块再补一个合并候选，
// 交给分类器自己选（合并框能看到完整数字，置信度通常明显更高）。
static inline float minGap1D(int a0, int a1, int b0, int b1) {//距离
    if (b0 >= a1) return static_cast<float>(b0 - a1);//把 int 显式转成 float
    if (a0 >= b1) return static_cast<float>(a0 - b1);
    return 0.0f;
}

static inline float overlapRatio(int a0, int a1, int b0, int b1) {//对齐度
    const int inter = std::min(a1, b1) - std::max(a0, b0);
    const int span = std::min(a1 - a0, b1 - b0);
    if (inter <= 0 || span <= 0) return 0.0f;
    return static_cast<float>(inter) / static_cast<float>(span);//并集/小框
}

// 两个框是不是"同一个数字"的不同候选（半截框 / 合并框 / 某个碎片）
static bool sameGroup(const cv::Rect& a, const cv::Rect& b,
                      float iouThr = 0.35f, float containThr = 0.7f) {
    const int ia = (a & b).area();
    if (ia <= 0) return false;
    const int small = std::min(a.area(), b.area());
    if (small > 0 && static_cast<float>(ia) / small > containThr) return true;
    const int uni = a.area() + b.area() - ia;
    return uni > 0 && static_cast<float>(ia) / uni > iouThr;
}

static inline float rectAspect(const cv::Rect& r) {
    return static_cast<float>(std::max(r.width, r.height)) /
           static_cast<float>(std::max(1, std::min(r.width, r.height)));//长宽比
}
//检测框的"补救生成器"——针对被缺口、遮挡或灯距切割成半截的数字框，两两配对判断后补出合并框，交给分类器再筛一次
static std::vector<cv::Rect> splitMergeCandidates(const std::vector<cv::Rect>& boxes,
                                                  float gap,
                                                  float gapMult = 4.0f,
                                                  float aspectLimit = 3.0f,
                                                  float alignStrict = 0.85f,
                                                  float alignLoose = 0.5f) {
    std::vector<cv::Rect> extra;
    for (size_t i = 0; i < boxes.size(); ++i) {
        for (size_t j = i + 1; j < boxes.size(); ++j) {
            const cv::Rect& a = boxes[i];
            const cv::Rect& b = boxes[j];
            if (std::min(std::min(a.width, a.height),
                         std::min(b.width, b.height)) < 4) continue;

            // 细长条既可能是"完整数字"（'1'），也可能是"被切下来的横线"（9 的底横）。
            // 所以不排除，而是要求它必须严格对齐（重叠 ≥ alignStrict）才允许合并；
            // 两根细长条之间不合并。
            const bool aLong = rectAspect(a) > aspectLimit;
            const bool bLong = rectAspect(b) > aspectLimit;
            if (aLong && bLong) continue; // 两根都细长 → 不合并
            const float need = (aLong || bLong) ? alignStrict : alignLoose;

            const float limit = gapMult * gap;
            const bool stacked = minGap1D(a.y, a.br().y, b.y, b.br().y) <= limit &&
                                 overlapRatio(a.x, a.br().x, b.x, b.br().x) >= need;
            const bool sideBySide = minGap1D(a.x, a.br().x, b.x, b.br().x) <= limit &&
                                    overlapRatio(a.y, a.br().y, b.y, b.br().y) >= need;
            if (stacked || sideBySide) extra.push_back(a | b);//尾部追加一个合并元素
        }
    }
    return extra;
}

static std::vector<cv::Rect> findDigitBoxes(const cv::Mat& gray) {
    double mn = 0.0, mx = 0.0;
    cv::minMaxLoc(gray, &mn, &mx);//遍历整张图，找出最小像素值和最大像素值，通过指针写回 mn、mx
    if (mx < 20.0) return {};

    cv::Mat bin;
    cv::threshold(gray, bin, mx * cfg::kDetectRatio, 255, cv::THRESH_BINARY);
    bin.convertTo(bin, CV_8U);

    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(bin, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);

    std::vector<cv::Rect> blobs;
    for (const auto& c : contours) {
        const cv::Rect r = cv::boundingRect(c);//计算轮廓的最小外接正矩形（不含旋转）
        if (r.area() >= cfg::kMinBlobArea) blobs.push_back(r);
    }
    if (blobs.empty()) return {};

    // 灯珠尺寸中位数 → 固定的合并窗口（灯珠间距大约是灯珠直径的 2~2.5 倍）
    std::vector<int> sides;
    sides.reserve(blobs.size());//reserve 预分配内存，避免后续 push_back 反复扩容，提升性能
    for (const auto& b : blobs) sides.push_back(std::min(b.width, b.height));
    std::sort(sides.begin(), sides.end());//把 sides 容器里的元素从小到大排列
    const int medianSide = sides[sides.size() / 2];
    const float gap = std::max(6.0f, cfg::kMergeGap * static_cast<float>(medianSide));

    // 贪心合并
    std::vector<bool> used(blobs.size(), false);//创建一个布尔数组，标记每个框是否已被合并。初始全为 false
    std::vector<cv::Rect> merged;
    for (size_t i = 0; i < blobs.size(); ++i) {
        if (used[i]) continue;
        cv::Rect acc = blobs[i];//累加器）：当前正在扩展的合并框
        used[i] = true;
        bool changed = true;
        while (changed) {
            changed = false;
            for (size_t j = 0; j < blobs.size(); ++j) {
                if (used[j]) continue;
                if (boxesNear(acc, blobs[j], gap)) {
                    acc |= blobs[j];
                    used[j] = true;
                    changed = true;
                }
            }
        }
        if (acc.area() >= cfg::kMinDigitArea &&
            acc.width >= cfg::kMinSide && acc.height >= cfg::kMinSide) {
            merged.push_back(acc);
        }
    }
    if (merged.empty()) return {};

    // 只保留"面积足够大"的块：单颗灯珠、噪点组这类碎片直接丢掉
    int bigArea = 0;
    for (const auto& m : merged) bigArea = std::max(bigArea, m.area());
    merged.erase(std::remove_if(merged.begin(), merged.end(),
                                [bigArea](const cv::Rect& r) {
                                    return r.area() * cfg::kMinRelArea < bigArea;
                                }),
                 merged.end());

    // 去掉被更大框包含的小框（例如噪点组连通后产生的外框）
    std::vector<cv::Rect> out;
    for (size_t i = 0; i < merged.size(); ++i) {
        bool contained = false;
        for (size_t j = 0; j < merged.size(); ++j) {
            if (i == j) continue;
            if ((merged[i] & merged[j]).area() >= 0.85 * merged[i].area()) {
                if (merged[j].area() > merged[i].area()) { contained = true; break; }
            }
        }
        if (!contained) out.push_back(refineBox(gray, merged[i]));
    }

    // ---- 少灯补救：迭代补合并候选 ----
    // 为什么要迭代：横竖各切一刀时，第一轮只能把"上半左右两块""下半左右两块"分别并起来，
    // 第二轮再并上下，才能得到完整数字。
    std::vector<cv::Rect> frontier = out;
    for (int round = 0; round < 3; ++round) {
        const std::vector<cv::Rect> raw = splitMergeCandidates(frontier, gap);
        std::vector<cv::Rect> added;
        for (const auto& b : raw) {
            if (b.area() < cfg::kMinDigitArea ||
                b.width < cfg::kMinSide || b.height < cfg::kMinSide) continue;
            // 注意这里只能用纯 IoU 判重，不能用 sameGroup：
            // 合并框完整包住"半截框"时 sameGroup 会判成包含关系（ia/small=1），
            // 那样合并框自己就被当成重复丢掉了。
            bool dup = false;
            for (const auto& c : out) {
                const int ia = (b & c).area();
                const int uni = b.area() + c.area() - ia;
                if (uni > 0 && static_cast<float>(ia) / uni > 0.95f) { dup = true; break; }
            }
            if (!dup) added.push_back(refineBox(gray, b));
        }
        if (added.empty()) break;
        out.insert(out.end(), added.begin(), added.end());
        frontier = added;
    }

    // 数字 0~9 没有一个是"横向宽 > 3 倍高"的形状（'1' 是细竖条，不是横条），
    // 所以横向细长候选基本就是"被缺口切下来的一条横线"，直接丢弃。
    // 但如果全都细长（画面里确实只有一条横线），就不过滤，避免把结果清空。
    int stripCount = 0;
    for (const auto& b : out) {
        if (b.height > 0 && b.width > 3 * b.height) ++stripCount;// 数一数有几个"横条"
    }// 关键保护：有横条，但"不全都是横条" 才执行过滤
    if (stripCount > 0 && stripCount < static_cast<int>(out.size())) {
        std::vector<cv::Rect> filtered;
        for (const auto& b : out) {
            if (!(b.height > 0 && b.width > 3 * b.height)) filtered.push_back(b);//// 只留非横条
        }
        out.swap(filtered);
    }
    return out;
}

// =============================================================================
//  3. LED 判定 + 红/蓝分类
// =============================================================================
//  这个函数干两件事：
//    (a) 判定这个 ROI 到底是不是 LED 点阵（挡掉照明灯、反光、红色氛围灯等干扰）
//    (b) 如果是，标出红/蓝（比赛要求输出颜色：0=红, 1=蓝）
// =============================================================================
enum class LedColor { Red, Blue };

static LedColor classifyColor(const cv::Mat& bgr, const cv::Rect& roi) {//classifyColor 收到的 roi = 外扩 6% 后的 r，来自 recognizeFrame 的调用
    const cv::Rect r = roi & cv::Rect(0, 0, bgr.cols, bgr.rows);//防越界
    if (r.width < 6 || r.height < 6) return LedColor::Red;   // ROI 太小时不丢候选，默认给红

    // 直接数 BGR：红 LED 的 R 远大于 B，蓝 LED 的 B 远大于 R，白光两者接近（自动跳过）
    const cv::Mat patch = bgr(r);
    int redCnt = 0, blueCnt = 0;                  // 两个计数器

    for (int y = 0; y < patch.rows; ++y) {          // 逐行
        const cv::Vec3b* p = patch.ptr<cv::Vec3b>(y); // 取第 y 行的指针（一行连续内存）
        for (int x = 0; x < patch.cols; ++x) {        // 逐列
            const int B = p[x][0], G = p[x][1], R = p[x][2];
            if (std::max(std::max(B, G), R) < 40) continue;   // 太暗，跳过
            if (R > B + 40)      ++redCnt;                   // 明显偏红
            else if (B > R + 40) ++blueCnt;                  // 明显偏蓝
        }
    }
    return (redCnt >= blueCnt) ? LedColor::Red : LedColor::Blue;  // 红多→Red，否则 Blue
}

// =============================================================================
//  4. 单帧识别
// =============================================================================
struct Detection {
    cv::Rect box;
    int digit;
    float conf;
    LedColor color;
    int second = -1;          // 次优类别（第二大概率对应的数字）
};

static std::vector<Detection> recognizeFrame(const cv::Mat& bgr,
                                             const DigitCNN& cnn) {
    cv::Mat gray;
    cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);

    const std::vector<cv::Rect> boxes = findDigitBoxes(gray);
    std::vector<Detection> out;            //正常结果：classifyColor 判出了红/蓝，且 CNN 给了数字
    out.reserve(boxes.size());            //预分配容量。 boxes 有多少个候选，out 最多也就装这么多

    for (const auto& box : boxes) {
        // 外扩一点点，保证灯珠光晕完整、且与训练时的 padding 分布接近
        const int padX = static_cast<int>(box.width * 0.06f) + 1;
        const int padY = static_cast<int>(box.height * 0.06f) + 1;
        cv::Rect r(box.x - padX, box.y - padY,
                   box.width + 2 * padX, box.height + 2 * padY);
        r &= cv::Rect(0, 0, bgr.cols, bgr.rows);

        Detection d;
        d.box = r;//填框
        d.digit = cnn.predict(bgr, r, &d.conf, nullptr, &d.second);//CNN 认字，conf 与次优类别写回
        if (d.digit < 0) continue;
        d.color = classifyColor(bgr, r);//填颜色
        out.push_back(d);
    }

    if (out.empty()) return {};

    // 同一位置组内只保留置信度最高的结果，分两步：
    //   1) 按置信度降序，同组只留最高的；
    //   2) 被"更大的框"大部分包含、且大框置信度不算太差的，让位给大框
    //      —— 大框更可能是完整数字，小框是被切下来的半截。
    //      少灯严重时半截框常常反而置信度更高，只按置信度排会被带偏。
    std::sort(out.begin(), out.end(),
              [](const Detection& x, const Detection& y) { return x.conf > y.conf; });//自定义比较器（lambda）：x.conf > y.conf 意思是"x 的置信度大于 y 时，x 排在 y 前面"
    std::vector<Detection> stage1;
    for (const auto& d : out) {
        bool dup = false;
        for (const auto& k : stage1) {//// 和已保留的每个框比
            if (sameGroup(d.box, k.box)) { dup = true; break; }// 判"是不是同一个数字的不同候选"
        }
        if (!dup) stage1.push_back(d);//保留
    }

    std::vector<Detection> kept;
    for (size_t i = 0; i < stage1.size(); ++i) {
        const int areaI = std::max(1, stage1[i].box.area());
        bool swallowed = false;
        for (size_t j = 0; j < stage1.size(); ++j) {
            if (i == j) continue;//不和自己比
            if (stage1[j].box.area() <= areaI) continue;
            const int ia = (stage1[i].box & stage1[j].box).area();// j 必须比 i 大，否则不能吞
            if (static_cast<float>(ia) / areaI > 0.7f &&
                stage1[j].conf >= cfg::kContainConf) {// 交集面积 / i 的面积 = "i 有多少落在 j 里"
                swallowed = true;
                break;
            }
        }
        if (!swallowed) kept.push_back(stage1[i]);
    }
    return kept;
}

// =============================================================================
//  5. main评测框架要求的接口
// =============================================================================
// ** 写死的模型路径（相对于程序的工作目录）**
const char* const kOnnxPath  = "digit_cnn.onnx";

// 【官方接口】color: 0 = 红, 1 = 蓝；digit: 0~9
struct Recognition {
    int color;
    int digit;
};

// 找模型文件。judge 用 fork+execv 启动本程序且不 chdir，相对路径按 judge 的 CWD 解析，
// 所以只写 "digit_cnn.onnx" 会找不到 → readNetFromONNX 抛异常 → 进程 abort。
// 策略：环境变量 → 常见位置 → 扫描子目录（不管文件夹叫什么名）。
static bool fileOk(const std::string& p) {
    std::ifstream f(p);
    return f.good();
}

// 在 dir 及其子目录（最多 depth 层）里找 digit_cnn.onnx
static std::string scanForModel(const std::string& dir, int depth) {
    if (fileOk(dir + "/digit_cnn.onnx")) return dir + "/digit_cnn.onnx";
    if (depth <= 0) return "";
    DIR* d = opendir(dir.c_str());
    if (d == nullptr) return "";
    std::string hit;
    struct dirent* e;
    int guard = 0;
    while ((e = readdir(d)) != nullptr && ++guard < 64) {
        if (e->d_name[0] == '.') continue;            // 跳过 . .. 和隐藏目录
        const std::string sub = dir + "/" + e->d_name;
        struct stat st {};
        if (stat(sub.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        hit = scanForModel(sub, depth - 1);
        if (!hit.empty()) break;
    }
    closedir(d);
    return hit;
}

static std::string modelPath() {
    if (const char* e = std::getenv("DIGIT_ONNX")) {
        if (fileOk(e)) return e;
    }
    char buf[4096] = {0};
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        std::string exeDir(buf, static_cast<std::size_t>(n));
        const std::size_t slash = exeDir.find_last_of('/');
        if (slash != std::string::npos) exeDir.resize(slash);

        // 第一轮：常见位置（快，命中率高）
        std::string d = exeDir;
        for (int up = 0; up <= 4; ++up) {
            const char* names[] = {"/digit_cnn.onnx", "/models/digit_cnn.onnx",
                                   "/src/digit_cnn.onnx"};
            for (const char* nm : names) {
                const std::string cand = d + nm;
                if (fileOk(cand)) return cand;
            }
            d += "/..";
        }
        // 第二轮：不管文件夹叫什么名，扫子目录（最多 2 层）
        d = exeDir;
        for (int up = 0; up <= 3; ++up) {
            const std::string hit = scanForModel(d, 2);
            if (!hit.empty()) return hit;
            d += "/..";
        }
    }
    return "digit_cnn.onnx";
}

// 【官方接口】评测程序每帧调用一次，必须返回一个确定答案。
Recognition recognize(const cv::Mat& bgr) {
    // 模型只加载一次；加载失败不能让进程崩掉（否则 judge 会全补 0,0）
    static DigitCNN* cnn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        try {
            cnn = new DigitCNN(modelPath());
        } catch (const cv::Exception& e) {
            std::cerr << "[digit] model load failed: " << e.what() << "\n";
        }
    }
    if (cnn == nullptr) return {0, 0};

    const std::vector<Detection> dets = recognizeFrame(bgr, *cnn);
    if (dets.empty()) return {0, 0};

    // 画面里只有一个数字，取面积最大的那个结果
    const auto it = std::max_element(
        dets.begin(), dets.end(),
        [](const Detection& a, const Detection& b) { return a.box.area() < b.box.area(); });//max_element 要的是'小于'比较器，它内部用这个判据找'不小于任何其他元素'的那个

    // ---- 抗干扰：识别出 9 时，检查它是不是"5 被多加了一颗灯" ----
    // 比赛组会在数字上额外点灯珠，5 和 9 只差一颗灯（字模 10000 vs 10001），
    // 所以被干扰的 5 会判成 9。这种帧的特征是：次优类别正好是 5，且置信度不高。
    // 判据来源：真 9 且次优为 5 时 conf 最低 0.931（合成集 19 张 + 实拍 1 帧），
    //          伪 9 的 conf 最高 0.891，两者之间取 0.90。
    static int   last_digit = -1;        // 上一次确定的数字（-1 表示还没有）
    static float last_conf  = 0.0f;      // 上一次确定的置信度

    int d = it->digit;
    const float conf = it->conf;

    if (d == 9 && it->second == 5 && conf < cfg::kGhostConf) {
        // 可疑：有可信历史就沿用，没有就按"次优是 5"这个强先验给 5
        d = (last_digit >= 0 && last_conf >= cfg::kConfHigh) ? last_digit : 5;
    }

    if (conf >= cfg::kConfHigh) {
        last_digit = d;                  // 确定，更新历史
        last_conf  = conf;
    }

    return {it->color == LedColor::Blue ? 1 : 0, d};//color: 0 = 红, 1 = 蓝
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
