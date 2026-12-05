"""Windows playback smoke/benchmark. Run with Python, FFmpeg, pywinauto and installed NSH 0.7.2."""
import argparse
import ctypes as c
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time
from uuid import uuid4

from observe_windows import client_probe, set_dpi, visible_preview_window

REPO = Path(__file__).resolve().parents[2]
SIZE = (640, 360)
DURATION = 10
PHASES = (
    ((238, 24, 25), (22, 212, 38), (24, 56, 238), (242, 225, 24)),
    ((22, 212, 38), (24, 56, 238), (242, 225, 24), (238, 24, 25)),
    ((24, 56, 238), (242, 225, 24), (238, 24, 25), (22, 212, 38)),
    ((238, 24, 25), (22, 212, 38), (242, 225, 24), (24, 56, 238)),
)
POSTER = ((207, 35, 175),) * 4
SAMPLE_S = .020


def ffmpeg(*args):
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", *map(str, args)], check=True, timeout=30)


def color(rgb):
    return "0x%02x%02x%02x" % rgb


def fixtures(root):
    plain, turned = root / "landscape.mp4", root / "rotate-90.mp4"
    boxes = []
    for palette, condition in zip(PHASES, ("gte(t,0)", "gte(t,0.36)", "between(t,4.76,5.24)", "gte(t,5.28)")):
        for i, rgb in enumerate(palette):
            boxes.append(f"drawbox=x={i % 2 * 320}:y={i // 2 * 180}:w=320:h=180:"
                         f"color={color(rgb)}:t=fill:enable='{condition}'")
    ffmpeg("-f", "lavfi", "-i", "color=size=640x360:rate=25", "-t", DURATION,
           "-vf", ",".join(boxes), "-c:v", "libx264", "-pix_fmt", "yuv420p",
           "-g", 25, "-movflags", "+faststart", plain)
    # Stream-copy: the encoded pixels stay landscape; only the display matrix changes.
    ffmpeg("-display_rotation", 90, "-i", plain, "-c", "copy", turned)
    for clip, (w, h) in ((plain, SIZE), (turned, SIZE[::-1])):
        ffmpeg("-f", "lavfi", "-i", f"color={color(POSTER[0])}:size={w}x{h}",
               "-frames:v", 1, clip.with_suffix(".jpg"))
    return plain, turned


def configure(nsh, root, app_dir=REPO / "app"):
    source, bundle, data = root / "src", root / "nsh", root / "data"
    shutil.copytree(app_dir, source, ignore=shutil.ignore_patterns(".nsh"))
    manifest = json.loads((source / "nsh.json").read_text(encoding="utf-8"))
    manifest.update(id="dev.flashpeek.windows.playback-" + uuid4().hex, dataDir=str(data), fileTypes=[])
    # No shell association, installed preferences, updater, or existing singleton.
    # Keep the app's scoped loopback media rule in the temporary source and bundle.
    manifest.pop("icon", None)
    manifest["capabilities"]["fs"] = {"read": ["${dataDir}/requests"], "write": ["${dataDir}/requests"]}
    payload = json.dumps(manifest)
    (source / "nsh.json").write_text(payload, encoding="utf-8")
    (data / "requests").mkdir(parents=True)
    subprocess.run([nsh, "build", "--release", "-o", bundle], cwd=source, check=True, timeout=60)
    (bundle / "app.json").write_text(payload, encoding="utf-8")
    installed = nsh.parents[1] / "runtime" / "windows" / "nsh-windows-app.exe"
    runner = root / "FlashPeek.PlaybackTest.exe"
    shutil.copyfile(installed, runner)
    return runner, data, bundle


def wait_for(probe, description, seconds=5, interval=SAMPLE_S):
    until = time.perf_counter() + seconds
    while time.perf_counter() < until:
        if result := probe():
            return result, time.perf_counter()
        time.sleep(interval)
    raise TimeoutError(description)


def stage(data, clip, width, height):
    folder = data / "requests" / str(uuid4())
    folder.mkdir()
    shutil.copyfile(clip, folder / "media.mp4")
    shutil.copyfile(clip.with_suffix(".jpg"), folder / "media-cover.jpg")
    request = folder / "request.previewreq"
    request.write_text(json.dumps(dict(name=clip.name, size=clip.stat().st_size, ext="mp4", videoFrame=True, media=dict(
        kind="video", asset="media.mp4", durationMs=DURATION * 1000, width=width, height=height, cover=True))),
        encoding="utf-8")
    return request


def frame_mailbox(folder, worker, requests):
    """Serve the paused-seek command with the real MF worker, only in the test session."""
    command = folder / "video-frame.json"
    if not command.is_file():
        return
    request = json.loads(command.read_text(encoding="utf-8"))
    command.unlink()
    # This harness requests only one frame per session. Never service clipboard requests.
    if (set(request) != {"revision", "positionMs"} or request["positionMs"] != 5000
            or type(request["revision"]) is not int or request["revision"] < 1 or requests):
        raise RuntimeError(f"unexpected paused-seek command: {request}")
    asset = f"video-frame-{uuid4().hex}.jpg"
    start = time.perf_counter()
    decoded = subprocess.run([worker, "video-frame", folder / "media.mp4", folder / asset,
                              "--ext", "mp4", "--position-ms", str(request["positionMs"])],
                             cwd=folder, capture_output=True, text=True, timeout=2,
                             creationflags=subprocess.CREATE_NO_WINDOW)
    if decoded.returncode != 0 or not (folder / asset).is_file():
        raise RuntimeError(f"frame worker failed ({decoded.returncode}): {decoded.stdout} {decoded.stderr}")
    frame = json.loads(decoded.stdout)
    keys = ("width", "height", "imageWidth", "imageHeight", "frameTime100ns", "nextPositionMs")
    reply = {k: frame[k] for k in keys if k in frame}
    reply.update(request, status="ok", asset=asset)
    temporary = folder / "video-frame-result.tmp"
    temporary.write_text(json.dumps(reply), encoding="utf-8")
    temporary.replace(folder / "video-frame-result.json")
    requests.append(dict(**request, frame_time_100ns=reply["frameTime100ns"],
                         dimensions=[reply["imageWidth"], reply["imageHeight"]],
                         worker_and_reply_ms=ms(start, time.perf_counter())))


def matching(pixel, rgb):
    return pixel != 0xffffffff and all(abs(((pixel >> (8*i)) & 255) - channel) <= 38
                                       for i, channel in enumerate(rgb))


def quadrants(window, patterns):
    def inspect(w, h, pixel):
        # Stay inside the common central area even if an upright video
        # is incorrectly presented landscape (or vice versa).
        dy = min(w, h) // 12
        for mid_y in (int(h * f) for f in (.43, .39, .47)):
            observed = [pixel(w // 2 + x * dy, mid_y + y * dy)
                        for x, y in ((-1, -1), (1, -1), (-1, 1), (1, 1))]
            for label, rgb in patterns.items():
                if all(matching(p, target) for p, target in zip(observed, rgb)):
                    return label
        return None
    return client_probe(window, inspect)


def ms(start, end):
    return round(1000 * (end - start), 1)


def trial(runner, data, bundle, clip, rotated, seek_first, worker):
    from pywinauto import Desktop

    request = stage(data, clip, *(SIZE[::-1] if rotated else SIZE))
    token = str(uuid4().int % 900_000_000 + 100_000_000)
    env = {**os.environ, "NSH_APP_DIR": str(bundle), "FLASHPEEK_LAUNCH": token,
           "FLASHPEEK_RESIDENT": "prewarm", "FLASHPEEK_WARM_STANDBY_MS": "2500", "FLASHPEEK_FOCUS_RELAY": "0"}
    flags = subprocess.CREATE_NO_WINDOW
    with (request.parent / "runner.log").open("wb") as log:
        viewer = subprocess.Popen([runner], cwd=runner.parent, env=env, stdout=log, stderr=log, creationflags=flags)
        try:
            (data / "requests" / ("runner-" + token)).write_text(str(viewer.pid), encoding="ascii")
            wait_for(lambda: (data / "requests" / f"resident-{viewer.pid}").is_file(),
                     "isolated runner did not prewarm")
            start = time.perf_counter()
            subprocess.run([runner, request], cwd=runner.parent, env=env, check=True, timeout=6,
                           stdout=log, stderr=log, creationflags=flags)
            window, _ = wait_for(lambda: visible_preview_window({viewer.pid}), "no candidate window")
            _, poster_at = wait_for(lambda: quadrants(window, {"poster": POSTER}), "no poster pixels")
            if not (request.parent / "presented").is_file():
                wait_for(lambda: (request.parent / "presented").is_file(), "no candidate presented marker")
            app = Desktop(backend="uia").window(handle=window)

            def button(label):
                return app.child_window(title=label, control_type="Button").wrapper_object()

            def time_label():
                texts = [control.window_text() for control in app.descendants(control_type="Text")]
                return next((int(m[1]) for text in texts if (m := re.fullmatch(r"0:(\d\d)(?:\.\d{3})? / 0:10", text))), None)

            def patterns(*phases):
                # The display matrix is CCW: source TR/BR/TL/BL -> output TL/TR/BL/BR.
                orders = {"unrotated": (0, 1, 2, 3)}
                if rotated:
                    orders.update(ccw=(1, 3, 0, 2), cw=(2, 0, 3, 1))
                return {(phase, direction): tuple(PHASES[phase][i] for i in order)
                        for direction, order in orders.items() for phase in phases}

            outcome = dict(clip=clip.name, mode="seek-first" if seek_first else "play-first",
                           warm_request_to_poster_pixels_ms=ms(start, poster_at))
            paused_target = False
            if seek_first:
                requests = outcome["frame_mailbox"] = []

                def paused_pixels():
                    frame_mailbox(request.parent, worker, requests)
                    return quadrants(window, patterns(2))

                seek = button("+5 s")
                start = time.perf_counter()
                seek.invoke()
                try:
                    (_, direction), sought_at = wait_for(paused_pixels, "first paused target frame", seconds=2.5)
                except subprocess.TimeoutExpired as error:
                    raise RuntimeError("frame worker timed out") from error
                except TimeoutError:
                    outcome.update(seek_to_paused_target_pixels_ms=None, paused_ui_time_seconds=time_label(),
                                   paused_rendered_phase=quadrants(window, {"poster": POSTER, **patterns(0, 1, 2)}))
                else:
                    paused_target = True
                    time.sleep(.1)
                    if paused_pixels() != (2, direction):
                        raise RuntimeError("target frame did not stay visible while paused")
                    outcome.update(seek_to_paused_target_pixels_ms=ms(start, sought_at), observed_orientation=direction)
                if not button("Play").is_enabled() or time_label() != 5:
                    raise RuntimeError("First seek did not stay paused at 0:05")

            play = button("Play")
            start = time.perf_counter()
            play.invoke()
            if seek_first and not paused_target:
                (_, direction), frame_at = wait_for(lambda: quadrants(window, patterns(2)),
                                                   "first seek target unavailable even after resume", seconds=.35,
                                                   interval=.008)
                outcome.update(resume_to_seek_target_pixels_ms=ms(start, frame_at), observed_orientation=direction)
            if seek_first:
                (_, direction), frame_at = wait_for(lambda: quadrants(window, patterns(3)),
                                                   "native playback did not advance past the paused target",
                                                   seconds=1.5, interval=.015)
                if direction != outcome["observed_orientation"]:
                    raise RuntimeError("Native resume and paused frame differ in orientation")
                outcome["resume_to_post_target_native_pixels_ms"] = ms(start, frame_at)
            else:
                (first_phase, _), frame_at = wait_for(lambda: quadrants(window, patterns(0, 1)),
                                                     "no known playback pixels")
                if first_phase != 0:
                    raise RuntimeError("first frame phase missed; cannot measure the phase change")
                (_, direction), motion_at = wait_for(lambda: quadrants(window, patterns(1)),
                                                   "playback did not reach its moving color change")
                outcome.update(play_to_first_video_pixels_ms=ms(start, frame_at),
                               play_to_video_phase_change_ms=ms(start, motion_at), observed_orientation=direction)

            initial = 5 if seek_first else 0
            observations = []
            for position in (initial + 1, initial + 2):
                actual, at = wait_for(lambda: n if (n := time_label()) is not None and n >= position else None,
                                      f"candidate time did not progress to {position} s", interval=.035)
                observations.append({"seconds": actual, "play_elapsed_ms": ms(start, at)})
            if observations[0]["seconds"] >= observations[1]["seconds"]:
                raise RuntimeError(f"did not observe two advancing times: {observations}")
            button("Pause").invoke()
            if not button("Play").is_enabled():
                raise RuntimeError("Pause did not restore the Play control")
            outcome["transport_time_updates"] = observations
            return outcome
        finally:
            if viewer.poll() is None:
                viewer.terminate()
            viewer.wait(5)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--runs", type=int, default=3, help="repetitions per orientation and action")
    p.add_argument("--worker", type=Path, required=True, help="built FlashPeekMedia.exe for the test mailbox")
    p.add_argument("--app-dir", type=Path, default=REPO / "app", help="candidate sources or a baseline snapshot")
    p.add_argument("--require-frame-mailbox", action="store_true", help="require a mailbox reply for every paused seek")
    args = p.parse_args()
    if args.runs < 1:
        p.error("--runs must be positive")
    if not args.worker.is_file() or not (args.app_dir / "nsh.json").is_file():
        p.error("expected a worker executable and an NSH app source directory")
    worker = args.worker.resolve()
    if not (command := shutil.which("nsh")):
        p.error("installed nsh must be on PATH")
    nsh = Path(command).resolve(strict=True)
    version = subprocess.check_output([nsh, "--version"], text=True, timeout=10).strip()
    if "0.7.2" not in version:
        p.error(f"expected the candidate's NSH 0.7.2, got {version}")
    print(version, flush=True)
    print(json.dumps(dict(app_dir=str(args.app_dir.resolve()), frame_worker=str(worker))), flush=True)
    set_dpi(c.c_void_p(-4))
    rotation_ok = True
    paused_seek_ok = True
    mailbox_ok = True
    with tempfile.TemporaryDirectory(prefix="flashpeek-windows-playback-") as temp:
        root = Path(temp)
        runner, data, bundle = configure(nsh, root, args.app_dir)
        clips = fixtures(root)
        for repeat in range(1, args.runs + 1):
            for rotated, clip in enumerate(clips):
                for seek_first in (False, True):
                    result = trial(runner, data, bundle, clip, bool(rotated), seek_first, worker)
                    rotation_ok &= result["observed_orientation"] == ("ccw" if rotated else "unrotated")
                    paused_seek_ok &= not seek_first or result["seek_to_paused_target_pixels_ms"] is not None
                    mailbox_ok &= not seek_first or not args.require_frame_mailbox or bool(result["frame_mailbox"])
                    print(json.dumps(dict(trial=repeat, **result)), flush=True)
    if not rotation_ok or not paused_seek_ok or not mailbox_ok:
        raise SystemExit(f"Playback verified; rotation match={rotation_ok}, paused first-seek frame={paused_seek_ok}, "
                         f"required mailbox reply={mailbox_ok}.")


if __name__ == "__main__":
    main()
