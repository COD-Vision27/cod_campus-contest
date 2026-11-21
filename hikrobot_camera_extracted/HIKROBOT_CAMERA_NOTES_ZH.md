# 海康相机驱动、属性与输入图像说明

> 本文主要记录图像格式、相机属性和原实现分析。完整的公开 API、构建集成和扩展方法见 [DEVELOPMENT_ZH.md](DEVELOPMENT_ZH.md)。

## 1. 封装结构

```text
业务线程 CameraBase::read()
          ↑ 容量为 1 的最新帧队列
取流线程 MV_CC_GetImageBuffer()
          → Bayer/Mono/RGB 原始缓冲区
          → OpenCV cv::Mat（统一为 BGR 或灰度）
守护线程 → 打开相机、启动取流、断流后重新打开
```

`read(image, timestamp)` 是阻塞读取。队列只留最新一帧：处理跟不上采集时会丢旧帧，以降低实时视觉延迟。

## 2. 海康 SDK 读进来的原始帧

`MV_CC_GetImageBuffer` 返回 `MV_FRAME_OUT`：

- `pBufAddr`：SDK 管理的图像内存；`MV_CC_FreeImageBuffer` 后不能再引用。
- `nWidth/nHeight`：宽和高；`nFrameLen` 是帧字节数。
- `enPixelType`：像素格式，例如 `BayerRG8`、`Mono8`、`BGR8_Packed`。
- `nFrameNum`：帧号，可检查丢帧。
- `nDevTimeStampHigh/Low`、`nHostTimeStamp`：设备/主机时间信息。
- `fExposureTime`、`fGain`、平均亮度及白平衡值：该帧状态，是否有效取决于相机和 Chunk 配置。

彩色工业相机常输出 Bayer8。每个像素只有 R/G/B 中的一种样本，所以原始缓冲是 `height × width × 1 byte`，视觉上像带网格的灰度图，必须按相机报告的 Bayer 排列去马赛克：

```text
Bayer8 原始数据：CV_8UC1
cv::cvtColor(..., COLOR_Bayer??2BGR)
最终彩色数据：  CV_8UC3，BGR 顺序
```

| 相机报告格式 | 提取版返回值 | 通道顺序 | 字节量 |
|---|---|---|---:|
| BayerGR/RG/GB/BG8 | `CV_8UC3` | B,G,R | `W×H×3` |
| Mono8 | `CV_8UC1` | 灰度 | `W×H` |
| BGR8 Packed | `CV_8UC3` | B,G,R | `W×H×3` |
| RGB8 Packed | `CV_8UC3` | 转换后 B,G,R | `W×H×3` |

```cpp
cv::Vec3b bgr = image.at<cv::Vec3b>(y, x);
uchar blue = bgr[0], green = bgr[1], red = bgr[2];
```

提取版会在归还 SDK 缓冲前完成颜色转换或 `clone()`，因此返回图像的生命周期安全。10/12/16 bit、Packed Bayer 和 YUV 暂未转换，会丢弃而不会误读。

## 3. 时间戳

返回的是取帧成功后记录的 `steady_clock::now()`，近似“帧抵达主机取流线程的时刻”，不是曝光开始或结束的精确硬件时间。它适合计算帧间隔且不受系统校时跳变影响，但不能直接变成人类日期。

多相机/IMU 严格同步需要硬触发，并结合设备时间戳、相机时间频率以及 PTP/线路同步；不能把此软件时间当曝光时间。

## 4. 原封装设置的属性

以下表格是旧版行为记录。当前版本不再强制设置白平衡或 150 FPS；曝光、增益默认 `-1` 沿用 MVS 配置，仅显式指定时临时修改，并在正常关闭前恢复原值与自动模式。读取示例和裁判处理 Ctrl+C/SIGTERM 后正常清理；强制结束或断线不保证恢复。旧版自动白平衡已留下的颜色比例需在 MVS 中恢复赛前配置或重新对中性目标校准。

| 属性/接口 | 值 | 影响 |
|---|---|---|
| `BalanceWhiteAuto` | Continuous | 连续调 RGB 比例；颜色会随时间变化。颜色阈值算法宜调好后固定。|
| `ExposureAuto` | Off | 关闭自动曝光，使亮度和拖影稳定。|
| `ExposureTime` | `exposure_ms × 1000` μs | 越长越亮但拖影更重，并限制最高帧率；3 ms 即 3000 μs。|
| `GainAuto` | Off | 关闭自动增益。|
| `Gain` | 配置值 | 越高越亮，也放大噪声、降低有效动态范围。|
| `MV_CC_SetFrameRate` | 150 fps | 只是请求值；曝光、ROI、USB 带宽和帧率使能状态会限制实际值。|

常见但原封装没有暴露的属性：

- `PixelFormat`：Mono8/Bayer8/BGR8 等，决定带宽、CPU 转换成本和矩阵类型。
- `Width/Height/OffsetX/OffsetY`：ROI；减小 ROI 常能提高帧率。
- `AcquisitionFrameRateEnable/AcquisitionFrameRate`：新版 GenICam 常用的帧率属性。
- `TriggerMode/TriggerSource/TriggerActivation`：自由运行、软件或硬件触发。
- `Gamma`：非线性亮度映射，会改变算法输入分布。
- `BalanceRatioSelector/BalanceRatio`：固定 R/G/B 白平衡。

合法范围随型号变化。可靠程序应 Get `min/max/inc/current`，检查每次 Set 的返回码，再回读实际值，不应假定任意曝光、增益和帧率都有效。

## 5. 对原实现的审查结论

原代码使用成对的 `GetImageBuffer/FreeImageBuffer`、单帧队列、守护线程重连，并正确把毫秒曝光转换成微秒，整体思路合理。但需留意：

1. 原实现总是打开 `pDeviceInfo[0]`；VID/PID 只用于 Linux USB reset，没有参与选相机。提取版已用 VID/PID 筛选。
2. 它构造了 `MV_CC_PIXEL_CONVERT_PARAM`，但转换调用被注释，结构没有作用。
3. Bayer 的 SDK 首行排列名称与 OpenCV 历史两字母枚举不能直接按名称对应。当前映射为 RG→`COLOR_BayerBG2BGR`、GR→`COLOR_BayerGB2BGR`、GB→`COLOR_BayerGR2BGR`、BG→`COLOR_BayerRG2BGR`，已通过四种已知 Bayer 阵列验证输出 B/G/R 顺序。
4. `type_map.at()` 只接收四种 Bayer8，Mono8、RGB/BGR、10/12 bit 会抛异常。提取版支持 Mono8、RGB/BGR8，并安全拒绝未知格式。
5. 直接用 SDK 内存构造的 `cv::Mat` 是浅引用，归还缓冲后失效。原 Bayer 路径因 `cvtColor` 产生新内存而安全；任何无转换路径都必须 `clone()`。
6. 原 `capture_stop()` 可能对未成功创建的句柄操作，状态保护不严谨。
7. 原时间戳是主机取帧时间，不是相机硬件曝光时间。

## 6. Windows 说明

原项目仅带 ELF/Linux 库：`libMvCameraControl.so`（amd64/arm64），并依赖 Linux `libusb`。Windows 需要海康 MVS Windows SDK 的 `.lib`、`.dll` 和相机驱动，ABI 完全不同，不能转换或直接复用 `.so`。

提取版隔离了 Windows 下的 libusb 依赖；断线后会重新打开，但不执行 Linux USB reset。Windows 上安装 MVS 后，应链接 `MvCameraControl.lib`，并让系统在 `PATH` 或 exe 同目录找到 `MvCameraControl.dll`。

## 7. 实机确认

不要仅凭型号猜格式。在取流处打印 `nWidth`、`nHeight`、`nFrameLen`、`enPixelType` 和 `nFrameNum`；接口外打印：

```cpp
std::cout << image.cols << 'x' << image.rows
          << " type=" << image.type()
          << " channels=" << image.channels()
          << " depth=" << image.depth()
          << " step=" << image.step << '\n';
```

彩色预期为 `CV_8UC3`、3 通道、`CV_8U`；连续矩阵的 `step` 通常是 `width*3`。保存 `cv::imwrite("frame.png", image)`，拍摄已知红蓝物体，是检查 Bayer 排列和 RGB/BGR 是否正确的最快办法。
