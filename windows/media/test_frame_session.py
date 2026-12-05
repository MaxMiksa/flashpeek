"""Run on Windows: python test_frame_session.py <built FlashPeekMedia.exe> (requires ffmpeg)."""
import ctypes
import json
from pathlib import Path
from queue import Queue
import subprocess
import sys
import tempfile
from threading import Thread


def start(worker, source):
    process = subprocess.Popen([worker, "video-frame-session", source, "--ext", "mp4"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    lines = Queue()

    def receive():
        for line in process.stdout:
            lines.put(line)
        lines.put(None)

    Thread(target=receive, daemon=True).start()
    return process, lines


def send(process, data):
    process.stdin.write(data)
    process.stdin.flush()


def reply(lines):
    line = lines.get(timeout=5)
    assert line and line.endswith(b"\n"), line
    return json.loads(line)


def command(position, output):
    return f"{position}\t0\t{output}\n".encode("utf-8")


def check(worker, root):
    source = root / "variable.mp4"
    # B frames/edit list, fractional timestamps, gaps, and multiple keyframes.
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=192x112:r=30000/1001:d=5",
                    "-vf", r"select=not(eq(mod(n\,7)\,3))", "-fps_mode", "vfr", "-pix_fmt", "yuv420p",
                    "-c:v", "libx264", "-bf", "2", "-g", "40", source], check=True)
    process, lines = start(worker, source)
    try:
        failed = {"status": "failed"}
        for malformed in (b"1\t0\t\xff\n", b"604800001\t0\tinvalid\n", b"x"*140000 + b"\n"):
            send(process, malformed)
            assert reply(lines) == failed
        # No handshake or cancel ack. Cancelling the first (cold) request must neither
        # publish its output nor contaminate the next request's identity.
        cancelled = root / "cancelled.jpg"
        send(process, command(2511, cancelled) + b"cancel\n")
        assert reply(lines) == {"status": "cancelled"} and not cancelled.exists()
        position = 2300
        for i, direction in enumerate(["+", "+", "-", "-", "=", 4900, "+", 4999, 0, "+", 103, 4010, "-"]):
            actual, baseline = root / f"帧 {i}.jpg", root / f"base{i}.jpg"
            send(process, b"cancel\n" + command(position, actual))  # late cancel of finished request
            result = reply(lines)
            one = subprocess.run([worker, "video-frame", source, baseline, "--ext", "mp4",
                                  "--position-ms", str(position)], check=True, capture_output=True, timeout=5)
            assert result == json.loads(one.stdout), (position, result, one.stdout)
            assert actual.read_bytes() == baseline.read_bytes(), position
            if direction == "+":
                position = result["nextPositionMs"]
            elif direction == "-":
                position = (result["frameTime100ns"] + 9999) // 10000 - 1
            elif direction != "=":
                position = direction
        send(process, command(100, actual))  # CREATE_NEW; must not overwrite or lose the decoder
        assert reply(lines) == failed and actual.read_bytes() == baseline.read_bytes()
        send(process, command(100, root / "recovered.jpg"))
        assert reply(lines)["format"] == "jpg"
        # Exercise the copy path without ever replacing the user's clipboard contents.
        if ctypes.windll.user32.OpenClipboard(None):
            try:
                send(process, command(100, root / "copy.jpg").replace(b"\t0\t", b"\t1\t", 1))
                assert reply(lines)["clipboardStatus"] == "busy"
            finally:
                ctypes.windll.user32.CloseClipboard()
        process.stdin.close()
        assert process.wait(timeout=2) == 0 and lines.get(timeout=2) is None
    finally:
        process.kill()
        process.wait()
    # A crashing host closes pipes without an explicit cancel. EOF must not wait for MF.
    process, _ = start(worker, source)
    try:
        send(process, command(2800, root / "abandoned.jpg"))
        process.stdin.close()
        assert process.wait(timeout=2) == 0
    finally:
        process.kill()
        process.wait()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="frame-session-") as work:
        check(Path(sys.argv[1]).resolve(), Path(work))
    print("Frame session: exact JPEG/timing, cancellation/recovery, strict protocol and EOF passed.")
