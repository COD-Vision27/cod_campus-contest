// RoboMaster 校赛裁判接口版：单文件 C++17，HSV + 自适应形态学 + 多模板匹配。
// 裁判协议以主办方提供的 judge/frame_protocol.hpp 为准。
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#ifdef RM_ENABLE_VIDEO
#include <opencv2/videoio.hpp>
#include <opencv2/highgui.hpp> // 知识点：图像窗口、键盘事件
#endif
// 使用主办方提供的真实协议头文件；离线测试时可以不安装裁判系统。
#if __has_include("judge/frame_protocol.hpp")
#include "judge/frame_protocol.hpp"
#define RM_HAS_JUDGE 1
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#else
#define RM_HAS_JUDGE 0
#endif
#include <chrono>
#include <cstdint>
#include <cstring>
#include <csignal>
#include <limits>
#include <thread>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h> // isatty：检测是否在交互式终端运行
#endif

// 知识点：结构体、默认成员初始化。集中保存自动识别的默认参数。
struct VisionConfig {
    cv::Rect boardRoi{0,0,0,0}; // 0x0 => full image; optional physical board ROI
    int minSaturation=90, minValue=70;
    int minForeground=60, minHeight=18;
    double shapeMax=1.10, marginMin=0.050, competingMargin=0.30; // 放宽字形距离和最小区分度，保留多目标拒识
    double minSupportRatio=0.45; // avoid treating a small digit stroke as the whole digit
    double minFilledRatio=0.045;
    int maxCandidates=50;


};
// 知识点：结构体。-1 表示拒识，score 是距离而非概率。
struct VisionResult {
    int color=-1, digit=-1;
    double score=999, margin=0; // shape score is a distance, NOT a probability
    cv::Rect bbox;
    int plausibleCandidates=0;
    std::string reason="no target";
};

// Normalize glyph geometry (translation, uniform scale), retaining 64x64 dot pattern.
// 知识点：外接矩形、等比例缩放、二值化、ROI 居中。
static cv::Mat normalizeGlyph(const cv::Mat& input) {
    if(input.empty()||input.type()!=CV_8UC1)return {};
    std::vector<cv::Point> points;
    cv::findNonZero(input,points);
    if(points.empty())return {};
    cv::Rect box=cv::boundingRect(points);
    if(box.height<8||box.width<2)return {};
    double scale=48.0/std::max(box.width,box.height);
    int w=std::max(1,cvRound(box.width*scale)),h=std::max(1,cvRound(box.height*scale));
    cv::Mat resized,binary;
    cv::resize(input(box),resized,cv::Size(w,h),0,0,cv::INTER_AREA);
    cv::threshold(resized,binary,40,255,cv::THRESH_BINARY);
    cv::Mat out=cv::Mat::zeros(64,64,CV_8UC1);
    binary.copyTo(out(cv::Rect((64-w)/2,(64-h)/2,w,h)));
    return out;
}

// 知识点：中位数、连通域、最近邻距离。估计灯点直径和间距。
static double median(std::vector<double> v, double fallback) {
    if(v.empty()) return fallback;
    std::sort(v.begin(),v.end()); return v[v.size()/2];
}
static int adaptiveKernel(const cv::Mat& mask) {
    cv::Mat labels,stats,centers;
    int n=cv::connectedComponentsWithStats(mask,labels,stats,centers,8);
    std::vector<double> sizes, gaps;
    std::vector<cv::Point2d> dots;
    for(int i=1;i<n;++i) {
        int w=stats.at<int>(i,cv::CC_STAT_WIDTH), h=stats.at<int>(i,cv::CC_STAT_HEIGHT);
        if(stats.at<int>(i,cv::CC_STAT_AREA)<3 || std::max(w,h)>2.2*std::min(w,h)) continue;
        sizes.push_back(std::sqrt(double(w)*h));
        dots.emplace_back(centers.at<double>(i,0),centers.at<double>(i,1));
    }
    double d=median(sizes,4);
    if(dots.size()<=2000) for(size_t i=0;i<dots.size();++i) {
        double best=1e9;
        for(size_t j=0;j<dots.size();++j) if(i!=j) {
            double dist=cv::norm(dots[i]-dots[j]);
            if(dist>=d*.8 && dist<=d*7) best=std::min(best,dist);
        }
        if(best<1e9) gaps.push_back(best);
    }
    return std::clamp(cvRound(median(gaps,2*d)-d+3),3,81)|1;
}
// 知识点：膨胀、腐蚀、闭运算。横向与纵向分别连接，减少孔洞被填满的风险。
static cv::Mat connectDots(const cv::Mat& mask,int k) {
    cv::Mat a,b,c;
    auto horizontal=cv::getStructuringElement(cv::MORPH_RECT,cv::Size(k,1));
    auto vertical=cv::getStructuringElement(cv::MORPH_RECT,cv::Size(1,k));
    cv::dilate(mask,a,horizontal); cv::erode(a,b,horizontal);
    cv::dilate(b,a,vertical); cv::erode(a,c,vertical);
    cv::bitwise_or(mask,c,c); return c;
}
// 知识点：连通域、最近邻、中位数、图的广度优先遍历。
// 只在灯点能可靠分离时去除孤立干扰；连成笔画的图像保留原样。
static cv::Mat cleanIsolatedDots(const cv::Mat& raw) {
    cv::Mat labels, stats, centers;
    const int n=cv::connectedComponentsWithStats(raw,labels,stats,centers,8);
    if(n<9 || n>241) return raw;
    std::vector<double> areas;
    for(int i=1;i<n;++i) {
        const int a=stats.at<int>(i,cv::CC_STAT_AREA);
        if(a>=3) areas.push_back(a);
    }
    if(areas.size()<8) return raw;
    const double typical=median(areas,1);
    std::vector<int> ids;
    std::vector<cv::Point2d> dots;
    int support=0;
    const int total=cv::countNonZero(raw);
    for(int i=1;i<n;++i) {
        const int a=stats.at<int>(i,cv::CC_STAT_AREA);
        const int w=stats.at<int>(i,cv::CC_STAT_WIDTH);
        const int h=stats.at<int>(i,cv::CC_STAT_HEIGHT);
        if(a<3 || a<0.2*typical || a>3.5*typical ||
           std::max(w,h)>2.4*std::min(w,h)) continue;
        ids.push_back(i);
        dots.emplace_back(centers.at<double>(i,0),centers.at<double>(i,1));
        support+=a;
    }
    if(ids.size()<8 || support<0.75*total) return raw;
    std::vector<double> nearest;
    for(size_t i=0;i<dots.size();++i) {
        double d=1e9;
        for(size_t j=0;j<dots.size();++j)
            if(i!=j) d=std::min(d,cv::norm(dots[i]-dots[j]));
        nearest.push_back(d);
    }
    const double pitch=median(nearest,0);
    if(pitch<2 || pitch>std::max(raw.rows,raw.cols)*0.5) return raw;
    std::vector<int> group(ids.size(),-1), sizes, counts;
    for(size_t i=0;i<ids.size();++i) {
        if(group[i]>=0) continue;
        const int g=static_cast<int>(sizes.size());
        std::vector<size_t> queue{i}; group[i]=g;
        int area=0;
        for(size_t p=0;p<queue.size();++p) {
            const size_t u=queue[p];
            area+=stats.at<int>(ids[u],cv::CC_STAT_AREA);
            for(size_t v=0;v<dots.size();++v) {
                if(group[v]<0 && cv::norm(dots[u]-dots[v])<=1.5*pitch) {
                    group[v]=g; queue.push_back(v);
                }
            }
        }
        sizes.push_back(area);counts.push_back(static_cast<int>(queue.size()));
    }
    const int best=static_cast<int>(std::max_element(sizes.begin(),sizes.end())-sizes.begin());
    if(counts[best]<6 || sizes[best]<0.72*total) return raw;
    std::vector<unsigned char> keep(n,0);
    for(size_t i=0;i<ids.size();++i) if(group[i]==best) keep[ids[i]]=255;
    cv::Mat clean=cv::Mat::zeros(raw.size(),CV_8UC1);
    for(int y=0;y<raw.rows;++y) {
        const int* src=labels.ptr<int>(y); auto* dst=clean.ptr<unsigned char>(y);
        for(int x=0;x<raw.cols;++x) dst[x]=keep[src[x]];
    }
    return clean;
}

// 知识点：ROI、像素统计、形态学、数字笔画结构。
// 用当前字形自身宽高定位左右两侧，不使用颜色、帧号或固定坐标。
// 5、6、8、9 的竖笔画不同；只在证据充分时给矛盾类别增加距离。
static std::array<double,10> structurePenalty(const cv::Mat& glyph) {
    std::array<double,10> penalty{};
    std::vector<cv::Point> points; cv::findNonZero(glyph,points);
    if(points.empty()) return penalty;
    const cv::Rect b=cv::boundingRect(points);
    if(b.height<20 || b.width<10 || b.width>1.1*b.height) return penalty;
    const cv::Mat raw=glyph(b);
    const auto coverage=[&](bool right,bool lower) {
        const int w=std::max(2,cvRound(raw.cols*0.23));
        const int x=right?raw.cols-w:0;
        const int y0=cvRound(raw.rows*(lower?0.64:0.17));
        const int y1=cvRound(raw.rows*(lower?0.84:0.37));
        int rows=0;
        for(int y=y0;y<y1;++y) {
            if(cv::countNonZero(raw(cv::Rect(x,y,w,1)))>0) ++rows;
        }
        return double(rows)/std::max(1,y1-y0);
    };
    const double ul=coverage(false,false), ur=coverage(true,false);
    const double ll=coverage(false,true), lr=coverage(true,true);
    // 左上、右下是这四类的共同笔画；不足时不使用结构辅助。
    if(ul<0.45 || lr<0.45) return penalty;
    const auto state=[](double v,double opposite) {
        if(v>=0.45 && v>=0.55*opposite) return 1;
        if(v<=0.18 && v<=0.30*opposite) return 0;
        return -1; // 证据不够：保持中立，不强行判断。
    };
    const int upperRight=state(ur,ul), lowerLeft=state(ll,lr);
    if(upperRight<0 || lowerLeft<0) return penalty;
    for(const int d : {5,6,8,9}) {
        const int expectedUR=(d==8||d==9)?1:0;
        const int expectedLL=(d==6||d==8)?1:0;
        penalty[d]=0.30*((upperRight!=expectedUR)+(lowerLeft!=expectedLL));
    }
    return penalty;
}

// 知识点：类、封装、数组、vector。模板与识别函数集中管理。
class LedRecognizer {
    VisionConfig cfg_;
    std::array<std::vector<cv::Mat>,10> glyphTemplates_,distanceMaps_;
    struct ProposedRegion { cv::Rect box;int pixels; };
    struct Match {int color=-1,digit=-1,pixels=0;double score=999,margin=0;cv::Rect box;};

    static cv::Mat distanceMap(const cv::Mat& glyph) {
        cv::Mat inverse,dst;
        cv::bitwise_not(glyph,inverse);
        cv::distanceTransform(inverse,dst,cv::DIST_L2,3);
        return dst;
    }
    static double averageAtForeground(const cv::Mat& distances,const cv::Mat& foreground) {
        return cv::mean(distances,foreground)[0];
    }
    std::array<cv::Mat,2> makeColorMasks(const cv::Mat& hsv, int minS, int minV, bool smooth) const {
        // 知识点：HSV、inRange、红色跨越色相边界、掩膜合并。
        cv::Mat r1,r2,r,b;
        cv::inRange(hsv,cv::Scalar(0,minS,minV),
                     cv::Scalar(17,255,255),r1);
        cv::inRange(hsv,cv::Scalar(165,minS,minV),
                     cv::Scalar(179,255,255),r2);
        cv::bitwise_or(r1,r2,r);
        cv::inRange(hsv,cv::Scalar(88,minS,minV),
                     cv::Scalar(145,255,255),b);
        if(smooth) { cv::medianBlur(r,r,3); cv::medianBlur(b,b,3); }
        return {r,b};
    }
    std::vector<ProposedRegion> candidates(const cv::Mat& fullMask) const {
        std::vector<ProposedRegion> result;
        if(cv::countNonZero(fullMask)<cfg_.minForeground)return result;
        // 知识点：ROI 加速。仅处理有颜色前景的范围，外留 81 像素，
        // 大于最大闭运算核的作用半径；最后将坐标还原到全图。
        const cv::Rect bounds=cv::boundingRect(fullMask);
        const int pad=81;
        const cv::Rect work=cv::Rect(bounds.x-pad,bounds.y-pad,
              bounds.width+2*pad,bounds.height+2*pad)&cv::Rect(0,0,fullMask.cols,fullMask.rows);
        const cv::Mat mask=fullMask(work).clone();
        // 多尺度闭运算：适应小数字和大间距点阵。
        int base=adaptiveKernel(mask);
        std::vector<int> scales{3,base, std::min(81,base*2+1),11,21,31,41,51};
        std::sort(scales.begin(),scales.end());
        scales.erase(std::unique(scales.begin(),scales.end()),scales.end());
        for(int k : scales) {
            cv::Mat joined=connectDots(mask,k);
            cv::Mat square;
            if(k==1)square=mask;
            else {
                cv::Mat kernel=cv::getStructuringElement(cv::MORPH_RECT,cv::Size(k,k));
                cv::morphologyEx(mask,square,cv::MORPH_CLOSE,kernel);
                cv::bitwise_or(joined,square,joined);
            }
            cv::Mat labels,stats,centroids;
            int n=cv::connectedComponentsWithStats(joined,labels,stats,centroids,8);
            for(int i=1;i<n;++i) {
                int x=stats.at<int>(i,cv::CC_STAT_LEFT),y=stats.at<int>(i,cv::CC_STAT_TOP);
                int w=stats.at<int>(i,cv::CC_STAT_WIDTH),h=stats.at<int>(i,cv::CC_STAT_HEIGHT);
                if(h<cfg_.minHeight||w<2||w*h<50)continue;
                int pix=cv::countNonZero(mask(cv::Rect(x,y,w,h)));
                if(pix<cfg_.minForeground||pix/double(w*h)<cfg_.minFilledRatio)continue;
                if(w>0.95*fullMask.cols&&h>0.95*fullMask.rows)continue;
                // Reduce redundant detections across close kernel sizes.
                bool exists=false;
                for(const auto& r:result) {
                    if(std::abs(r.box.x-x)<=2 && std::abs(r.box.y-y)<=2 &&
                       std::abs(r.box.br().x-(x+w))<=2&&std::abs(r.box.br().y-(y+h))<=2) {
                        exists=true;break;
                    }
                }
                if(!exists) result.push_back({cv::Rect(x,y,w,h),pix});
            }
        }
        std::sort(result.begin(),result.end(),[](const auto& a,const auto& b){return a.pixels>b.pixels;});
        if(result.size()>size_t(cfg_.maxCandidates))result.resize(cfg_.maxCandidates);
        for(auto& region:result) { region.box.x+=work.x; region.box.y+=work.y; }
        return result;
    }
    static bool sameTarget(const cv::Rect& a,const cv::Rect& b) {
        const int overlap=(a&b).area();
        return overlap/double(std::max(1,std::min(a.area(),b.area()))) >= .6;
    }
public:
    explicit LedRecognizer(VisionConfig cfg={}) : cfg_(std::move(cfg)) {}
    // 知识点：imread、文件读取、二值化。只在启动时执行一次。
    void loadTemplates();
    VisionResult recognizeFrame(const cv::Mat& bgr) const {
        VisionResult answer;
        if(bgr.empty()||bgr.type()!=CV_8UC3)return answer;
        const cv::Rect imageBounds(0,0,bgr.cols,bgr.rows);
        cv::Rect crop=cfg_.boardRoi;
        if(crop.width==0||crop.height==0)crop=imageBounds;
        if((crop&imageBounds)!=crop)return answer;
        cv::Mat raw=bgr(crop),view;
        const double factor=std::min({1.0,1440.0/raw.cols,1080.0/raw.rows});
        if(factor<1.0)cv::resize(raw,view,cv::Size(),factor,factor,cv::INTER_AREA);
        else view=raw;
        cv::Mat hsv;
        cv::cvtColor(view,hsv,cv::COLOR_BGR2HSV);
        // 优先运行原识别器。失败才使用不同阈值重复识别同一帧。
        VisionResult primary=recognizePass(hsv,crop,factor,cfg_.minSaturation,cfg_.minValue,true);
        if(primary.color>=0&&primary.digit>=0) return primary;
        // 明确存在竞争目标时不靠放宽阈值来强行选择。
        if(primary.reason=="multiple plausible digits") return primary;
        VisionResult rescueA=recognizePass(hsv,crop,factor,65,45,true);
        if(rescueA.color<0||rescueA.digit<0) return primary;
        VisionResult rescueB=recognizePass(hsv,crop,factor,50,35,false);
        // 同一帧两套掩膜须给出相同数字、颜色和重叠位置。
        // 不使用上一帧结果；不依据时间、奇偶、帧号猜测数字。
        if(rescueB.color==rescueA.color&&rescueB.digit==rescueA.digit&&
           sameTarget(rescueA.bbox,rescueB.bbox)) {
            rescueA.reason="threshold consensus";
            return rescueA;
        }
        primary.reason="rescue uncertain";
        return primary;
    }
private:
    VisionResult recognizePass(const cv::Mat& hsv,const cv::Rect& crop,double factor,
                               int minS,int minV,bool smooth) const {
        VisionResult answer;
        auto masks=makeColorMasks(hsv,minS,minV,smooth);
        // First identify complete illuminated regions; a single vertical segment
        // may resemble "1" perfectly, but must not outrank a complete "8".
        std::array<std::vector<ProposedRegion>,2> regions{candidates(masks[0]),candidates(masks[1])};
        int largestSupport=std::max(cv::countNonZero(masks[0]),cv::countNonZero(masks[1]));
        std::vector<Match> possible;
        for(int color=0;color<2;++color) {
            for(const auto& region:regions[color]) {
                if(region.pixels < cfg_.minSupportRatio*largestSupport)continue;
                // 连点用于定位；匹配仍使用原始点阵，以兼容视频提取的模板。
                cv::Mat cleaned=cleanIsolatedDots(masks[color](region.box));
                // 原始点阵与去噪点阵均参与匹配，避免误删有效笔画。
                const cv::Mat original=masks[color](region.box);
                std::vector<cv::Mat> samples{original};
                if(cv::countNonZero(original!=cleaned)>0) samples.push_back(cleaned);
                for(const cv::Mat& sample : samples) {
                cv::Mat glyph=normalizeGlyph(sample);
                if(glyph.empty())continue;
                cv::Mat dm=distanceMap(glyph);
                std::array<double,10> distance;
                for(int d=0;d<10;++d) {
                    double closest=1e9;
                    for(size_t i=0;i<glyphTemplates_[d].size();++i) {
                        // 知识点：双向距离变换匹配，兼顾缺失和多余灯点。
                        const double err=0.5*(averageAtForeground(distanceMaps_[d][i],glyph)+
                                                averageAtForeground(dm,glyphTemplates_[d][i]));
                        closest=std::min(closest,err);
                    }
                    distance[d]=closest;
                }
                // 知识点：多特征融合，模板距离为主、笔画结构为辅。
                const auto penalty=structurePenalty(glyph);
                std::array<double,10> combined=distance;
                for(int d=0;d<10;++d) combined[d]+=penalty[d];
                std::array<int,10> order{{0,1,2,3,4,5,6,7,8,9}};
                std::sort(order.begin(),order.end(),[&](int a,int b){return combined[a]<combined[b];});
                const double score=combined[order[0]],margin=combined[order[1]]-score;
                // 结构证据只作为软惩罚，不再一票否决。
                if(distance[order[0]]>cfg_.shapeMax||margin<cfg_.marginMin)continue;
                // Transform cropped and resized region to original pixel coordinates.
                cv::Rect rect(
                    crop.x+cvRound(region.box.x/factor),
                    crop.y+cvRound(region.box.y/factor),
                    cvRound(region.box.width/factor),cvRound(region.box.height/factor));
                possible.push_back({color,order[0],region.pixels,score,margin,rect});
                }
            }
        }
        answer.plausibleCandidates=int(possible.size());
        if(possible.empty())return answer;
        std::sort(possible.begin(),possible.end(),[](const Match& a,const Match& b){return a.score<b.score;});
        const Match& best=possible.front();
        answer.color=best.color;answer.digit=best.digit;answer.score=best.score;
        answer.margin=best.margin;answer.bbox=best.box;answer.reason="ok";
        for(size_t i=1;i<possible.size();++i) {
            const auto& competitor=possible[i];
            if(sameTarget(best.box,competitor.box))continue;
            if((competitor.color!=best.color||competitor.digit!=best.digit)&&
               competitor.score-best.score<cfg_.competingMargin) {
                answer.color=-1;answer.digit=-1;answer.reason="multiple plausible digits";
                break;
            }
        }
        return answer;
    }
};

// ===== 读取外部数字模板：保留原来的多模板识别算法 =====
// 知识点：文件路径、目录遍历、字符串、数组、imread、二值化。
// 图片名称采用 0.png、0_01.png 等规则，首字符就是数字标签。
// 这些 PNG 已统一为 64×64，不能再次裁剪归一化，否则会改变旧版匹配特征。
void LedRecognizer::loadTemplates() {
    namespace fs = std::filesystem;
    const fs::path directory = "templates";
    if (!fs::is_directory(directory)) {
        throw std::runtime_error("找不到 templates 文件夹，请在工程根目录运行程序");
    }

    // 知识点：vector、范围 for 循环、sort。按文件名排序，确保读取顺序稳定。
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (entry.is_regular_file() && entry.path().extension() == ".png") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());

    for (const auto& path : files) {
        const std::string name = path.stem().string();
        if (name.empty() || name[0] < '0' || name[0] > '9') continue;
        // 只接受单数字名，或数字加下划线及编号，避免误读无关图片。
        if (name.size() > 1 && (name.size() < 3 || name[1] != '_' ||
            !std::all_of(name.begin() + 2, name.end(), [](char c) {
                return c >= '0' && c <= '9';
            }))) continue;
        const int digit = name[0] - '0';

        // 知识点：imread 灰度读图、empty() 检查、Size 比较。
        const cv::Mat source = cv::imread(path.string(), cv::IMREAD_GRAYSCALE);
        if (source.empty() || source.size() != cv::Size(64, 64)) {
            throw std::runtime_error("模板无法读取或尺寸不是 64×64：" + path.string());
        }
        // 知识点：固定阈值二值化，保持与原版 PNG 解码后的处理一致。
        cv::Mat glyph;
        cv::threshold(source, glyph, 127, 255, cv::THRESH_BINARY);
        if (cv::countNonZero(glyph) == 0) {
            throw std::runtime_error("模板没有有效前景：" + path.string());
        }
        // 知识点：vector::push_back、多模板分类、距离变换预计算。
        glyphTemplates_[digit].push_back(glyph);
        distanceMaps_[digit].push_back(distanceMap(glyph));
    }
    for (int digit = 0; digit < 10; ++digit) {
        if (glyphTemplates_[digit].empty()) {
            throw std::runtime_error("缺少数字模板：" + std::to_string(digit));
        }
    }
}

namespace {
// ===== 裁判接口与终端输出 =====
// 保持裁判示例中的结构体、函数签名、编码与逐帧提交格式。
struct Recognition { int color; int digit; };
LedRecognizer& reader() {
    static LedRecognizer instance;
    static const bool loaded = [] { instance.loadTemplates(); return true; }();
    (void)loaded;
    return instance;
}
Recognition recognize(const cv::Mat& bgr) {
    const VisionResult result=reader().recognizeFrame(bgr);
    return {result.color,result.digit};
}
bool valid(const Recognition& r) {
    return r.color>=0 && r.color<=1 && r.digit>=0 && r.digit<=9;
}
bool terminalColors() {
#if defined(__unix__) || defined(__APPLE__)
    const char* term=std::getenv("TERM");
    return ::isatty(STDOUT_FILENO) && term && std::string(term)!="dumb" && !std::getenv("NO_COLOR");
#else
    return false;
#endif
}
// 知识点：ANSI 颜色、条件运算符、字符串输出。彩色仅用于终端，CSV 始终为纯数字。
void printResult(std::uint64_t frameId, const Recognition& r, bool colored) {
    const bool ok=valid(r);
    const char* hue=!ok?"\033[33m":r.color==0?"\033[1;31m":"\033[1;34m";
    std::cout << "帧编号：" << frameId << " | 颜色：";
    if(colored)std::cout<<hue;
    std::cout<<(ok?(r.color==0?"红色":"蓝色"):"未知")
             <<" | 数字："<<(ok?std::to_string(r.digit):"--");
    if(colored)std::cout<<"\033[0m";
    std::cout<<" | "<<(ok?"有效输出":"拒绝识别")<<std::endl;
}
struct Console {
    bool colored=terminalColors();
    std::uint64_t total=0,accepted=0;
    std::uint64_t streak=0,longest=0,missing=0,lastFrame=0;
    bool haveFrame=false;
    double elapsedMs=0,maxMs=0;
    Recognition previous{-2,-2};
    std::chrono::steady_clock::time_point last{};
    void update(std::uint64_t id,const Recognition& r,double ms) {
        // 知识点：计数器、时间测量。连续有效不是连续正确。
        if(haveFrame&&id!=lastFrame+1) {
            if(id>lastFrame) missing+=id-lastFrame-1;
            streak=0;
        }
        lastFrame=id;haveFrame=true;
        ++total;
        if(valid(r)) {++accepted;++streak;longest=std::max(longest,streak);}
        else streak=0;
        elapsedMs+=ms;maxMs=std::max(maxMs,ms);
        const auto now=std::chrono::steady_clock::now();
        if(r.color!=previous.color||r.digit!=previous.digit||now-last>=std::chrono::seconds(1)) {
            printResult(id,r,colored); previous=r;last=now;
        }
    }
    void summary(double fps=0) const {
        std::cout<<"总处理帧数："<<total<<" | 有效输出："<<accepted
                 <<" | 拒识："<<total-accepted<<" | 有效输出率："<<std::fixed<<std::setprecision(2)
                 <<(total?100.0*accepted/total:0.0)<<"%（不是准确率）\n";
        std::cout<<"最长连续有效输出："<<longest<<" 帧";
        if(fps>0) std::cout<<"（视频约 "<<longest/fps<<" 秒）";
        std::cout<<" | 接收帧编号缺口："<<missing<<" 帧\n";
        std::cout<<"平均识别耗时："<<(total?elapsedMs/total:0.0)<<" ms | 最大："<<maxMs
                 <<" ms | 仅算法吞吐估计："<<(elapsedMs>0?1000.0*total/elapsedMs:0.0)<<" FPS\n";
    }
};
volatile std::sig_atomic_t stopped=0;
void stopHandler(int) { stopped=1; }
void appendPrediction(std::ofstream& out,std::uint64_t id,const Recognition& r) {
    // 官方格式：无标题行、无中文、无颜色转义、逐行 flush。
    out<<id<<','<<r.color<<','<<r.digit<<'\n';out.flush();
    if(!out)throw std::runtime_error("无法写入预测结果文件");
}
#if RM_HAS_JUDGE
// 知识点：POSIX 共享内存、只读 mmap、RAII、原子序列校验。
// 不写共享内存，不控制裁判计时，不使用历史结果代替当前帧。
struct Mapping {
    void* address=MAP_FAILED; std::size_t size=0;
    ~Mapping(){if(address!=MAP_FAILED)munmap(address,size);}
};
int runJudge(const std::string& outputPath) {
    (void)reader(); // 提前读取模板，避免第一帧承担初始化开销。
    const int fd=shm_open(judge::kDefaultSharedMemoryName,O_RDONLY,0);
    if(fd<0)throw std::runtime_error("共享内存未就绪，请先启动 vision_judge");
    struct stat info{};
    if(fstat(fd,&info)!=0||info.st_size<0||
       static_cast<std::uint64_t>(info.st_size)<sizeof(judge::SharedFrameHeader)) {
        close(fd);throw std::runtime_error("共享内存大小无效");
    }
    Mapping mapping;
    mapping.size=static_cast<std::size_t>(info.st_size);
    mapping.address=mmap(nullptr,mapping.size,PROT_READ,MAP_SHARED,fd,0);
    close(fd);
    if(mapping.address==MAP_FAILED)throw std::runtime_error("共享内存映射失败");
    const auto* header=static_cast<const judge::SharedFrameHeader*>(mapping.address);
    const auto* pixels=reinterpret_cast<const unsigned char*>(header+1);
    const auto pixelCapacity=mapping.size-sizeof(*header);
    const auto parent=std::filesystem::path(outputPath).parent_path();
    if(!parent.empty())std::filesystem::create_directories(parent);
    std::ofstream output(outputPath,std::ios::app);
    if(!output)throw std::runtime_error("无法打开预测文件："+outputPath);
    bool haveLast=false;
    std::uint64_t lastId=0;
    std::vector<unsigned char> local;
    Console display;
    std::cout<<"RoboMaster 裁判模式 | 等待新图像 | 输出："<<outputPath<<std::endl;
    while(!stopped) {
        const auto before=__atomic_load_n(&header->sequence,__ATOMIC_ACQUIRE);
        if((before&1U)||before==0||header->magic!=judge::kFrameMagic) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));continue;
        }
        const auto frameId=header->frame_id;
        const auto width=header->width;
        const auto height=header->height;
        const auto stride=header->stride;
        const auto dataSize=header->data_size;
        const bool headerOK=header->version==judge::kFrameProtocolVersion&&
            header->header_size==sizeof(*header)&&header->pixel_format==judge::kPixelFormatBgr8&&
            width>0&&height>0&&width<=std::numeric_limits<int>::max()&&height<=std::numeric_limits<int>::max()&&
            static_cast<std::uint64_t>(stride)>=static_cast<std::uint64_t>(width)*3U&&
            static_cast<std::uint64_t>(stride)*height==dataSize&&dataSize<=pixelCapacity;
        // 先确认头部读取期间没有写入，再决定是否退出或复制像素。
        const auto checked=__atomic_load_n(&header->sequence,__ATOMIC_ACQUIRE);
        if(before!=checked||(checked&1U))continue;
        if(!headerOK)throw std::runtime_error("裁判共享帧头无效");
        if(haveLast&&frameId==lastId) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));continue;
        }
        local.resize(static_cast<std::size_t>(dataSize));
        std::memcpy(local.data(),pixels,local.size());
        // 原子屏障：像素复制完成后再检查序列，避免接受正在更新的帧。
        __atomic_thread_fence(__ATOMIC_ACQ_REL);
        const auto after=__atomic_load_n(&header->sequence,__ATOMIC_ACQUIRE);
        if(before!=after||(after&1U))continue;
        haveLast=true;lastId=frameId;
        // 知识点：cv::Mat 外部缓冲区构造，stride 指每行字节数（包括填充）。
        const cv::Mat image(static_cast<int>(height),static_cast<int>(width),CV_8UC3,
                            local.data(),static_cast<std::size_t>(stride));
        const auto begin=std::chrono::steady_clock::now();
        const Recognition r=recognize(image);
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
        appendPrediction(output,frameId,r);
        display.update(frameId,r,ms);
    }
    display.summary();return 0;
}
#else
int runJudge(const std::string&) {
    throw std::runtime_error("本次编译未找到 judge/frame_protocol.hpp；请将 main.cpp 放入官方工程重新编译");
}
#endif
#ifdef RM_ENABLE_VIDEO
// 离线验证使用同一识别器；imshow 仅用于观察，不参与识别。
int runVideo(const std::string& path,const std::string& csvPath,bool previewEnabled) {
    (void)reader();
    cv::VideoCapture capture(path);
    if(!capture.isOpened())throw std::runtime_error("无法读取视频："+path);
    std::ofstream out(csvPath,std::ios::trunc);
    if(!out)throw std::runtime_error("无法打开离线结果文件："+csvPath);
    Console display;cv::Mat frame;std::uint64_t id=0;
    std::cout<<"离线测试（不连接裁判） | "<<path<<std::endl;
    const std::string window="RoboMaster - Live Recognition";
    if(previewEnabled) { cv::namedWindow(window,cv::WINDOW_NORMAL); cv::resizeWindow(window,960,640); }
    const double fps=capture.get(cv::CAP_PROP_FPS);
    const int delay=(std::isfinite(fps)&&fps>=1&&fps<=240)?std::max(1,cvRound(1000.0/fps)):33;
    if(previewEnabled) std::cout<<"空格暂停/继续，Q 或 Esc 退出预览"<<std::endl;
    while(!stopped&&capture.read(frame)) {
        // 知识点：结构体、单次识别；显示和 CSV 使用同一个结果。
        const auto begin=std::chrono::steady_clock::now();
        const auto result=reader().recognizeFrame(frame);
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
        const Recognition r{result.color,result.digit};
        appendPrediction(out,id,r);display.update(id,r,ms);
        if(!previewEnabled) { ++id; continue; }
        // 知识点：clone 深拷贝，避免绘制改变原始图像。
        cv::Mat preview=frame.clone();
        const bool ok=valid(r);
        const cv::Scalar color=!ok?cv::Scalar(0,220,255):r.color==0?cv::Scalar(0,0,255):cv::Scalar(255,100,30);
        const cv::Rect box=result.bbox & cv::Rect(0,0,frame.cols,frame.rows);
        if(ok&&box.area()>0)cv::rectangle(preview,box,color,2);
        // putText 使用 ASCII，避免 OpenCV 默认字体无法显示中文。
        const std::string label="Frame "+std::to_string(id)+" | "+(ok?(r.color==0?"RED ":"BLUE ")+std::to_string(r.digit):"UNKNOWN --");
        const double scale=std::max(0.4,std::min(1.0,frame.cols/650.0));
        cv::rectangle(preview,cv::Rect(0,0,preview.cols,std::min(40,preview.rows)),cv::Scalar(0,0,0),cv::FILLED);
        cv::putText(preview,label,cv::Point(5,std::min(28,preview.rows-1)),cv::FONT_HERSHEY_SIMPLEX,scale,color,2,cv::LINE_AA);
        // 知识点：imshow 显示图像；waitKey 刷新窗口并读取键盘。
        cv::imshow(window,preview);++id;
        // 不使用 WND_PROP_VISIBLE 判断退出：部分 Linux 窗口后端不支持此属性。
        // 仅根据 Q、Esc、停止信号或视频结束退出，避免首帧误退出。
        int key=cv::waitKey(delay);
        if(key==32) {
            do {key=cv::waitKey(50);} while(!stopped&&key!=32&&key!=27&&key!='q'&&key!='Q');
        }
        if(key==27||key=='q'||key=='Q')break;
    }
    if(previewEnabled) cv::destroyAllWindows();
    display.summary(std::isfinite(fps)&&fps>0?fps:0);if(!id)throw std::runtime_error("没有读取到视频帧");return 0;
}
#endif
} // namespace

int main(int argc,char** argv) {
    try {
        std::signal(SIGINT,stopHandler);std::signal(SIGTERM,stopHandler);
        const std::string mode=argc>1?argv[1]:"judge";
        if(mode=="--help"||mode=="-h") {
            std::cout<<"裁判：vision_demo [预测文件路径] 或 vision_demo judge [预测文件路径]\n"
                     <<"离线：vision_demo video 视频 [CSV] [--no-preview] （需启用 RM_ENABLE_VIDEO）\n"
                     <<"图片：vision_demo image 图片\n";return 0;
        }
        if(mode=="image") {
            if(argc!=3)throw std::runtime_error("用法：vision_demo image 图片");
            const auto image=cv::imread(argv[2],cv::IMREAD_COLOR);
            if(image.empty())throw std::runtime_error("无法读取图片");
            printResult(0,recognize(image),terminalColors());return 0;
        }
        if(mode=="video") {
#ifdef RM_ENABLE_VIDEO
            if(argc<3||argc>5)throw std::runtime_error("用法：vision_demo video 视频 [CSV] [--no-preview]");
            std::string csv="results.csv";bool preview=true,haveCsv=false;
            for(int i=3;i<argc;++i) {
                if(std::string(argv[i])=="--no-preview") preview=false;
                else if(!haveCsv) {csv=argv[i];haveCsv=true;}
                else throw std::runtime_error("重复 CSV 参数");
            }
            return runVideo(argv[2],csv,preview);
#else
            throw std::runtime_error("官方构建未启用离线视频模块；请使用随包 CMake 构建进行离线测试");
#endif
        }
        if(mode=="judge") {
            if(argc>3)throw std::runtime_error("用法：vision_demo judge [预测文件路径]");
            return runJudge(argc==3?argv[2]:"runtime/predictions.csv");
        }
        // 兼容主办方示例：第一个命令行参数就是输出路径。
        if(argc!=2)throw std::runtime_error("参数错误，使用 --help 查看用法");
        return runJudge(argv[1]);
    } catch(const std::exception& e) {std::cerr<<"错误："<<e.what()<<'\n';return 1;}
}
