# 海康机器人相机驱动提取版

从 `sp_vision_25/io/camera.*` 与 `sp_vision_25/io/hikrobot/*` 提取的独立模块，去除了原工程 YAML、spdlog 和队列依赖。

- `include/camera.hpp`：`CameraBase::read()` 抽象接口。
- `include/hikrobot_camera.hpp`、`src/hikrobot_camera.cpp`：枚举、打开、设参、取流、Bayer 转 BGR、重连。
- `sdk/include`、`sdk/lib`：原项目随附的 MVS SDK 头文件和 Linux 库。
- `examples/read_camera.cpp`：最小读取示例。
- [DEVELOPMENT_ZH.md](DEVELOPMENT_ZH.md)：公开 API、构建集成、线程/重连模型、失败行为和二次开发说明。
- [HIKROBOT_CAMERA_NOTES_ZH.md](HIKROBOT_CAMERA_NOTES_ZH.md)：属性、数据格式、生命周期和原实现问题说明。

Linux：`cmake -S . -B build && cmake --build build -j`。

首次接入或修改封装前，请先阅读 [DEVELOPMENT_ZH.md](DEVELOPMENT_ZH.md)；其中明确了 `read()` 的阻塞语义、支持像素格式和当前错误处理限制。

Windows 必须安装海康 MVS Windows SDK；原目录的 `.so` 不能在 Windows 使用。配置 `-DHIKROBOT_MVS_LIBRARY=C:/path/MvCameraControl.lib`，运行时把 `MvCameraControl.dll` 放到 exe 目录或加入 `PATH`。必要时用 Windows SDK 的头文件替换 `sdk/include`。

彩色 Bayer8 输入会返回 OpenCV `CV_8UC3`、BGR、交错存储；Mono8 返回 `CV_8UC1`。

默认构造 `HikRobotCamera camera;` 会沿用 MVS 当前参数，不设置白平衡、曝光、增益、帧率或像素格式。需要临时曝光/增益时可用 `HikRobotCamera(3.0, 10.0)`；封装会先保存原值及自动模式，停止取流后恢复。传入 `-1` 表示保留该项。`read_for(image, timestamp, timeout)` 支持超时等待；示例和裁判会处理 Ctrl+C/SIGTERM，使析构清理能够执行。强制结束、进程崩溃或设备断线时不能保证恢复成功。

三通道顺序固定为 `pixel[0]=B（蓝）`、`pixel[1]=G（绿）`、`pixel[2]=R（红）`。Bayer 按 SDK 报告的实际排列转换，不能只凭 OpenCV 的两字母枚举名称匹配。

旧程序曾强制打开连续自动白平衡，可能留下受红蓝灯板影响的颜色比例。若 MVS 已偏绿，停止裁判后，在实际照明下将镜头对准中性白/灰目标，用 MVS 执行一次自动白平衡，完成后关闭自动白平衡并保留校准结果；有赛前配置文件时优先恢复该配置。新程序没有旧白平衡历史值，不能推断并恢复它。
