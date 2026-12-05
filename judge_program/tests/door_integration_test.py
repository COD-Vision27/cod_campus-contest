"""Check the competition and manual servo cycle through a pseudo-terminal."""

import binascii
from contextlib import closing
import mmap
import os
from pathlib import Path
import pty
import re
import select
import struct
import subprocess
import sys
import tempfile
import time
import uuid


CLOSE = bytes.fromhex("AA 55 02 00 02 84 03 D0 DC 0D")
OPEN = bytes.fromhex("AA 55 02 00 02 08 07 A1 C2 0D")


class Panel:
    def __init__(self, reject_first_open=False):
        self.master, self.slave = pty.openpty()
        self.device = os.ttyname(self.slave)
        self.pending = bytearray()
        self.moves = []
        self.reject_first_open = reject_first_open

    def close(self):
        os.close(self.master)
        os.close(self.slave)

    def poll(self):
        if not select.select([self.master], [], [], 0.002)[0]:
            return
        self.pending.extend(os.read(self.master, 4096))
        while len(self.pending) >= 5:
            size = int.from_bytes(self.pending[2:4], "little") + 8
            if len(self.pending) < size:
                return
            packet = bytes(self.pending[:size])
            del self.pending[:size]
            assert packet.startswith(b"\xaa\x55") and packet[-1] == 13, packet
            crc = binascii.crc_hqx(packet[2:-3], 0xFFFF)
            assert crc == int.from_bytes(packet[-3:-1], "little"), packet

            status = 0
            if packet[4] == 2:
                assert packet in (OPEN, CLOSE), packet
                self.moves.append(packet)
                if packet == OPEN and self.reject_first_open:
                    status = 4
                    self.reject_first_open = False
            else:
                assert packet[4] == 1, packet
            body = bytes((1, 0, 128, status))
            crc = binascii.crc_hqx(body, 0xFFFF).to_bytes(2, "little")
            os.write(self.master, b"\xaa\x55" + body + crc + b"\r")


def fixture_config(source, path, device, duration=17):
    text = source.read_text()
    for field, value in (("device", f'"{device}"'), ("protocol_ready", 1),
                         ("enabled", 1), ("duration_seconds", duration), ("hold_ms", 300)):
        text, count = re.subn(rf"^  {field}:.*$", f"  {field}: {value}", text, flags=re.M)
        if count != 1:
            raise ValueError(f"expected one {field} in {source}")
    path.write_text(text)


def wait_for_exit(process, panel, deadline):
    while process.poll() is None:
        assert time.monotonic() < deadline, "process did not stop"
        panel.poll()


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def test_manual_cycle(tool, source, root):
    with closing(Panel()) as panel:
        config = root / "manual.yaml"
        fixture_config(source, config, panel.device)
        with subprocess.Popen([tool, "--config", config, "--servo-cycle", "--interval-ms", "10"],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) as process:
            try:
                wait_for_exit(process, panel, time.monotonic() + 5)
                log, _ = process.communicate()
                assert process.returncode == 0 and "PASS:" in log, log
                assert panel.moves == [CLOSE, OPEN, CLOSE], panel.moves
            finally:
                stop(process)


def test_match_without_predictions(judge, source, root, *, reject_open=False, stop_early=False):
    with closing(Panel(reject_first_open=reject_open)) as panel:
        config = root / "short.yaml"
        fixture_config(source, config, panel.device, duration=1)
        shm = "/judge_door_" + uuid.uuid4().hex
        args = [judge, "--config", config, "--source", "synthetic", "--board-controller",
                "uart", "--fixed-board", "--board-response-delay-ms", "0",
                "--prediction-timeout-ms", "0", "--quiet", "--shm-name", shm,
                "--runtime-dir", root / "short-runtime"]
        if stop_early:
            args.extend(["--max-frames", "3"])
        with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True) as process:
            try:
                wait_for_exit(process, panel, time.monotonic() + 5)
                stdout, stderr = process.communicate()
                assert process.returncode == int(reject_open), (stdout, stderr)
                assert panel.moves == ([CLOSE] if stop_early else [CLOSE, OPEN]), panel.moves
                assert "door_credits_earned=0 door_credits_used=0 door_credits=0" in stdout, stdout
                assert f"time_limit_reached={'no' if stop_early else 'yes'}" in stdout, stdout
                if reject_open:
                    assert "opening at the match time limit was not acknowledged" in stderr, stderr
                else:
                    assert not stderr, stderr
            finally:
                stop(process)


def play_frames(process, panel, shared_path, runtime, log_path, started):
    truth = None
    while process.poll() is None and time.monotonic() - started < 4:
        panel.poll()
        truth = re.search(r"\[board command\].*?color=([01]) digit=(\d)", log_path.read_text())
        if truth and shared_path.exists():
            break
    else:
        raise AssertionError("judge did not publish the first board state")

    color, digit = map(int, truth.groups())
    schedule = iter([(5, "open\n"), (454, "op"), (458, "en\n"),
                     (467, "open\n"), (476, "open\n")])
    upcoming = next(schedule, None)
    last = -1
    with shared_path.open("rb") as handle, mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as shared, \
         (runtime / "predictions.csv").open("a", buffering=1) as answers, \
         (runtime / "commands.txt").open("a", buffering=1) as commands:
        while process.poll() is None:
            assert time.monotonic() - started < 22, "match did not end"
            panel.poll()
            # The little-endian header has an even sequence at offset 8 for a stable frame.
            sequence, frame = struct.unpack_from("<QQ", shared, 8)
            if not sequence or sequence % 2 or struct.unpack_from("<Q", shared, 8)[0] != sequence:
                continue
            # The board state is constant throughout this isolated match.
            for number in range(last + 1, frame + 1):
                prediction = (digit + 1) % 10 if number < 20 else digit
                answers.write(f"{number},{color},{prediction}\n")
            last = frame
            while upcoming and frame >= upcoming[0]:
                commands.write(upcoming[1])
                commands.flush()
                upcoming = next(schedule, None)


def test_match(judge, source, root):
    with closing(Panel(reject_first_open=True)) as panel:
        config = root / "match.yaml"
        fixture_config(source, config, panel.device)
        runtime = root / "runtime"
        shm = "/judge_door_" + uuid.uuid4().hex
        shared_path = Path("/dev/shm") / shm[1:]
        log_path = root / "match.log"
        args = [judge, "--config", config, "--source", "synthetic", "--board-controller",
                "uart", "--fixed-board", "--state-min-frames", "9000", "--state-max-frames",
                "9000", "--board-response-delay-ms", "0", "--verbose", "--seed", "123",
                "--runtime-dir", runtime, "--shm-name", shm]
        started = time.monotonic()
        with log_path.open("w") as log_file, subprocess.Popen(
                args, stdout=log_file, stderr=subprocess.STDOUT) as process:
            try:
                play_frames(process, panel, shared_path, runtime, log_path, started)
            finally:
                stop(process)
                if process.returncode != 0:
                    print(log_path.read_text()[-6000:], file=sys.stderr)

        log = log_path.read_text()
        assert process.returncode == 0 and not shared_path.exists(), log[-6000:]
        assert 16.9 <= time.monotonic() - started < 22
        # The successful request times out before the match sends its final open.
        assert panel.moves == [CLOSE, OPEN, CLOSE, OPEN, CLOSE, OPEN], panel.moves
        requests = re.findall(r"\[door \d+\] result=(\w+) remaining_credits=(\d+)", log)
        assert requests == [("DENIED", "0"), ("ERROR", "1"),
                            ("GRANTED", "0"), ("DENIED", "0")], requests
        assert re.search(r"^\[frame 449\].* door_credit=\+1$", log, re.M), log[-6000:]
        summary = next(line for line in log.splitlines() if line.startswith("finished "))
        assert "door_credits_earned=1 door_credits_used=1 door_credits=0" in summary, summary
        assert "time_limit_reached=yes" in summary, summary
        assert "[door servo] action=open reason=time_limit ack=OK" in log, log[-6000:]


if __name__ == "__main__":
    judge, tool, config = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="judge-door-test.") as directory:
        root = Path(directory)
        test_manual_cycle(tool, config, root)
        test_match_without_predictions(judge, config, root)
        test_match_without_predictions(judge, config, root, reject_open=True)
        test_match_without_predictions(judge, config, root, stop_early=True)
        test_match(judge, config, root)
    print("PASS: manual servo cycle, match credit, rejected ACK, retry, and time-limit opening")
