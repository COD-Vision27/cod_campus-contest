# HikRobot Camera 封装开发文档

## 1. 模块定位

`hikrobot_camera_extracted` 是对海康机器人 MVS SDK 的最小 C++17/OpenCV 封装。它负责：

- 枚举并打开一台海康 USB 工业相机。
- 默认沿用相机配置，按需临时覆盖曝光、增益，并在关闭时恢复。
- 在独立线程中连续取流。
- 将 Bayer8、Mono8、RGB8 或 BGR8 转换为拥有独立内存的 `cv::Mat`。
- 只缓存最新帧，优先保证低延迟。
- 取流中断后在后台重新枚举和打开相机。

该模块不负责图像发布、识别、保存、显示、硬件触发同步或串口。

## 2. 目录结构

```text
hikrobot_camera_extracted/
|-- CMakeLists.txt
|-- README.md
|-- DEVELOPMENT_ZH.md
|-- HIKROBOT_CAMERA_NOTES_ZH.md
|-- include/
|   |-- camera.hpp                    抽象基类 CameraBase
|   `-- hikrobot_camera.hpp           HikRobotCamera 公开接口与内部状态
|-- src/
|   `-- hikrobot_camera.cpp           MVS SDK 调用和 OpenCV 转换
|-- examples/
|   `-- read_camera.cpp               阻塞读帧和 imshow 示例
`-- sdk/
    |-- include/                      MVS SDK 头文件
    `-- lib/
        |-- amd64/libMvCameraControl.so
        `-- arm64/libMvCameraControl.so
```

## 3. 依赖和支持范围

### 3.1 编译依赖

- CMake 3.16+
- C++17 编译器
- OpenCV：`core`、`imgproc`；示例还使用 `highgui`
- 海康 MVS SDK 头文件和 `MvCameraControl` 库
- C++ 线程库

Ubuntu 依赖：

```bash
sudo apt update
sudo apt install -y build-essential cmake libopencv-dev
```

### 3.2 平台

| 平台 | 构建方式 | 注意事项 |
|---|---|---|
| Linux x86_64 | 使用 `sdk/lib/amd64` | 还需 MVS 驱动和 USB 权限 |
| Linux ARM64 | 使用 `sdk/lib/arm64` | 需与目标 ABI 匹配 |
| Windows | 显式传入 `MvCameraControl.lib` | 需安装 Windows MVS SDK 并提供 DLL |

仓库内 `.so` 是 Linux ELF 库，Windows 不能使用。Windows 下还可能需要用已安装 MVS SDK 中与 `.lib` 版本一致的头文件替换 `sdk/include`。

### 3.3 当前硬件范围

- `MV_CC_EnumDevices` 只传入 `MV_USB_DEVICE`，因此只支持 USB 相机。
- 不支持 GigE、CameraLink 或 GenTL 设备。
- 设备选择只支持 USB VID/PID，不支持序列号或 user-defined name。

## 4. 构建与运行

### 4.1 独立构建

```bash
cd hikrobot_camera_extracted
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
```

产物：

- `build/libhikrobot_camera.a`：静态封装库。
- `build/read_camera`：预览示例。

Linux x86_64 运行：

```bash
export LD_LIBRARY_PATH="$PWD/sdk/lib/amd64:${LD_LIBRARY_PATH:-}"
./build/read_camera
```

ARM64 将 `amd64` 改为 `arm64`。示例中 VID/PID 当前写为 `2bdf:0001`，使用前应改成目标相机，或在自己的程序中传空字符串选择第一台相机。预览窗口中按 `q` 退出。

### 4.2 作为 CMake 子目录引入

```cmake
add_subdirectory(path/to/hikrobot_camera_extracted hikrobot_camera_build)
target_link_libraries(my_app PRIVATE hikrobot_camera)
```

`hikrobot_camera` 目标将 `include/` 和 `sdk/include/` 作为 PUBLIC include path，并传递 OpenCV 和 MVS 链接依赖。

### 4.3 Windows 构建

```powershell
cmake -S . -B build `
  -DHIKROBOT_MVS_LIBRARY=C:/MVS/Development/Lib/win64/MvCameraControl.lib
cmake --build build --config Release
```

`MvCameraControl.dll` 必须在可执行文件目录或 `PATH` 中。路径应以实际 MVS 安装目录为准。

## 5. 公开 API

命名空间为 `hikrobot_camera`。对外公开两个类。

### 5.1 `CameraBase`

头文件：`include/camera.hpp`

```cpp
class CameraBase {
public:
  virtual ~CameraBase() = default;
  virtual void read(
      cv::Mat& image,
      std::chrono::steady_clock::time_point& timestamp) = 0;
};
```

`CameraBase` 是最小抽象层，用于让上层代码只依赖“阻塞取得一帧”这一能力。

#### `read(image, timestamp)`

| 项目 | 契约 |
|---|---|
| 输入/输出 `image` | 成功时移入一帧拥有独立内存的 `cv::Mat` |
| 输出 `timestamp` | 取流线程成功处理该帧时的 `steady_clock` 时间点 |
| 阻塞性 | 如果队列中没有帧，一直等待 |
| 超时 | `read()` 无限等待；`HikRobotCamera::read_for()` 可指定等待时限 |
| 空图 | 通常只在对象退出、等待被唤醒且没有剩余帧时返回 |

时间戳不是 UTC，不能转换为墙上时间；它也不是精确曝光时刻。

### 5.2 `HikRobotCamera`

头文件：`include/hikrobot_camera.hpp`

```cpp
class HikRobotCamera final : public CameraBase {
public:
  HikRobotCamera(double exposure_ms = -1.0, double gain = -1.0,
                 const std::string& vid_pid = {});
  ~HikRobotCamera() override;

  HikRobotCamera(const HikRobotCamera&) = delete;
  HikRobotCamera& operator=(const HikRobotCamera&) = delete;

  void read(cv::Mat& image,
            std::chrono::steady_clock::time_point& timestamp) override;
  bool read_for(cv::Mat& image,
                std::chrono::steady_clock::time_point& timestamp,
                std::chrono::milliseconds timeout);
};
```

#### 构造函数

```cpp
HikRobotCamera(double exposure_ms = -1.0, double gain = -1.0,
               const std::string& vid_pid = {});
```

| 参数 | 单位/格式 | 行为 |
|---|---|---|
| `exposure_ms` | 毫秒 | 默认 `-1` 不写入；正值临时关闭自动曝光并写入 `ExposureTime`，关闭时恢复原值/自动模式 |
| `gain` | 相机定义的浮点增益 | 默认 `-1` 不写入；非负值临时关闭自动增益并写入 `Gain`，关闭时恢复 |
| `vid_pid` | 十六进制 `VID:PID` | 匹配 USB vendor/product ID；空字符串选第一台 |

构造函数会启动守护线程，但不保证在构造返回前已打开相机。设备不存在时不会抛出“找不到相机”异常，而是继续后台重试；此时 `read()` 会阻塞。

VID/PID 格式无效时当前只向 `stderr` 打印 `Invalid vid_pid`，然后按未指定设备处理。调用方应在传入前校验配置。

#### 析构函数

析构时会：

1. 设置全局退出标志和取流退出标志。
2. 唤醒等待队列的线程。
3. 等待守护线程退出。
4. 等待取流线程退出。
5. 停止取流，恢复本次临时修改的曝光/增益及其自动模式，关闭设备并销毁 MVS handle。

白平衡、像素格式、ROI、帧率始终沿用设备现有配置。`read_for()` 超时返回 `false` 并清空 `image`，不修改输出时间戳。调用方可以据此检查退出标志。裁判及读取示例会处理 SIGINT/SIGTERM 后正常析构；SIGKILL、崩溃或物理断线无法保证恢复，恢复失败会输出 SDK 错误码。

对象不可复制。当前也没有定义移动构造或移动赋值。

## 6. 最小调用示例

```cpp
#include "hikrobot_camera.hpp"

#include <chrono>
#include <iostream>
#include <opencv2/core.hpp>

int main() {
  hikrobot_camera::HikRobotCamera camera(
      -1.0,         // preserve exposure configured in MVS
      -1.0,         // preserve gain configured in MVS
      "2bdf:0001"  // USB VID:PID; use "" for the first camera
  );

  while (true) {
    cv::Mat image;
    std::chrono::steady_clock::time_point timestamp;
    camera.read(image, timestamp);

    if (image.empty()) break;
    if (image.type() != CV_8UC3) {
      std::cerr << "expected a color BGR8 camera\n";
      continue;
    }

    // Run downstream processing before image goes out of scope.
    std::cout << image.cols << 'x' << image.rows
              << " channels=" << image.channels()
              << " step=" << image.step << '\n';
  }
}
```

如果业务必须只接受彩色图，调用方应检查 `image.type() == CV_8UC3`。相机为 Mono8 时封装会返回 `CV_8UC1`，并不会自动伪造三通道。裁判程序的 `HikRobotSource` 会在上层把灰度图转换为 BGR。

## 7. 图像输出契约

### 7.1 支持的像素格式

| MVS `enPixelType` | 转换 | 输出 `cv::Mat` |
|---|---|---|
| `PixelType_Gvsp_BayerGR8`（GRBG） | `COLOR_BayerGB2BGR` | `CV_8UC3`, BGR |
| `PixelType_Gvsp_BayerRG8`（RGGB） | `COLOR_BayerBG2BGR` | `CV_8UC3`, BGR |
| `PixelType_Gvsp_BayerGB8`（GBRG） | `COLOR_BayerGR2BGR` | `CV_8UC3`, BGR |
| `PixelType_Gvsp_BayerBG8`（BGGR） | `COLOR_BayerRG2BGR` | `CV_8UC3`, BGR |
| `PixelType_Gvsp_Mono8` | `clone()` | `CV_8UC1` |
| `PixelType_Gvsp_BGR8_Packed` | `clone()` | `CV_8UC3`, BGR |
| `PixelType_Gvsp_RGB8_Packed` | `COLOR_RGB2BGR` | `CV_8UC3`, BGR |

OpenCV 历史两字母别名与 SDK 的首行排列命名不同，上表已通过四种已知 Bayer 像素阵列测试。10/12/16 bit Bayer、packed Bayer、YUV 和其他未列出格式会被安全丢弃。`convert_frame_to_mat()` 返回 `false`，该原始帧不会进入队列。如果相机始终输出不支持格式，`read()` 会一直等待，可用 `read_for()` 限时等候。

### 7.2 内存所有权

MVS `MV_FRAME_OUT::pBufAddr` 在 `MV_CC_FreeImageBuffer()` 后失效。封装会在归还 SDK buffer 之前执行 `clone()` 或 `cvtColor()`，所以 `read()` 返回的 `cv::Mat` 不引用 SDK buffer，调用方可正常持有、移动或复制它。

### 7.3 颜色顺序

彩色输出统一为 OpenCV 常用的 BGR：

```cpp
const cv::Vec3b pixel = image.at<cv::Vec3b>(y, x);
const auto blue = pixel[0];
const auto green = pixel[1];
const auto red = pixel[2];
```

实机上必须拍摄已知红/蓝物体检查 Bayer 排列和通道。不应只根据相机型号推测。

## 8. 时间戳契约

`timestamp` 是取流线程转换成功、准备入队时调用 `std::chrono::steady_clock::now()` 得到的主机时间。

它可用于：

- 计算相邻帧时间间隔。
- 与同一进程/主机上的 `steady_clock` 事件做近似对齐。

它不能用于：

- 直接转换为年月日时间。
- 代表精确曝光开始或曝光结束时刻。
- 无硬件同步地实现多相机/传感器精密同步。

帧信息中的 `nDevTimeStampHigh/Low`、`nHostTimeStamp` 和 `nFrameNum` 当前没有通过公开 API 向上层返回。

## 9. 线程、队列和重连

```text
业务线程
    |
    `-- read() -- condition_variable --+
                                       |
                              容量为 1 的最新帧队列
                                       ^
                                       |
守护线程 -- 打开/停止 --> 取流线程 -- MVS GetImageBuffer
       ^                                  |
       `---------- 断流后重试 <---------'
```

### 9.1 守护线程

- 构造时启动。
- 调用 `capture_start()` 枚举、打开和启动取流。
- 取流正常时每 100 ms 检查状态。
- 取流线程停止后执行清理，等待 100 ms 再重试。
- 枚举不到设备时也约每 100 ms 重试。

### 9.2 取流线程

- `MV_CC_GetImageBuffer(handle, &raw, 100)` 单次等待最多 100 ms。
- 任何非 `MV_OK` 结果都会结束当前取流线程，由守护线程重连。
- 转换成功后将帧放入队列并唤醒一个读取者。
- 每次成功获得 SDK buffer 都会配对调用 `MV_CC_FreeImageBuffer`。

### 9.3 队列策略

入队前如果已有一帧，先删除旧帧，再放入新帧。因此：

- 队列最多保存 1 帧。
- 调用方处理较慢时会丢帧，但不会积累时延。
- API 不提供每帧必达保证。
- 当前不统计丢帧数，也不返回 MVS `nFrameNum`。

### 9.4 并发使用限制

内部队列有 mutex 保护，但公开契约建议只由一个业务线程调用 `read()`。多个读取者会竞争同一个单帧队列，每帧只会被其中一个读取者获得。

不要在其他线程仍执行 `read()` 时销毁对象；调用方应先停止自己的业务线程，再进入对象析构。

## 10. 相机打开与参数设置顺序

`capture_start()` 按以下顺序执行：

1. `MV_CC_EnumDevices(MV_USB_DEVICE, ...)`
2. 按 VID/PID 选择设备，或选第一台。
3. `MV_CC_CreateHandle`
4. `MV_CC_OpenDevice`
5. 仅对显式曝光/增益参数，读取并保存当前值和自动模式，检查范围，再临时设为手动并写入新值。
6. `MV_CC_StartGrabbing`
7. 启动取流线程。
8. 停止取流后恢复已保存参数和自动模式，再关闭设备。

需要特别注意：

- 不再写入连续自动白平衡，不再强制请求 150 FPS，也不改像素格式或 ROI。裁判上层按 30 FPS 发布，实际相机帧率由 MVS 配置决定。
- `set_float()` 和 `set_enum()` 检查返回码，失败会终止本次启动，由守护线程清理并恢复已修改参数后重试。
- 旧版连续白平衡可能留下色偏。没有历史快照时无法自动恢复；在 MVS 中恢复赛前配置，或对中性白/灰目标执行一次白平衡并在完成后关闭自动白平衡。

## 11. 内部函数说明

以下是内部生命周期函数及可单独测试的转换函数：

| 函数 | 职责 | 失败行为 |
|---|---|---|
| `capture_start()` | 枚举、选择、打开、设参、开始取流 | 任一关键 SDK 步骤失败则返回，由守护线程清理后重试 |
| `capture_stop()` | 停止取流、恢复临时参数、关闭并销毁 handle | 参数恢复失败输出错误；Stop/Close/Destroy 返回码未对外暴露 |
| `convert_frame_to_mat()` | 独立转换函数，把 SDK buffer 转为拥有内存的 `cv::Mat` | 不支持格式返回 `false` |
| `apply_overrides()` | 保存并设置显式曝光/增益 | 快照失败、越界、SDK 写入失败会抛出异常 |
| `restore_settings()` | 按逆序恢复值与自动模式 | 尝试恢复每项，失败输出 SDK 错误码 |
| `set_float(name,value)` / `set_enum(name,value)` | 设置指定节点并检查返回码 | 失败抛出异常 |

修改这些函数时必须保持 `GetImageBuffer` / `FreeImageBuffer` 成对，并确保进入队列的图像不再引用 SDK buffer。

## 12. 错误和可观测性

当前版本的错误报告较少：

- VID/PID 解析错误会写到 `stderr`。
- SDK 枚举、打开、设参、取流错误没有对外错误码或回调。
- 无相机、断线和不支持像素格式都可能在上层表现为 `read()` 长时间阻塞。
- 参数快照、范围检查和写入失败会输出错误；设备断线后的恢复可能失败，需检查恢复日志。

如果将本封装用于正式赛事或长时间运行，建议后续扩展：

1. 为所有 MVS 调用记录函数名、错误码和可读错误。
2. 需要可中断等待时使用已有的 `read_for(image,timestamp,timeout)`。
3. 提供 `Disconnected / Connecting / Streaming / Error` 状态查询。
4. 在连接成功后回读曝光、增益、帧率和像素格式。
5. 暴露帧号、设备时间戳、丢帧数和重连次数。
6. 对重连采用有上限的退避，避免没有设备时持续高频枚举。

## 13. 扩展像素格式

在 `convert_frame_to_mat()` 中扩展时：

1. 先根据 `enPixelType` 确定每像素位数、packed 规则和行布局。
2. 优先使用 MVS 的官方像素转换 API 或经验证的 OpenCV 转换。
3. 在 `MV_CC_FreeImageBuffer` 前完成深拷贝或转换。
4. 明确输出类型和通道顺序，不要让同一 API 在不同设备上默默返回 RGB/BGR 混合数据。
5. 用已知色卡和灰阶图做实机验证。

如果上层契约要求始终 `CV_8UC3` BGR，Mono8 应在封装内转成 BGR，或在公开 API 中明确拒绝 Mono8；不应让调用者猜测。当前契约明确允许 Mono8 返回 `CV_8UC1`。

## 14. 实机验收

建议按以下顺序验收：

1. MVS 客户端能枚举、打开和连续取流。
2. `ldd build/read_camera` 中 `libMvCameraControl.so` 不是 `not found`。
3. `read_camera` 连续输出稳定的宽高、type 和 channels。
4. 彩色相机输出为 `CV_8UC3`，Mono8 为 `CV_8UC1`。
5. 拍摄红蓝物体，确认 BGR 通道没有颠倒。
6. 检查曝光与增益是否生效，画面亮度与拖影是否可接受。
7. 统计实际帧间隔，并确认默认运行前后 MVS 参数未变；显式曝光/增益在正常退出后恢复。
8. 处理线程故意慢于相机，确认最新帧策略符合业务需求。
9. 运行中拔插 USB，确认能自动重连并恢复输出。
10. 长时间运行检查 CPU、内存、USB 带宽和温度。

## 15. 常见问题

### 15.1 编译时找不到 `MvCameraControl.h`

确认 `sdk/include/MvCameraControl.h` 存在，并通过 CMake 目标 `hikrobot_camera` 引入，不要只手工链接 `.a` 而遗漏 include path。

### 15.2 链接时找不到 `MvCameraControl`

检查 `CMAKE_SYSTEM_PROCESSOR`、库目录与目标架构是否一致。x86_64 库不能链接到 ARM64 程序，反之亦然。

### 15.3 运行时找不到 `.so`

设置 `LD_LIBRARY_PATH`，或按 MVS 安装器要求安装运行时并执行 `ldconfig`。

### 15.4 `read()` 一直不返回

按顺序检查：

- 相机是否是 USB 型号。
- 相机是否被其他程序独占。
- VID/PID 是否与实际设备相同。
- 当前用户是否有 USB 权限。
- MVS 客户端是否可以取流。
- 相机像素格式是否在支持列表内。

### 15.5 画面可显示但颜色不对

查看 `enPixelType`，确认 Bayer GR/RG/GB/BG 映射。再用已知颜色物体验证 BGR 通道。不要通过在上层盲目交换红蓝通道掩盖错误的 Bayer 排列。

## 16. 与裁判程序的集成

本封装只是图像输入层，不传入、缓存或推断灯板的颜色、数字和位置。裁判系统的真值来自 `BoardController` 成功下发的 `BoardState`，与相机封装保持解耦。UART 灯板控制也不应加入本模块。

`judge_program` 在 `ENABLE_HIKROBOT=ON` 时：

1. 通过 `add_subdirectory(../hikrobot_camera_extracted ...)` 引入封装。
2. 链接 `hikrobot_camera` 目标。
3. 定义 `ENABLE_HIKROBOT=1`。
4. 在 `HikRobotSource` 中持有 `HikRobotCamera`。
5. `read()` 返回 Mono8 时，在上层转为 BGR。
6. 将得到的 BGR 帧发布到共享内存。

裁判程序的 30 FPS 是其自身发布节拍；相机封装依然以最新帧模式取流。这意味着裁判每次尽量取当时最新的图像，而不是保证获取相机生成的每一帧。

对灯板切换时序有严格要求时，需在裁判主循环和 UART 控制层确认“命令成功”与实际曝光的关系。当前 `timestamp` 是图像转换后的主机 `steady_clock` 时间，不是精确曝光时刻；如果实测延迟不能忽略，应扩展相机 API 传出 MVS 帧号/设备时间戳，或采用硬件触发同步。
