# 校赛视觉识别裁判项目

本工作区包含当前校赛裁判程序、海康机器人工业相机封装以及 2024 年参考代码。选手需要识别的内容只有颜色和数字：

- 颜色：整数 `0` 表示红色，整数 `1` 表示蓝色
- 数字：`0` 至 `9`

裁判系统还会控制数字在灯板四个象限中的位置（`0` 左上、`1` 右上、`2` 左下、`3` 右下），但选手不需要输出位置，位置不参与评分。裁判命令成功下发后，命令中的颜色和数字就是随后采集帧的唯一真值。选手每帧输出 `frame_id,color,digit`，例如 `125,0,7`。项目不使用 `truth.csv`，也不保存逐帧对比结果 CSV。

## 从哪里开始

- 部署、运行裁判：[judge_program/README.md](judge_program/README.md)
- 编写或接入选手程序：[选手程序接入指南](judge_program/docs/CONTESTANT_INTEGRATION_ZH.md)
- 查看完整规则、运行流程和排障：[裁判程序使用与开发说明](裁判程序使用说明.md)
- 修改海康相机封装：[HikRobot Camera 封装开发文档](hikrobot_camera_extracted/DEVELOPMENT_ZH.md)
- 最新灯板串口协议：[readme.md](readme.md)（小写文件名，14 字节命令与必读应答；`SERIAL_PROTOCOL.md` 为旧版）

## 项目结构

```text
peixun/
|-- README.md                         工作区导航
|-- 校赛程序要求.md                 比赛需求摘要
|-- 裁判程序使用说明.md             裁判员与开发者的完整手册
|-- judge_program/                    当前裁判程序
|   |-- config.yaml                   比赛时间与 UART 协议配置
|   |-- include/judge/                共享帧、灯板、评分和文件协议
|   |-- src/                          裁判实现
|   |-- contestant_program/           独立选手工程，可使用自己的 CMakeLists.txt
|   |-- examples/                     旧示例副本，不参与裁判构建
|   |-- tests/                        单元测试
|   |-- scripts/run_match.sh          裁判和选手程序联合启动器
|   |-- scripts/build_contestant.sh  选手工程独立构建脚本
|   `-- docs/                         选手接入文档
|-- hikrobot_camera_extracted/        当前海康 MVS/OpenCV 相机封装
`-- 2024-algorithm-group-training/    2024 年旧项目，仅供参考
```

`2024-algorithm-group-training` 可用来参考颜色和数字识别算法，但它的协议、颜色编码、程序结构和评分规则均不是当前规范，不能直接复用。

## 快速自检

前置条件：Linux、CMake 3.16+、C++17 编译器、OpenCV 开发包。

```bash
cd judge_program
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DENABLE_HIKROBOT=OFF
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
./build/vision_judge --board-controller console --source synthetic --max-frames 10 --seed 123
```

默认会读取 `judge_program/config.yaml`，其中 2.0 至 3.0 秒在 30 FPS 下自动换算为 60 至 90 帧。UART 命令收到成功应答后默认等待 `board.response_delay_ms=200` 毫秒，再发布新状态帧；可按硬件响应速度调整。不启动选手程序时，终端应输出灯板命令、颜色和数字真值以及 `answer=MISSING result=WRONG`。无硬件联调时可使用 `--board-controller console --source synthetic`。

未显式传入 `--source` 时，`uart.protocol_ready: 1` 会使用海康相机，`uart.protocol_ready: 0` 会自动使用无串口的 `console + synthetic` 软件联调模式。现场应检查启动日志中的 `image_source=`。

选手程序不再绑定裁判主 CMake。进入 `judge_program/contestant_program/` 后，可使用模板的 CMake，也可替换成选手自己的工程和依赖；构建完成后把实际可执行文件路径传给 `scripts/run_match.sh`。
