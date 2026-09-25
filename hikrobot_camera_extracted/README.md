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
