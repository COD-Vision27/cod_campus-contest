"""Hardware-free CLI regression; all output and shared memory are isolated."""

import json
import os
from pathlib import Path
import re
import selectors
import signal
import subprocess
import sys
import tempfile
import time
import uuid


JUDGE, CONFIG, FFPROBE, FFMPEG = sys.argv[1:]


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def command(root, name, *extra, verbose=True):
    return [
        JUDGE, "--config", CONFIG, "--source", "synthetic",
        "--board-controller", "console", "--fixed-board", "--prediction-timeout-ms", "0",
        "--runtime-dir", str(root / (name + "-runtime")),
        "--shm-name", "/judge_video_" + uuid.uuid4().hex, "--seed", "123",
        *(["--verbose"] if verbose else []),
        *map(str, extra),
    ]


def run(args, expected=0):
    result = subprocess.run(args, capture_output=True, text=True, timeout=15)
    check(result.returncode == expected, result.stdout + result.stderr)
    return result.stdout + result.stderr


def inspect(path, expected_count, log):
    result = subprocess.run([
        FFPROBE, "-v", "error", "-count_frames", "-select_streams", "v:0",
        "-show_entries", "stream=codec_name,width,height,r_frame_rate,nb_read_frames",
        "-of", "json", str(path),
    ], check=True, capture_output=True, text=True, timeout=10)
    stream = json.loads(result.stdout)["streams"][0]
    check(stream["codec_name"] == "mjpeg", stream)
    check((stream["width"], stream["height"]) == (640, 480), stream)
    check(stream["r_frame_rate"] == "30/1", stream)
    check(int(stream["nb_read_frames"]) == expected_count, stream)
    check(f"finished frames={expected_count} " in log, log)
    check(f"frames={expected_count} fps=30" in log, log)
    # Decode to BGR, then compare an interior patch against each frame's truth.
    decoded = subprocess.run([
        FFMPEG, "-v", "error", "-i", str(path), "-f", "rawvideo",
        "-pix_fmt", "bgr24", "pipe:1",
    ], check=True, capture_output=True, timeout=10).stdout
    frame_bytes = 640 * 480 * 3
    check(len(decoded) == expected_count * frame_bytes, "decoded frame count differs")
    truths = {int(frame): int(color) for frame, color in
              re.findall(r"\[frame (\d+)\] truth=([01])/", log)}
    check(len(truths) == expected_count, log)
    for frame in range(expected_count):
        expected = (25, 25, 190) if truths[frame] == 0 else (190, 55, 25)
        for channel in range(3):
            mean = sum(decoded[frame * frame_bytes + (y * 640 + x) * 3 + channel]
                       for y in range(70, 78) for x in range(145, 153)) / 64
            check(abs(mean - expected[channel]) < 12,
                  f"BGR mismatch frame={frame} channel={channel}: {mean} vs {expected}")


def interrupted(root, signum):
    name = "signal-" + str(signum)
    output = root / (name + ".avi")
    process = subprocess.Popen(command(root, name, "--record-video", output),
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    prefix = b""
    try:
        os.set_blocking(process.stdout.fileno(), False)
        with selectors.DefaultSelector() as selector:
            selector.register(process.stdout, selectors.EVENT_READ)
            deadline = time.monotonic() + 8
            while b"[frame 3]" not in prefix:
                check(process.poll() is None, prefix.decode(errors="replace"))
                check(time.monotonic() < deadline, "judge did not publish frames")
                for key, _ in selector.select(timeout=0.2):
                    prefix += os.read(key.fd, 65536)
        os.set_blocking(process.stdout.fileno(), True)
        process.send_signal(signum)
        suffix, _ = process.communicate(timeout=8)
        log = (prefix + suffix).decode()
        check(process.returncode == 0, log)
        count = int(re.search(r"finished frames=(\d+)", log).group(1))
        inspect(output, count, log)
    finally:
        if process.poll() is None:
            process.kill()
            process.communicate()


def main():
    with tempfile.TemporaryDirectory(prefix="judge-video-integration-") as directory:
        root = Path(directory)
        output = root / "published frames.avi"
        log = run(command(root, "normal", "--record-video", output,
                          "--max-frames", 12, "--state-min-frames", 3,
                          "--state-max-frames", 3, "--no-realtime"))
        inspect(output, 12, log)
        eof_output = root / "source-ended.avi"
        log = run(command(root, "eof", "--source", "video", "--video", output,
                          "--record-video", eof_output, "--state-min-frames", 3,
                          "--state-max-frames", 3, "--no-realtime"))
        inspect(eof_output, 12, log)
        original = output.read_bytes()
        log = run(command(root, "existing", "--record-video", output), expected=1)
        check("never overwritten" in log, log)
        check(output.read_bytes() == original, "existing video was changed")
        check(not (root / "existing-runtime").exists(), "invalid path reached runtime")
        log = run(command(root, "extension", "--record-video", root / "bad.mp4"), expected=1)
        check(".avi" in log, log)
        log = run(command(root, "exclusive", "--record-video", root / "unused.avi",
                          "--record-preview", root), expected=1)
        check("mutually exclusive" in log and not (root / "unused.avi").exists(), log)
        log = run(command(root, "parent", "--record-video", root / "missing" / "out.avi"), expected=1)
        check("directory" in log, log)
        no_frames = root / "no-frames.avi"
        log = run(command(root, "no-frames", "--source", "video",
                          "--video", root / "nonexistent-input.avi",
                          "--record-video", no_frames), expected=1)
        check("no frames recorded" in log and not no_frames.exists(), log)
        log = run(command(root, "live", "--max-frames", 3, "--no-realtime", verbose=False))
        check(len(re.findall(r"^\[frame \d+\] truth=[01]/\d answer=MISSING result=WRONG", log, re.M)) == 3,
              log)
        check(len(log.splitlines()) == 4 and log.splitlines()[-1].startswith("finished frames=3 "), log)
        log = run(command(root, "quiet", "--max-frames", 3, "--no-realtime", "--quiet"))
        check(log.startswith("finished frames=3 ") and len(log.splitlines()) == 1, log)
        check("answered_frames=0 missing_frames=3" in log, log)
        quick_config = root / "short-match.yaml"
        config_text, matches = re.subn(r"^  duration_seconds: \d+$", "  duration_seconds: 1",
                                       Path(CONFIG).read_text(), flags=re.M)
        check(matches == 1, "expected one competition duration in the configuration")
        quick_config.write_text(config_text)
        started = time.monotonic()
        log = run(command(root, "timer", "--config", quick_config,
                          "--prediction-timeout-ms", 5000, "--quiet", verbose=False))
        elapsed = time.monotonic() - started
        check(0.9 <= elapsed < 4, f"match ran for {elapsed:.3f}s\n{log}")
        check(log.startswith("finished frames=") and len(log.splitlines()) == 1, log)
        check("time_limit_reached=yes" in log, log)
        interrupted(root, signal.SIGINT)
        interrupted(root, signal.SIGTERM)
    print("PASS: AVI/MJPG 30fps, decoded count/size/BGR, no overwrite, disabled, SIGINT/SIGTERM")


if __name__ == "__main__":
    main()
