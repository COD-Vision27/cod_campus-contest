#!/usr/bin/env python3
"""16×16 灯板数字演示：0-9 切换 / 平移 / 缩放 / 变色 / 噪点与腐蚀干扰。

字模沿用上一版固化在固件里的 5×7 点阵（数字是七段数码管字形，
见已删除的 Application/Task/Src/ws2812_effect.c），但现在所有渲染都在
上位机完成，按逐灯 RGB 协议连续下发：

    AA 55 | LEN(2,小端) | TYPE=0x01 | 256×R,G,B | CRC16(2,小端) | 0D

每帧板子都会回 9 字节应答，脚本边发边读，不读会把板子的解析卡住。

默认动画：
  - 数字每 --char-hold 秒按 0-9 顺序切换（--random 改为随机）；
  - 尺寸每 --size-hold 秒在旧固件的四档 5×7 / 6×8 / 8×11 / 10×14 间切换；
  - 字模沿两条不同周期的正弦轨迹在板内平移（--move-speed 0 则居中不动）；
  - 颜色默认每 --color-hold 秒红/蓝交替（--color 可固定红或蓝）；
  - 默认亮度 16。

干扰开关（默认都关，可同时使用，也可带数量）：
  - --noise [N]：随机撒 0~N 个噪点，只写 --noise 等于 5；
  - --erode [N]：字模里随机消失 0~N 个点，只写 --erode 等于 5；
  - --dilate [N]：对字形做 N 次 4 邻域膨胀，只写 --dilate 等于 1；
  - --interference-hold S：噪点/腐蚀每 S 秒重新抽一次（默认 1.0，不再每帧乱跳）。

所有参数都可以在同一条命令里组合，例如：
    python3 tools/serial_move_test.py --noise 5 --erode 3 --dilate 1 \
        --color red --brightness 16 --sizes 3,4 --move-speed 0.5

用法：
    pip install pyserial
    python3 tools/serial_move_test.py                        # 自动找串口
    python3 tools/serial_move_test.py --port COM5 --random
    python3 tools/serial_move_test.py --color red --noise
    python3 tools/serial_move_test.py --erode --noise
    python3 tools/serial_move_test.py --dry-run --frames 40  # 不连板子，终端看帧
"""

import argparse
import binascii
import glob
import math
import random
import sys
import time

PANEL_W = 16
PANEL_H = 16
LED_NUM = PANEL_W * PANEL_H
PIXEL_BYTES = LED_NUM * 3       # 每颗灯 R,G,B

TYPE_PIXELS = 0x01
TYPE_REPLY = 0x80
TAIL = 0x0D
REPLY_LEN = 9

# 与上一版固件 ws2812_effect.c 完全一致：下标 0~9='0'~'9'，10~35='A'~'Z'。
# 每字符 7 字节、一字节一行，行内 bit4=最左列、bit0=最右列。
# 数字采用七段数码管字形；'1' 居中一竖（0x04），不是靠左。
GLYPHS = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
FONT_5X7 = (
    (0x1F, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1F),  # 0
    (0x00, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00),  # 1
    (0x1F, 0x01, 0x01, 0x1F, 0x10, 0x10, 0x1F),  # 2
    (0x1F, 0x01, 0x01, 0x1F, 0x01, 0x01, 0x1F),  # 3
    (0x00, 0x11, 0x11, 0x1F, 0x01, 0x01, 0x00),  # 4
    (0x1F, 0x10, 0x10, 0x1F, 0x01, 0x01, 0x1F),  # 5
    (0x1F, 0x10, 0x10, 0x1F, 0x11, 0x11, 0x1F),  # 6
    (0x1F, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00),  # 7
    (0x1F, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x1F),  # 8
    (0x1F, 0x11, 0x11, 0x1F, 0x01, 0x01, 0x1F),  # 9
    (0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),  # A
    (0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E),  # B
    (0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E),  # C
    (0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C),  # D
    (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F),  # E
    (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10),  # F
    (0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E),  # G
    (0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),  # H
    (0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E),  # I
    (0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C),  # J
    (0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11),  # K
    (0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F),  # L
    (0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11),  # M
    (0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11),  # N
    (0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),  # O
    (0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10),  # P
    (0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D),  # Q
    (0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11),  # R
    (0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E),  # S
    (0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04),  # T
    (0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),  # U
    (0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04),  # V
    (0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11),  # W
    (0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11),  # X
    (0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04),  # Y
    (0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F),  # Z
)
FONT = dict(zip(GLYPHS, FONT_5X7))

FONT_COLS = 5
FONT_ROWS = 7

# 上一版固件的四档尺寸（不是放大倍数）：档位 → (宽, 高) 灯珠
GLYPH_SIZES = {
    1: (5, 7),
    2: (6, 8),
    3: (8, 11),
    4: (10, 14),
}


def crc16(data):
    """CRC-16/CCITT-FALSE，与板子一致。"""
    return binascii.crc_hqx(bytes(data), 0xFFFF)


def build_frame(payload):
    """AA 55 | LEN_L LEN_H | TYPE | PAYLOAD | CRC_L CRC_H | 0D"""
    body = bytes((len(payload) & 0xFF, (len(payload) >> 8) & 0xFF, TYPE_PIXELS))
    body += bytes(payload)
    crc = crc16(body)
    return b"\xAA\x55" + body + bytes((crc & 0xFF, crc >> 8, TAIL))


# ---------------------------------------------------------------------------
# 字模渲染（全部照抄旧固件的最近邻拉伸规则，保证字形一致）
# ---------------------------------------------------------------------------

def glyph_src_index(d, dst_num, src_num):
    """目标第 d 个灯珠取源图第几个点；中心对齐，放大时复制行列分布均匀。"""
    return ((d * 2 + 1) * src_num) // (dst_num * 2)


def scale_glyph(ch, size):
    """5×7 字模按尺寸档位拉伸，返回 bool 二维列表（True=亮）。"""
    rows = FONT[ch]
    w, h = GLYPH_SIZES[size]
    mask = [[False] * w for _ in range(h)]
    for dy in range(h):
        bits = rows[glyph_src_index(dy, h, FONT_ROWS)]
        for dx in range(w):
            fc = glyph_src_index(dx, w, FONT_COLS)
            if bits & (0x10 >> fc):
                mask[dy][dx] = True
    return mask


def neighbors4(px, py):
    yield px + 1, py
    yield px - 1, py
    yield px, py + 1
    yield px, py - 1


def rng_for(seed, segment, salt):
    """干扰项的抽样随机源：同一种子 + 同一段号 → 同一批点。"""
    return random.Random(seed * 7919 + salt * 104729 + segment)


def dilate_local(lit, iterations):
    """4 邻域膨胀 iterations 次（字模局部坐标，允许越出字模框）。"""
    for _ in range(iterations):
        extra = set()
        for px, py in lit:
            for nx, ny in neighbors4(px, py):
                if (nx, ny) not in lit:
                    extra.add((nx, ny))
        lit |= extra


def held_erode_local(lit, max_points, seed, segment):
    """腐蚀：按段从字模亮点里随机挑 0~max_points 个点消失。

    点在字模局部坐标里选，段内保持不变，所以字模平移时缺口跟着走；
    换字符/换尺寸后字模变了才会重新落点。
    """
    if max_points <= 0 or not lit:
        return set()
    rng = rng_for(seed, segment, salt=4)
    want = rng.randint(0, max_points)
    return set(rng.sample(sorted(lit), min(want, len(lit))))


def held_noise_cells(max_points, seed, segment):
    """噪点：按段随机挑 0~max_points 个板面绝对坐标，段内位置固定。"""
    if max_points <= 0:
        return set()
    rng = rng_for(seed, segment, salt=5)
    want = rng.randint(0, max_points)
    cells = [(px, py) for py in range(PANEL_H) for px in range(PANEL_W)]
    return set(rng.sample(cells, want))


def render_payload(ch, size, x, y, rgb, erode_max, dilate, noise_max, seed,
                   segment):
    """生成一帧 768 字节负载；返回 (payload, 亮灯集合, 噪点数, 腐蚀点数)。"""
    mask = scale_glyph(ch, size)
    local_lit = {(gx, gy) for gy, row in enumerate(mask)
                 for gx, on in enumerate(row) if on}
    dilate_local(local_lit, dilate)

    eroded_local = held_erode_local(local_lit, erode_max, seed, segment)
    local_lit -= eroded_local

    lit = {(x + gx, y + gy) for gx, gy in local_lit
           if 0 <= x + gx < PANEL_W and 0 <= y + gy < PANEL_H}

    # 噪点是板面上的固定点；被字模盖住时就不再算“额外”的点
    added_noise = held_noise_cells(noise_max, seed, segment) - lit
    lit |= added_noise

    payload = bytearray(PIXEL_BYTES)
    for px, py in lit:
        i = (py * PANEL_W + px) * 3
        payload[i] = rgb[0]
        payload[i + 1] = rgb[1]
        payload[i + 2] = rgb[2]
    return bytes(payload), lit, len(added_noise), len(eroded_local)


# ---------------------------------------------------------------------------
# 动画参数
# ---------------------------------------------------------------------------

COLORS = {
    "red": (255, 0, 0),
    "blue": (0, 0, 255),
}
COLOR_CYCLE = ("red", "blue")
NOISE_MAX = 5
ERODE_MAX = 5


def segment_choice(seq, hold, t, use_random, seed, salt=0):
    """每 hold 秒换一个值；随机模式用种子+段号，同一段内保持稳定。"""
    seg = int(t / hold)
    if not use_random:
        return seg, seq[seg % len(seq)]
    pick = random.Random(seed * 7919 + salt * 104729 + seg).choice(seq)
    return seg, pick


def glyph_position(w, h, t, speed):
    """在能完整放下字模的范围内做李萨如轨迹；speed=0 则居中不动。"""
    if speed <= 0:
        return (PANEL_W - w) // 2, (PANEL_H - h) // 2
    ax = (PANEL_W - w) / 2.0
    ay = (PANEL_H - h) / 2.0
    x = ax + ax * math.sin(2.0 * math.pi * t * speed / 6.0)
    y = ay + ay * math.sin(2.0 * math.pi * t * speed / 8.0 + 1.3)
    return int(round(x)), int(round(y))


def current_color(args, t):
    """固定红/蓝，或按 --color-hold 在红蓝之间交替。"""
    if args.color is not None:
        name = args.color
    else:
        _, name = segment_choice(COLOR_CYCLE, args.color_hold, t,
                                 args.random, args.seed, salt=3)
    scale = args.brightness
    return tuple((c * scale) // 255 for c in COLORS[name])


# ---------------------------------------------------------------------------
# 串口 / 应答
# ---------------------------------------------------------------------------

class ReplyReader:
    """把零散应答字节拼成 9 字节帧，统计状态码。"""

    def __init__(self):
        self.buf = bytearray()
        self.ok = 0
        self.bad = 0
        self.last_status = None

    def poll(self, ser):
        n = ser.in_waiting
        if n:
            self.buf += ser.read(n)
        while len(self.buf) >= REPLY_LEN:
            f = bytes(self.buf[:REPLY_LEN])
            if (f[0:2] != b"\xAA\x55" or f[2] != 1 or f[3] != 0 or
                    f[4] != TYPE_REPLY or f[8] != TAIL or
                    crc16(f[2:6]) != (f[6] | (f[7] << 8))):
                del self.buf[:1]
                continue
            self.last_status = f[5]
            if f[5] == 0:
                self.ok += 1
            else:
                self.bad += 1
                print(f"\n应答错误 status={f[5]}")
            del self.buf[:REPLY_LEN]


def find_port():
    for pattern in ("/dev/tty.usbmodem*", "/dev/cu.usbmodem*", "/dev/ttyACM*"):
        hits = sorted(glob.glob(pattern))
        if hits:
            return hits[0]

    from serial.tools import list_ports

    for p in list_ports.comports():
        desc = p.description or ""
        if any(k in desc for k in ("STMicro", "Virtual", "USB", "串行")):
            return p.device
    return None


# ---------------------------------------------------------------------------
# 命令行
# ---------------------------------------------------------------------------

def parse_sizes(text):
    try:
        sizes = tuple(int(s) for s in text.split(",") if s.strip())
    except ValueError:
        raise argparse.ArgumentTypeError("尺寸档位用逗号分隔，例如 1,2,3,4")
    if not sizes or any(s < 1 or s > 4 for s in sizes):
        raise argparse.ArgumentTypeError("尺寸档位只能是 1~4")
    return sizes


def parse_args():
    ap = argparse.ArgumentParser(
        description="16×16 灯板数字演示：切换/平移/缩放/变色/噪点/腐蚀")
    ap.add_argument("--port", help="串口，例如 /dev/tty.usbmodem1101 或 COM5；不填则自动找")
    ap.add_argument("--chars", default="0123456789",
                    help="参与切换的字符，默认 0-9；字模另含 A-Z")
    ap.add_argument("--char-hold", type=float, default=2.0,
                    help="每个字符保持秒数（默认 2.0）")
    ap.add_argument("--size-hold", type=float, default=2.0,
                    help="每个尺寸档位保持秒数（默认 2.0）")
    ap.add_argument("--sizes", type=parse_sizes, default=(1, 2, 3, 4),
                    help="尺寸档位循环，默认 1,2,3,4；档位越大字越大")
    ap.add_argument("--random", action="store_true",
                    help="字符和尺寸改为每段随机（默认顺序循环）")
    ap.add_argument("--seed", type=int, default=1, help="随机种子（默认 1）")
    ap.add_argument("--move-speed", type=float, default=1.0,
                    help="平移速度倍率，0 = 居中不动（默认 1.0）")
    ap.add_argument("--color", choices=tuple(COLORS), default=None,
                    help="固定 red 或 blue；不填则按 --color-hold 红蓝交替")
    ap.add_argument("--color-hold", type=float, default=2.0,
                    help="红/蓝交替的保持秒数（默认 2.0）")
    ap.add_argument("--brightness", type=int, default=16,
                    help="亮度缩放 0~255（默认 16，避免整板电流过大）")
    ap.add_argument("--noise", nargs="?", type=int, const=NOISE_MAX, default=0,
                    metavar="N",
                    help=f"噪点开关，可选上限 0~{NOISE_MAX}；只写 --noise 等于 {NOISE_MAX}（默认关）")
    ap.add_argument("--erode", nargs="?", type=int, const=ERODE_MAX, default=0,
                    metavar="N",
                    help=f"腐蚀开关，可选上限 0~{ERODE_MAX}；只写 --erode 等于 {ERODE_MAX}（默认关）")
    ap.add_argument("--dilate", nargs="?", type=int, const=1, default=0,
                    metavar="N",
                    help="膨胀开关，可选迭代次数 0~3；只写 --dilate 等于 1（默认关）")
    ap.add_argument("--interference-hold", type=float, default=1.0,
                    help="噪点/腐蚀多久重新抽样一次，秒（默认 1.0；越大变化越慢）")
    ap.add_argument("--delay", type=float, default=0.05,
                    help="每帧间隔秒数（默认 0.05，20 帧/秒）")
    ap.add_argument("--frames", type=int,
                    help="发多少帧后退出；不填一直跑到 Ctrl-C")
    ap.add_argument("--keep-last", action="store_true",
                    help="结束后保留最后一帧（默认清屏）")
    ap.add_argument("--dry-run", action="store_true",
                    help="不连串口，在终端用 ASCII 预览帧")
    args = ap.parse_args()

    args.chars = args.chars.upper()
    bad = [c for c in args.chars if c not in FONT]
    if bad:
        ap.error("字符 %s 没有字模，可用 0-9 A-Z" % "".join(bad))
    if args.char_hold <= 0 or args.size_hold <= 0 or args.color_hold <= 0:
        ap.error("--char-hold / --size-hold / --color-hold 必须大于 0")
    if not 0 <= args.brightness <= 255:
        ap.error("--brightness 范围 0~255")
    if not 0 <= args.noise <= NOISE_MAX:
        ap.error(f"--noise 范围 0~{NOISE_MAX}")
    if not 0 <= args.erode <= ERODE_MAX:
        ap.error(f"--erode 范围 0~{ERODE_MAX}")
    if not 0 <= args.dilate <= 3:
        ap.error("--dilate 范围 0~3")
    if args.interference_hold <= 0:
        ap.error("--interference-hold 必须大于 0")
    if args.delay < 0:
        ap.error("--delay 不能为负")
    if args.move_speed < 0:
        ap.error("--move-speed 不能为负")
    if args.frames is not None and args.frames <= 0:
        ap.error("--frames 必须大于 0")
    return args


def preview(t, ch, x, y, size, rgb, lit, noise, eroded, frame):
    w, h = GLYPH_SIZES[size]
    print(f"\n--- 帧 {frame}  t={t:5.2f}s  字符 '{ch}'  位置 ({x},{y})  "
          f"尺寸 {size} ({w}×{h})  颜色 #{rgb[0]:02X}{rgb[1]:02X}{rgb[2]:02X}  "
          f"噪点 {noise}  腐蚀 {eroded} ---")
    for py in range(PANEL_H):
        print("".join("#" if (px, py) in lit else "." for px in range(PANEL_W)))


def main():
    args = parse_args()

    ser = None
    reader = ReplyReader()
    if args.dry_run:
        print(f"dry-run：字符 {'/'.join(args.chars)}，尺寸 {args.sizes}，"
              f"噪点上限 {args.noise}，腐蚀上限 {args.erode}，"
              f"膨胀 {args.dilate}，干扰每 {args.interference_hold:g} 秒更新")
    else:
        import serial

        port = args.port or find_port()
        if not port:
            sys.exit("没找到串口，请用 --port 指定（或用 --dry-run 看预览）")
        try:
            ser = serial.Serial(port, 115200, timeout=0.05)
        except serial.SerialException as exc:
            sys.exit(f"打不开串口 {port}：{exc}")
        time.sleep(0.3)
        ser.reset_input_buffer()
        print(f"端口 {port}，字符 {'/'.join(args.chars)}，"
              f"{len(args.chars)} 字切换，尺寸 {args.sizes}，"
              f"噪点上限 {args.noise}，腐蚀上限 {args.erode}，"
              f"膨胀 {args.dilate}，干扰每 {args.interference_hold:g} 秒更新，"
              f"{1.0 / args.delay:.1f} 帧/秒")

    erode_max = args.erode
    noise_max = args.noise

    start = time.monotonic()
    next_frame = start
    next_preview = 0.0             # 相对 start 的秒数
    sent = 0
    last_report = start

    try:
        while True:
            t = time.monotonic() - start

            _, ch = segment_choice(args.chars, args.char_hold, t,
                                   args.random, args.seed, salt=1)
            # 尺寸段错开半个周期，避免和换字符同一时刻发生
            _, size = segment_choice(args.sizes, args.size_hold,
                                     t + args.size_hold / 2.0,
                                     args.random, args.seed, salt=2)
            w, h = GLYPH_SIZES[size]
            x, y = glyph_position(w, h, t, args.move_speed)
            rgb = current_color(args, t)
            interference_seg = int(t / args.interference_hold)

            payload, lit, noise, eroded = render_payload(
                ch, size, x, y, rgb, erode_max, args.dilate, noise_max,
                args.seed, interference_seg)

            if args.dry_run:
                if t >= next_preview:
                    preview(t, ch, x, y, size, rgb, lit, noise, eroded, sent + 1)
                    next_preview = t + 0.5
            else:
                reader.poll(ser)            # 先收走上一帧应答
                ser.write(build_frame(payload))
                reader.poll(ser)

            sent += 1
            if args.frames is not None and sent >= args.frames:
                break

            now = time.monotonic()
            next_frame += args.delay
            if now < next_frame:
                time.sleep(next_frame - now)
            else:
                next_frame = now          # 落后不补帧，避免积压

            if not args.dry_run and now - last_report >= 1.0:
                elapsed = now - start
                print(f"\r已发 {sent} 帧  {sent / elapsed:5.1f} fps  "
                      f"ACK OK {reader.ok}  错误 {reader.bad}  当前 '{ch}' "
                      f"({x},{y}) 尺寸 {size}", end="", flush=True)
                last_report = now
    except KeyboardInterrupt:
        print("\n已停止")
    except serial.SerialException as exc:
        print(f"\n串口错误：{exc}")
    finally:
        if ser is not None:
            for _ in range(10):           # 收尾读完最后几帧应答
                reader.poll(ser)
                time.sleep(0.02)
            ok_total, bad_total = reader.ok, reader.bad
            if not args.keep_last:
                try:
                    ser.write(build_frame(bytes(PIXEL_BYTES)))
                    time.sleep(0.05)
                    reader.poll(ser)
                except Exception:
                    pass
            ser.close()

    if args.dry_run:
        print(f"\n预览 {sent} 帧（未连串口）")
    else:
        print(f"\n发送 {sent} 帧，ACK OK {ok_total}，错误 {bad_total}，"
              f"未收到应答 {max(0, sent - ok_total - bad_total)}")


if __name__ == "__main__":
    main()