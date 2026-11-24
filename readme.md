# 灯板串口协议（上位机 / 交接说明）

`vision_LED` 板通过 **USB 虚拟串口（CDC）** 接收逐灯 RGB 帧，驱动 16×16 WS2812
灯阵。

**上位机负责全部显示逻辑**：字模、图形、位置、缩放、颜色、亮度、呼吸/动画，都由
上位机算好后按帧下发。板子只做三件事：收字节、校验帧、把 256 颗灯的数据写进
WS2812。板子内部没有字库，也没有任何灯效计算。

本文只描述上位机与板子之间的串口协议；固件结构、构建和烧录不在本文范围。

---

## 1. 串口链路

- 设备名：`STM32 Virtual ComPort`
- 端口：
  - macOS：`/dev/tty.usbmodem*`
  - Linux：`/dev/ttyACM0`
  - Windows：设备管理器里的 `USB 串行设备 (COMx)`
- 波特率：**随便填**（115200 即可）。虚拟串口不按波特率工作，实际走 USB 全速
  12 Mbps；上位机填的值只被记录在板子的 `USB_Debug.HostBaud` 里，仅供确认。
- 数据位 / 停止位 / 校验 / 流控：按 8N1、无流控填即可，实际不影响。
- 板子不会主动发数据，只在收到并处理完一整帧后才回一帧应答。
- 正常使用下，一帧 776 字节在 USB 全速下约 0.6 ms 传完；20~60 帧/秒的刷新率
  完全够用。

---

## 2. 帧结构

所有帧统一为：

```
偏移      长度    字段
0         1      帧头 SOF0 = 0xAA
1         1      帧头 SOF1 = 0x55
2         2      负载长度 LEN，uint16 小端
4         1      帧类型 TYPE
5         LEN    负载 PAYLOAD
5 + LEN   2      CRC16，小端
7 + LEN   1      帧尾 TAIL = 0x0D
```

整帧长度 = `8 + LEN` 字节。

- **LEN 只算 PAYLOAD**，不含 TYPE、CRC、帧尾。
- 多字节字段（LEN、CRC）都是**小端**：低字节先发。
- 帧头固定两字节 `AA 55`；数据里出现 `AA 55` 不会破坏组帧，因为板子先读
  LEN，再按长度收完整帧。
- 帧尾 `0x0D` 只用于最后确认；真正的边界由 LEN 决定。
- **CRC16**：算法 CRC-16/CCITT-FALSE，多项式 `0x1021`、初值 `0xFFFF`、
  不反转、无最终异或。校验范围是 **`LEN_L`、`LEN_H`、`TYPE`、`PAYLOAD`
  全部字节**（不含帧头、CRC 本身和帧尾）。
- LEN 上限 768（像素帧的负载长度）。LEN > 768 直接判为失步，丢弃并重新找帧头。

---

## 3. 帧类型

| TYPE | 方向 | LEN | 含义 |
|---|---|---|---|
| `0x01` | 上位机 → 板 | 768 | 像素帧：256 颗灯 × R,G,B |
| `0x80` | 板 → 上位机 | 1 | 应答帧：1 字节状态码 |

没有其它帧类型。想清屏就发一帧负载全 0 的像素帧；想改动画就继续发新帧。

---

## 4. 像素数据

### 4.1 排列顺序

负载是 **256 颗灯 × 3 字节**，顺序固定：

```
PAYLOAD[0..2]   → 第 0 行第 0 列   (R, G, B)
PAYLOAD[3..5]   → 第 0 行第 1 列
...
PAYLOAD[45..47] → 第 0 行第 15 列
PAYLOAD[48..50] → 第 1 行第 0 列
...
PAYLOAD[765..767] → 第 15 行第 15 列
```

即：

```
index = row * 16 + col          row 0 在上，col 0 在左
PAYLOAD[index*3 + 0] = R
PAYLOAD[index*3 + 1] = G
PAYLOAD[index*3 + 2] = B
```

- 颜色顺序是 **R, G, B**（不是 WS2812 内部的 GRB，固件会转换）。
- 每颗灯独立 0~255。全 0 = 熄灭。
- 没有全局颜色、全局亮度、总开关字段；这些都由上位机乘进每颗灯的 RGB 里。
- 没有字模、坐标、尺寸字段；字怎么画、画在哪里，全部由上位机决定。

### 4.2 坐标示意

```
   x →  0   1   2   3   4   5   6   7   8   9  10  11  12  13  14  15
y ┌────┬───┬───┬───┬───┬───┬───┬───┬───┬───┬───┬───┬───┬───┬───┬───┐
↓ │ 0  │ 1 │ 2 │ 3 │ 4 │ 5 │ 6 │ 7 │ 8 │ 9 │10 │11 │12 │13 │14 │15 │  ← index 0~15
0 │ 16 │17 │18 │19 │20 │21 │22 │23 │24 │25 │26 │27 │28 │29 │30 │31 │  ← index 16~31
  │                                  ...                            │
15│240 │241│242│243│244│245│246│247│248│249│250│251│252│253│254│255│
  └────┴───┴───┴───┴───┴───┴───┴───┴───┴───┴───┴───┴───┴───┴───┴───┘
```

格子里的数字是该灯在 PAYLOAD 中的 index。

---

## 5. 帧语义

- **全量**：每个像素帧都重画整块板，不做增量更新。没画的灯必须显式填 0。
- **原子**：先按 LEN 收完整帧，再校验帧尾、CRC、类型/长度；全部通过才一次性
  拷进灯板缓冲。任何一项失败，整帧丢弃，当前显示保持不变。
- **一问一答**：每处理一帧像素帧，回一帧应答（1:1）。校验失败的帧按第 7 节
  决定是否回应答。
- **可以连发**：帧与帧之间不需要额外间隔，可以直接背靠背发送。
- **必须读应答**：如果上位机不读，USB 发送会一直处于忙状态，板子会暂停解析新
  收到的字节（字节仍在中断里入队）。长时间不读会最终丢字节。正常使用建议每发
  一帧就读走 9 字节应答。
- **刷新节奏由上位机决定**：板子不会定时重发。收到一帧就更新一次；如果上一帧
  还在 DMA 发送（约 7.7 ms），新帧会等发送结束后再上屏，中间只保留最新一帧。
  实际最高刷新率约 130 帧/秒，常用 20~60 帧/秒。
- **超时重发**：如果某帧没等到应答，可能是帧结构/CRC 错误或串口丢字节。上位机
  超时后重发整帧即可；板子失步后会在后续字节里重新找 `AA 55` 帧头。

---

## 6. 应答

应答格式与普通帧相同：

```
AA 55 | 01 00 | 80 | STATUS | CRC_L CRC_H | 0D
        LEN=1  类型   状态码
```

共 9 字节。状态码在偏移 5，CRC 覆盖 `01 00 80 STATUS`。

| 状态码 | 含义 | 上位机怎么处理 |
|---|---|---|
| `0x00` | OK，整帧已应用 | 继续 |
| `0x01` | 帧类型或长度不认识，整帧未应用 | 检查 TYPE 是否为 `0x01`、LEN 是否为 768 |
| `0x02` | CRC 校验失败，整帧未应用 | 检查 CRC 算法、校验范围、小端顺序 |

实际字节：

```
状态 0：AA 55 01 00 80 00 EC E9 0D
状态 1：AA 55 01 00 80 01 CD F9 0D
状态 2：AA 55 01 00 80 02 AE C9 0D
```

帧尾不对或 LEN 超限时**不回应答**：这时通常已经丢字节失步，回包只会被后续数据
当成假帧头刷屏。这类错误只记在板子的 `LED_Cmd_Debug.FrameErrors` 里。

---

## 7. 示例

### 7.1 只点亮左上角一颗红灯

256 颗灯里只有 index 0 是红色 `(255, 0, 0)`，其余全 0。负载前 3 字节是
`FF 00 00`，后面 765 字节都是 `00`。

```
帧头：   AA 55
LEN：    00 03        （768 = 0x0300，小端）
TYPE：   01
负载：   FF 00 00 00 00 00 ...（共 768 字节，后 765 字节为 0）
CRC：    2E 10
帧尾：   0D

整帧长度 776 字节。
```

### 7.2 整板红色

负载 = `FF 00 00` 重复 256 次。

```
帧头：   AA 55
LEN：    00 03
TYPE：   01
负载：   FF 00 00 FF 00 00 ...（共 768 字节）
CRC：    50 CD
帧尾：   0D
```

### 7.3 整板熄灭

负载 768 字节全 0。

---

## 8. 参考代码

### 8.1 Python（pyserial）

```python
import binascii
import serial

PANEL_W = PANEL_H = 16
LED_NUM = PANEL_W * PANEL_H
PIXEL_BYTES = LED_NUM * 3

TYPE_PIXELS = 0x01
TYPE_REPLY = 0x80
TAIL = 0x0D
REPLY_LEN = 9


def build_frame(frame_type, payload):
    # LEN 只算 payload；CRC 覆盖 LEN + TYPE + PAYLOAD
    body = bytes((len(payload) & 0xFF, (len(payload) >> 8) & 0xFF, frame_type))
    body += bytes(payload)
    crc = binascii.crc_hqx(body, 0xFFFF)          # CRC-16/CCITT-FALSE
    return b"\xAA\x55" + body + bytes((crc & 0xFF, crc >> 8, TAIL))


def new_frame():
    return bytearray(PIXEL_BYTES)                 # 全 0 = 整板熄灭


def set_pixel(fb, x, y, rgb):
    if 0 <= x < PANEL_W and 0 <= y < PANEL_H:
        i = (y * PANEL_W + x) * 3
        fb[i], fb[i + 1], fb[i + 2] = rgb


ser = serial.Serial("/dev/tty.usbmodem1101", 115200, timeout=1)

fb = new_frame()
set_pixel(fb, 0, 0, (255, 0, 0))                  # 左上角红灯
ser.write(build_frame(TYPE_PIXELS, fb))

reply = ser.read(REPLY_LEN)                       # 必须读走应答
assert len(reply) == REPLY_LEN, "没收到完整应答"
assert reply[0:2] == b"\xAA\x55" and reply[-1] == TAIL, "应答帧头帧尾不对"
assert reply[4] == TYPE_REPLY, "不是应答帧"
assert reply[5] == 0, f"板子拒绝：状态 {reply[5]}"
```

### 8.2 C / C++

```c
#include <stdint.h>

#define PIXEL_BYTES 768u

static uint16_t crc16_update(uint16_t crc, uint8_t data)
{
    crc ^= (uint16_t)data << 8;
    for (int i = 0; i < 8; i++)
        crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                              : (uint16_t)(crc << 1);
    return crc;
}

/* 返回整帧长度（8 + payload_len） */
static uint16_t build_frame(uint8_t *out, uint8_t type,
                            const uint8_t *payload, uint16_t payload_len)
{
    uint16_t n = 0, crc = 0xFFFFu;

    out[n++] = 0xAA;
    out[n++] = 0x55;
    out[n++] = (uint8_t)(payload_len & 0xFFu);
    out[n++] = (uint8_t)(payload_len >> 8);
    out[n++] = type;

    for (uint16_t i = 0; i < payload_len; i++)
        out[n++] = payload[i];

    crc = crc16_update(crc, (uint8_t)(payload_len & 0xFFu));
    crc = crc16_update(crc, (uint8_t)(payload_len >> 8));
    crc = crc16_update(crc, type);
    for (uint16_t i = 0; i < payload_len; i++)
        crc = crc16_update(crc, payload[i]);

    out[n++] = (uint8_t)(crc & 0xFFu);
    out[n++] = (uint8_t)(crc >> 8);
    out[n++] = 0x0D;
    return n;
}

uint8_t payload[PIXEL_BYTES] = {0};   /* 全灭 */
uint8_t frame[8 + PIXEL_BYTES];

/* 左上角红灯 */
payload[0] = 255;
payload[1] = 0;
payload[2] = 0;

uint16_t len = build_frame(frame, 0x01, payload, PIXEL_BYTES);
write(fd, frame, len);

uint8_t reply[9];
read(fd, reply, sizeof(reply));
/* reply[4] == 0x80，reply[5] == 0 表示被接受 */
```

---

## 9. 测试脚本

### 9.1 逐灯画面测试

`tools/panel_test.py` 是现成的逐灯测试工具，所有画面都在上位机算好：

- `scroll`：用脚本内置的 5×7 字模滚动显示 `0-9 A-Z`；
- `box`：彩色方块沿正弦轨迹移动，验证坐标映射；
- `plasma`：每颗灯独立彩色渐变，验证逐灯 RGB 和带宽。

```bash
pip install pyserial
python3 tools/panel_test.py                                  # 自动找串口，滚动文字
python3 tools/panel_test.py --port COM5 --pattern box
python3 tools/panel_test.py --pattern plasma --delay 0.05
python3 tools/panel_test.py --text HELLO --color blue --brightness 64
```

默认亮度 32（整帧 RGB 等比缩放），避免 256 颗灯全亮时电流过大。
每帧都会统计应答，状态非 0 时打印出错帧号。

### 9.2 数字切换 / 平移 / 缩放 / 变色

`tools/serial_move_test.py` 是数字显示的主测试工具，字模沿用上一版固化在固件里的
5×7 点阵（数字为七段数码管字形），但渲染全部改到上位机完成：

- 每 `--char-hold` 秒按 `0-9` 顺序切换字符（`--random` 改为随机）；
- 每 `--size-hold` 秒在旧固件的四档尺寸 `5×7 / 6×8 / 8×11 / 10×14` 间切换，
  拉伸规则与旧固件一致；
- 字模沿两条不同周期的正弦轨迹在板内平移（`--move-speed 0` 居中不动）；
- 颜色默认每 `--color-hold` 秒红/蓝交替，`--color red` 或 `--color blue` 可固定；
- 默认亮度 16；
- 干扰开关默认关闭，可同时使用，也可以带数量：
  `--noise N` 随机撒 `0~N` 个噪点（省略 N = 5）；
  `--erode N` 字模里随机消失 `0~N` 个点（省略 N = 5）；
  `--dilate N` 做 N 次 4 邻域膨胀（省略 N = 1）。
- 噪点/腐蚀不再每帧乱跳：`--interference-hold` 控制重新抽样的间隔，
  默认 1.0 秒，段内位置固定。
- 所有选项都能在同一条命令里组合。

```bash
python3 tools/serial_move_test.py                       # 自动找串口，默认动画
python3 tools/serial_move_test.py --port COM5 --random
python3 tools/serial_move_test.py --color red --noise
python3 tools/serial_move_test.py --noise 5 --erode 3 --dilate 1
python3 tools/serial_move_test.py --noise 2 --erode --color blue --sizes 3,4
python3 tools/serial_move_test.py --noise --erode --interference-hold 2
python3 tools/serial_move_test.py --dry-run --frames 40 # 不连板子，终端看帧
```

每帧都会读走 9 字节应答并统计；`--dry-run` 用 ASCII 在终端预览，便于先检查
字形和干扰是否符合预期。

### 9.3 播放 Bad Apple / 任意视频

`tools/play_badapple.py` 把视频逐帧解码成 16×16 黑白剪影，再按逐灯 RGB
协议连续下发；剪影、阈值、颜色、亮度全部在 PC 上算好。Bad Apple 视频已放在
`tools/badapple.mp4`（已裁掉左右黑边，480×360），不传 `--video` 时默认播放它。

```bash
pip install opencv-python numpy pyserial
python3 tools/play_badapple.py                          # 默认播放本地 badapple.mp4
python3 tools/play_badapple.py --color red --brightness 48
python3 tools/play_badapple.py --fit letterbox --loop
python3 tools/play_badapple.py --video /path/to/other.mp4
```

一键运行：macOS 在 Finder 里双击 `tools/play_badapple.command`，Windows 双击
`tools/play_badapple.bat`。需要设置参数时从终端调用这两个启动器，参数会原样
转发给脚本，例如：

```bash
./tools/play_badapple.command --color red --brightness 48 --loop
tools\play_badapple.bat --color red --brightness 48 --loop
```

- `--fit crop`（默认）居中裁成方形，`letterbox` 保留原比例留黑边，`stretch` 直接拉伸。
- `--invert` 用于“黑剪影白背景”的片源；`--start/--duration` 可截取片段。
- `--dry-run` 不连板子，只验证视频解码和剪影转换。
- 脚本会持续读应答，结束时默认清屏（`--keep-last` 保留最后一帧）。

### 9.4 RGB 流水灯

`tools/rgb_flow.py` 是逐灯 RGB 的流水灯效果，所有颜色都在上位机算好：

- `chase`（默认）：带头尾的彗星沿 256 颗灯的链序移动，尾巴线性变暗，
  颜色在 HSV 色环上流动；
- `rainbow`：整板铺满彩虹，`--bands` 道色带沿灯链方向流动。

```bash
pip install pyserial
python3 tools/rgb_flow.py
python3 tools/rgb_flow.py --speed 40 --tail 24
python3 tools/rgb_flow.py --mode rainbow --bands 3 --color-speed 0.3
python3 tools/rgb_flow.py --reverse --brightness 32
python3 tools/rgb_flow.py --dry-run --frames 60
```

默认亮度 16；`--dry-run` 在终端用彩色块预览（输出不是终端时退化成 ASCII）。
每帧都会读走应答并统计，结束时默认清屏。

---

## 10. 排错

先确认链路，再看协议：

| 现象 | 排查方向 |
|---|---|
| 电脑上没有串口 | 换 USB 线 / 口；设备名应是 `STM32 Virtual ComPort` |
| `USB_Debug.RxBytes` 不涨 | 上位机没真正打开端口，或发到了别的串口 |
| 收不到应答 | 帧长算错（应为 8 + LEN）、帧尾不是 `0x0D`、CRC 不对，或上位机没读 |
| 应答总是状态 1 | LEN 不是 768，或 TYPE 不是 `0x01` |
| 应答总是状态 2 | CRC 算法/校验范围不对：必须覆盖 LEN_L、LEN_H、TYPE、PAYLOAD |
| 应答很慢 / 越用越卡 | 上位机没读应答，发送一直忙；每发一帧读 9 字节 |
| 整板不亮 | 负载全 0，或亮度缩放到 0；非法帧会让显示保持上一帧 |
| 只有部分灯亮 / 位置错 | index 必须是 `row * 16 + col`，行优先；坐标原点左上角 |
| 颜色不对 | 协议是 R,G,B；WS2812 内部是 GRB，固件已转换，检查上位机字节顺序 |
| 画面撕裂 / 丢帧 | 发送速度快过约 130 帧/秒，或没读应答；降低帧率或每帧读应答 |

板子侧对应的调试变量（调试器 Watch 窗口）：

| 变量 | 看什么 |
|---|---|
| `LED_Cmd_Debug.OkPackets` | 成功应用了多少像素帧 |
| `LED_Cmd_Debug.ErrPackets` | 类型/长度被拒了多少帧 |
| `LED_Cmd_Debug.CrcErrors` | CRC 失败次数 |
| `LED_Cmd_Debug.FrameErrors` | 帧尾不对 / LEN 超限次数 |
| `LED_Cmd_Debug.LastError` | 0=OK 1=类型/长度 2=CRC 3=帧结构 |
| `LED_Cmd_Debug.LastLen` | 最近一帧的 LEN，正常应为 768 |
| `USB_Debug.LastRx` / `LastRxLen` | 最近收到的原始 USB 包 |
| `USB_Debug.RxBytes` / `RxPackets` | 收到没收到（不涨就是链路问题） |
| `USB_Debug.RxDropped` | 环形缓冲满丢掉的字节数 |
| `USB_Debug.LineState` | 上位机有没有打开串口 |
| `WS2812_Send_Count` | WS2812 实际发了几帧；不涨 = DMA 没启动 |
| `WS2812_DMA_Status` | 最近一次 `HAL_TIM_PWM_Start_DMA` 的返回值 |

关于假帧头：因为先读 LEN 再按长度收帧，负载里出现 `AA 55` 不会被误判。
只有帧尾或 CRC 校验失败时才回退到“逐字节找 `AA 55`”的重新同步状态。

---

## 11. 版本变更

| 版本 | 帧长 | 变更 |
|---|---|---|
| 当前 | 776 字节（像素帧） | 逐灯 RGB；上位机负责字模、坐标、缩放、颜色、亮度、动画；帧头+长度+CRC16 |
| 旧版 | 14 字节 | 字模协议：`EN/CHAR/X/Y/SIZE/COLOR/MODE/BRIGHT/BMIN/BMAX/PERIOD` |

旧版 14 字节字模协议与本版**完全不兼容**：板子不再内置字库，也不再解析字符码、
坐标、尺寸、呼吸参数。上位机必须升级到逐灯 RGB 帧。

协议定义在 `Application/Task/Inc/LED_Cmd.h`，解析与 CRC 校验在
`Application/Task/Src/LED_Cmd.c`，WS2812 时序驱动在
`Application/Task/Src/ws2812b.c`。