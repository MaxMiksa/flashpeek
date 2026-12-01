"""FlashPeek Windows production-package performance benchmark."""
import argparse
from collections import Counter, defaultdict
from contextlib import ExitStack, contextmanager
import json
import os
from pathlib import Path
import platform
import queue
import random
import re
import statistics
import subprocess
import threading
import time
import winreg

import PIL
import psutil
from observe_windows import AudioPeak, client_painted, processes, session, set_dpi, video_color, viewer_window


HERE = Path(__file__).resolve().parent
CORE = ("small.txt", "code.ts", "reading.md", "table.md", "small.png", "large.jpg", "large.png",
        "log-8m.log", "log-32m.log", "oversize.jpg", "orientation.jpg", "video-4k.mp4",
        "document.pdf", "broken.png", "unsupported.bin")
NEW = ("document.docx", "workbook.xlsx", "slides.pptx", "archive.zip", "folder-overview",
       "video-4k-poster.mp4", "word97.doc")
PLAYBACK = ("audio.wav", "video-playback.mp4", "playback-uhd.mp4")
COLD = ("small.txt", "large.png")
NAMES = {"flashpeek.exe", "flashpeek.runner.exe", "flashpeekmedia.exe", "flashpeekrequesthost.exe",
         "flashpeekhotkey.exe", "flashpeekupdater.exe", "flashpeekbenchmark.exe"}
CONSOLES = {"conhost.exe", "openconsole.exe"}
TRAY = "flashpeekhotkey.exe"
POLL = 0.025
WARM_REOPEN_S = .75
WARM_WINDOW_S = 2.5


def command(program, args=(), lines=False):
    return subprocess.Popen([str(program), *map(str, args)], cwd=Path(program).parent if Path(program).is_absolute() else None,
                            stdin=subprocess.PIPE if lines else subprocess.DEVNULL,
                            stdout=subprocess.PIPE if lines else subprocess.DEVNULL,
                            text=lines, encoding="utf-8" if lines else None,
                            creationflags=subprocess.CREATE_NO_WINDOW)


def send(proc, value):
    proc.stdin.write(value + "\n")
    proc.stdin.flush()


@contextmanager
def pipe(program, args):
    proc = command(program, args, lines=True)
    try:
        yield proc
    finally:
        proc.stdin.close()
        try:
            proc.wait(5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(3)


class Metadata:
    def __init__(self, proc):
        self.proc = proc
        if proc.stdout.readline().strip() != "ready":
            raise RuntimeError("Process metadata observer did not start")

    def titles(self, pids):
        if pids:
            send(self.proc, ",".join(map(str, pids)))
            return [row["title"] for row in json.loads(self.proc.stdout.readline())]
        return []


class FlashPeek:
    def __init__(self, exe, driver, initial, observer_pid, whole_tree=False):
        self.exe = exe
        self.hotkey = exe.with_name("FlashPeekHotkey.exe")
        self.driver = driver
        # Windows may keep an exited parent's PID in live process metadata, and
        # may then reuse that PID. Never walk from a stale PID into old processes.
        self.preexisting = {pid for pid, _, _ in initial}
        self.console_base = {pid for pid, _, name in initial if name in CONSOLES}
        self.started_at = psutil.Process(driver.pid).create_time()
        self.console_seen = set()
        self.console_parents = {}
        self.harness_pids = {driver.pid: "flashpeekbenchmark.exe", observer_pid: "title-observer"}
        self.harness_consoles = {}
        self.whole_tree = whole_tree
        self.session = session(os.getpid())
        self.serial = 0
        self.queue = queue.Queue()
        self.replies = {}
        self.owned = {}
        self.ancestry = {}
        self.tray = None
        self.forced = 0
        threading.Thread(target=self.read, daemon=True).start()
        if self.queue.get(timeout=8).get("type") != "driver":
            raise RuntimeError("FlashPeek benchmark host did not start")

    def read(self):
        for line in self.driver.stdout:
            self.queue.put(json.loads(line))

    def drain(self):
        while not self.queue.empty():
            value = self.queue.get_nowait()
            self.replies[value["id"]] = value

    def issue(self, **fields):
        self.serial += 1
        send(self.driver, json.dumps(dict(id=self.serial, **fields)))
        return self.serial

    def reply(self, request, timeout=5):
        self.drain()
        deadline = time.perf_counter() + timeout
        while request not in self.replies:
            value = self.queue.get(timeout=max(0, deadline - time.perf_counter()))
            self.replies[value["id"]] = value
        return self.replies.pop(request)

    def discover(self):
        self.drain()
        snapshot = list(processes())
        alive = {pid: (parent, name) for pid, parent, name in snapshot}
        # Standard package uses its real singleton. Preflight excludes other FlashPeek
        # viewers, and path verification keeps unrelated processes out of cleanup.
        existing = {pid: (p, name) for pid, (p, name) in self.owned.items()
                    if p.is_running() and alive.get(pid, (None, None))[1] == name}
        for pid, _, name in snapshot:
            if name not in NAMES or name == "flashpeekbenchmark.exe" or pid in existing:
                continue
            try:
                p = psutil.Process(pid)
                if p.create_time() >= self.started_at and Path(p.exe()).parent == self.exe.parent:
                    existing[pid] = (p, name)
            except psutil.Error:
                pass
        for pid, parent, name in snapshot:
            if name not in CONSOLES or pid in self.preexisting or pid in existing:
                continue
            if parent in self.harness_pids:
                self.harness_consoles.setdefault(pid, (name, self.harness_pids[parent]))
                continue
            parent_proc = (existing.get(parent) or self.owned.get(parent) or (None,))[0]
            if parent_proc is None:
                continue
            try:
                p = psutil.Process(pid)
                if p.create_time() >= parent_proc.create_time():
                    existing[pid] = (p, name)
                    owner = (existing.get(parent) or self.owned[parent])[1]
                    self.console_parents.setdefault((pid, p.create_time()), (name, owner))
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                pass
        if self.whole_tree:
            # Retain the identity of observed parents after exit. Newly seen
            # descendants must still match the parent PID's creation interval.
            self.ancestry.update(existing)
            changed = True
            while changed:
                changed = False
                for pid, parent, name in snapshot:
                    if pid in existing or pid in self.preexisting or parent not in self.ancestry:
                        continue
                    origin, parent_name = self.ancestry[parent]
                    if parent_name == TRAY:
                        continue
                    try:
                        child = psutil.Process(pid)
                        if child.create_time() < origin.create_time():
                            continue
                        if parent in alive and not origin.is_running():
                            continue  # Parent PID was reused.
                        existing[pid] = self.ancestry[pid] = (child, name)
                        changed = True
                    except psutil.Error:
                        pass
        self.owned = existing
        new_console = Counter(name for pid, _, name in snapshot
                              if name in CONSOLES and pid not in self.console_base and pid not in self.harness_consoles
                              and session(pid) == self.session)
        self.console_seen.update(pid for pid, _, name in snapshot
                                 if name in CONSOLES and pid not in self.console_base and pid not in self.harness_consoles
                                 and session(pid) == self.session)
        return [(p, name) for p, name in existing.values() if p.is_running()], new_console

    def start_tray(self):
        self.tray = command(self.hotkey)

    def stop_tray(self):
        if self.tray is not None:
            try:
                if self.tray.poll() is None:
                    stop = command(self.hotkey, ["--stop"])
                    if stop.wait(6) != 0:
                        raise RuntimeError("Test tray did not respond to --stop")
                    self.tray.wait(3)
            finally:
                if self.tray.poll() is None:
                    self.tray.kill()
                    self.tray.wait(3)
                    self.forced += 1
                self.tray = None

    def reset(self):
        try:
            if self.reply(self.issue(action="reset")).get("result") is not True:
                raise RuntimeError("Benchmark host could not reset")
        finally:
            limit = time.perf_counter() + .45
            while True:
                live, _ = self.discover()
                remains = [(p, name) for p, name in live if name != TRAY]
                if not remains or time.perf_counter() >= limit:
                    break
                time.sleep(POLL)
            for p, name in remains:
                if name in CONSOLES:
                    continue  # The OS owns console hosts; only stop the test program.
                try:
                    p.terminate()
                    self.forced += 1
                except psutil.NoSuchProcess:
                    pass
            limit = time.perf_counter() + 3
            while any(p.is_running() for p, _ in remains) and time.perf_counter() < limit:
                time.sleep(POLL)
            remains = [p for p, name in remains if p.is_running() and name not in CONSOLES]
            if remains:
                raise RuntimeError(f"Benchmark processes still alive: {[p.pid for p in remains]}")
            self.replies.clear()
            self.owned = {pid: item for pid, item in self.owned.items() if item[0].is_running()}


@contextmanager
def original_tray():
    busy = []
    resident = []
    for pid, _, name in processes():
        if name in NAMES:
            if name != TRAY:
                busy.append((pid, name))
            else:
                resident.append(psutil.Process(pid))
    if busy or len(resident) > 1:
        raise RuntimeError(f"Close existing FlashPeek windows before benchmarking: {busy}")
    original = Path(resident[0].exe()) if resident else None
    if original and session(resident[0].pid) != session(os.getpid()):
        raise RuntimeError("Existing tray is not in the benchmark desktop session")
    stopped = False
    try:
        if original:
            stop = command(original, ["--stop"])
            if stop.wait(6) != 0:
                raise RuntimeError("Could not safely stop the existing FlashPeek tray")
            resident[0].wait(3)
            stopped = True
        yield
    finally:
        if stopped:
            restored = command(original)
            time.sleep(.30)
            if restored.poll() is not None or command(original, ["--status"]).wait(3) != 0:
                raise RuntimeError("Could not restore the original FlashPeek tray")


@contextmanager
def private_desktop(package, app_id, *, isolated_storage=False):
    """Opt-in companion package. Never signal the production listener."""
    import ctypes as c
    from ctypes import wintypes as w
    from observe_windows import api, user
    if not re.fullmatch(r"dev\.flashpeek\.windows\.bench-[a-f0-9]{32}", app_id):
        raise RuntimeError("Expected a unique isolated package")
    if package.parent.name != "isolated" or (not isolated_storage and
            any(name == "flashpeekbenchmark.exe" for _, _, name in processes())):
        raise RuntimeError("Expected isolated workspace and no other benchmark")
    if isolated_storage and (package / "FlashPeekHotkey.exe").exists():
        raise RuntimeError("A storage-isolated lifecycle run must not carry a listener")
    current = api(user, "GetThreadDesktop", w.HANDLE, w.DWORD)(c.windll.kernel32.GetCurrentThreadId())
    front = api(user, "OpenInputDesktop", w.HANDLE, w.DWORD, w.BOOL, w.DWORD)(0, False, 1)
    name_of = api(user, "GetUserObjectInformationW", w.BOOL, w.HANDLE, c.c_int, w.LPVOID, w.DWORD, c.POINTER(w.DWORD))
    def name(h):
        buf = c.create_unicode_buffer(512)
        if not h or not name_of(h, 2, buf, c.sizeof(buf), c.byref(w.DWORD())):
            raise RuntimeError("Cannot verify private desktop")
        return buf.value
    try:
        if name(current).casefold() == name(front).casefold():
            raise RuntimeError("Do not run a second listener on the input desktop")
    finally:
        if front:
            api(user, "CloseDesktop", w.BOOL, w.HANDLE)(front)
    # NSH registers this unique ProgID when a window starts.
    prog = app_id + ".1"
    base = "Software\\Classes\\"
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, base + prog):
            raise RuntimeError("Benchmark ProgID already exists")
    except FileNotFoundError:
        pass
    try:
        yield
    finally:
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, base + ".previewreq\\OpenWithProgids", 0, winreg.KEY_SET_VALUE) as key:
                winreg.DeleteValue(key, prog)
        except FileNotFoundError:
            pass
        for part in ("\\shell\\open\\command", "\\shell\\open", "\\shell", "\\DefaultIcon", ""):
            try:
                winreg.DeleteKey(winreg.HKEY_CURRENT_USER, base + prog + part)
            except FileNotFoundError:
                pass


class Meter:
    def __init__(self, app, tray=False, attribute_private=False):
        self.app, self.tray = app, tray
        self.last = {}
        self.peak_private = self.peak_ws = self.samples = 0
        self.attribute_private = attribute_private
        self.private_peak_sample = None
        self.components = {}
        self.counts = Counter()
        self.console = Counter()
        self.console_pids = set(app.console_seen)
        self.host_base = None
        self.host_peak = 0
        self.sample_times = []
        self.initial = self.sample()
        self.base = self.last.copy()

    def sample(self):
        self.sample_times.append(time.perf_counter())
        pids, private, ws = [], 0, 0
        components = defaultdict(lambda: [0, 0])
        counts = Counter()
        live, new_console = self.app.discover()
        self.active_pids = []
        self.unreadable_pids = []
        for name in CONSOLES:
            self.console[name] = max(self.console[name], new_console[name])
        for p, name in live:
            if name == TRAY and not self.tray:
                continue
            self.active_pids.append(p.pid)
            counts[name] += 1
            if name == "flashpeek.runner.exe":
                pids.append(p.pid)
            try:
                with p.oneshot():
                    m, cpu, io = p.memory_info(), p.cpu_times(), p.io_counters()
                private += m.private
                ws += m.wset
                components[name][0] += m.private
                components[name][1] += m.wset
                self.last[p.pid] = (cpu.user + cpu.system, io.read_bytes, io.write_bytes)
            except psutil.Error:
                self.unreadable_pids.append(p.pid)
        if self.attribute_private and private > self.peak_private:
            # The counters above already exist for this sample; no extra
            # process queries, sleeps or diagnostic capture after the fact.
            self.private_peak_sample = dict(sample=self.samples + 1,
                since_first_sample_ms=round(1000 * (self.sample_times[-1] - self.sample_times[0]), 1),
                component_private_bytes={name: v[0] for name, v in components.items()},
                component_processes=dict(counts), unreadable_pids=self.unreadable_pids.copy())
        self.peak_private = max(self.peak_private, private)
        self.peak_ws = max(self.peak_ws, ws)
        for name, values in components.items():
            previous = self.components.setdefault(name, [0, 0])
            self.components[name] = [max(a, b) for a, b in zip(previous, values)]
        for name in counts.keys() | CONSOLES:
            self.counts[name] = max(self.counts[name], counts[name])
        host = psutil.Process(self.app.driver.pid).memory_info().private
        if self.host_base is None:
            self.host_base = host
        self.host_peak = max(self.host_peak, host)
        self.samples += 1
        return pids, private, ws

    def result(self):
        delta = [0, 0, 0]
        for key, end in self.last.items():
            for i, start in enumerate(self.base.get(key, (0, 0, 0))):
                delta[i] += max(0, end[i] - start)
        intervals = [round((b - a) * 1000, 1) for a, b in zip(self.sample_times, self.sample_times[1:])]
        return dict(peak_private_bytes=self.peak_private, peak_working_set_bytes=self.peak_ws,
                    sampled_cpu_ms=round(1000 * delta[0], 1), sampled_read_bytes=delta[1],
                    sampled_write_bytes=delta[2], samples=self.samples,
                    poll_actual_median_ms=statistics.median(intervals) if intervals else None,
                    poll_actual_max_ms=max(intervals, default=None),
                    idle_before_private_bytes=self.initial[1], idle_before_working_set_bytes=self.initial[2],
                    component_peaks_bytes=self.components, component_peak_processes=dict(self.counts),
                    new_same_session_console_peak=dict(self.console),
                    new_same_session_console_pids=sorted(self.app.console_seen - self.console_pids),
                    host_private_growth_bytes=self.host_peak - self.host_base,
                    **({"private_peak_sample": self.private_peak_sample} if self.attribute_private else {}))


def pause(tick):
    time.sleep(max(0, POLL - (time.perf_counter() - tick)))


def has_title(meta, pids, file, direct=False):
    if direct:
        return viewer_window(pids, file.name) is not None
    return any(file.name.casefold() in title.casefold() for title in meta.titles(pids))


def outcome(reply):
    diagnostic = (reply or {}).get("diagnostic", {})
    status = diagnostic.get("outcome", "timeout")
    notice = (reply or {}).get("notice")
    content = (reply or {}).get("content")
    why = diagnostic.get("reason") if reply else "no-driver-reply"
    degradation = None
    if notice:
        status = "notice"
    elif status == "ready" and content:
        if content.get("poster"):
            degradation = "video-poster"
        elif content.get("truncated"):
            degradation = "paged-head" if content.get("textPaging") else "truncated"
        elif (content.get("imageWidth", 0) < content.get("width", 0) and
              content.get("imageWidth", 0) > 0):
            degradation = "downscaled"
        if degradation:
            status = "degraded"
    return dict(status=status, preview_outcome=diagnostic.get("outcome"), content=content,
                preview_internal_ready_ms=round(reply["elapsedMs"], 3) if reply and reply.get("elapsedMs") is not None
                and status in ("ready", "degraded", "notice") else None,
                preview_recycled=diagnostic.get("recycled"), notice=notice,
                failure_stage=(diagnostic.get("stage") if reply else "observe") if why else None,
                failure_reason=why, degradation=degradation)


def observe(app, meter, meta, file, start, args, request, direct_title=False):
    shown, reply, pixels, runner = None, None, None, None
    capture_ms = visible_title_ms = None
    finish = start + args.timeout
    stable = (None, None)
    while (tick := time.perf_counter()) < finish:
        pids, *stable = meter.sample()
        if pids and runner is None:
            runner = time.perf_counter()
        if shown is None and has_title(meta, pids, file, direct_title):
            shown = time.perf_counter()
        if args.pixels and pixels is None and pids:
            window = viewer_window(pids, file.name)
            if window:
                before = time.perf_counter()
                if visible_title_ms is None:
                    visible_title_ms = round((before-start)*1000, 1)
                expected = ((76, 99, 213) if file.name.startswith("video-4k") else
                            (16, 165, 138) if file.name == "switch-5.jpg" else None)
                custom = getattr(args, "pixel_probes", {}).get(file.name)
                painted = custom(window) if custom else client_painted(window, expected)
                if painted:
                    pixels = time.perf_counter()
                    capture_ms = round((pixels-before)*1000,1)
        if reply is None:
            reply = app.replies.pop(request, None)
        if reply is not None and shown is not None:
            finish = max(shown + args.hold, tick)
        elif reply is not None and (reply.get("error") or (reply.get("diagnostic") or {}).get("outcome") in
                                     ("cancelled", "blocked", "rejected", "timeout")):
            break
        pause(tick)
    return dict(title_ms=round((shown - start) * 1000, 1) if shown else None,
                client_pixels_ms=round((pixels-start)*1000, 1) if pixels else None,
                visible_title_ms=visible_title_ms,
                pixel_capture_ms=capture_ms,
                first_runner_sample_ms=round((runner-start)*1000, 1) if runner else None,
                launch_at_ms=(reply or {}).get("launchAt"), staged_at_ms=(reply or {}).get("stagedAt"),
                preparing_parallel=(reply or {}).get("parallel"),
                frontend_trace=(reply or {}).get("frontendTrace"),
                end_private_bytes=stable[0], end_working_set_bytes=stable[1], **outcome(reply))


def playback(app, meter, file, content, audio):
    is_audio = file.name == "audio.wav"
    kind = "audio" if is_audio else "video"
    if (content or {}).get("media", {}).get("kind") != kind:
        return dict(playback_status="player-not-staged", playback_ms=None)
    pids, _, _ = meter.sample()
    window = viewer_window(pids, file.name) if not is_audio else None
    rgb_before, pixel_error = video_color(window, pids) if not is_audio else (None, None)
    peak_before = None
    evidence = []
    pixel_errors = Counter([pixel_error] if pixel_error else [])
    red_seen = bool(rgb_before and rgb_before[0] > 180 and rgb_before[2] < 70)
    try:
        if is_audio and audio is not None:
            peak_before = audio.peak(set(pids))
    except OSError as e:
        return dict(playback_status="observer-error", playback_error=str(e), playback_ms=None)
    start = time.perf_counter()
    request = app.issue(action="play")
    detected = None
    peak = 0.0
    finish = start + 2.5
    try:
        while (tick := time.perf_counter()) < finish:
            pids, _, _ = meter.sample()
            if is_audio and audio is not None:
                value = audio.peak(set(pids))
                peak = max(peak, value)
                positive = peak_before < .001 and value > .002
            elif not is_audio:
                rgb, error = video_color(window, pids)
                if error:
                    pixel_errors[error] += 1
                if rgb and (not evidence or rgb != evidence[-1]["rgb"]):
                    evidence.append(dict(ms=round((time.perf_counter() - start) * 1000, 1), rgb=rgb))
                red_seen |= bool(rgb and rgb[0] > 180 and rgb[2] < 70)
                positive = bool(red_seen and rgb and rgb[2] > 180 and rgb[0] < 70)
            else:
                positive = False
            if detected is None and positive:
                detected = time.perf_counter()
                finish = detected + .85
            pause(tick)
    except OSError as e:
        return dict(playback_status="observer-error", playback_error=str(e), playback_ms=None)
    accepted = app.reply(request).get("result") is True
    return dict(playback_status="verified" if detected and accepted else "unverified",
                playback_ms=round((detected - start) * 1000, 1) if detected and accepted else None,
                playback_command_accepted=accepted, pixel_before_rgb=rgb_before, pixel_changes=evidence,
                pixel_errors=dict(pixel_errors),
                audio_peak_before=peak_before, audio_peak_after=round(peak, 6) if is_audio else None)


def observe_close(app, meta, file, observed, reopen_after=None, check_expiry=False, direct_title=False):
    start = time.perf_counter()
    request = app.issue(action="close")
    meter = Meter(app)
    hidden = None
    recovered = None
    checkpoints = {}
    pids = []
    checkpoints_at = (.30, 2.0, WARM_WINDOW_S, 3.0) if check_expiry else (.30, 2.0)
    runner_exit = None
    while (tick := time.perf_counter()) < start + (4.5 if check_expiry else 3.5):
        pids, private, ws = meter.sample()
        if hidden is None and not has_title(meta, pids, file, direct_title):
            hidden = time.perf_counter()
        if hidden is not None:
            if private == ws == 0 and recovered is None:
                recovered = time.perf_counter()
            if not pids and runner_exit is None:
                runner_exit = time.perf_counter()
            for after in checkpoints_at:
                if tick >= hidden + after and after not in checkpoints:
                    checkpoints[after] = dict(private_bytes=private, working_set_bytes=ws,
                                              runner_pids=pids, sampled_after_ms=round((tick - hidden) * 1000, 1))
            if reopen_after is not None and tick >= hidden + reopen_after:
                break
            if check_expiry and 3.0 in checkpoints:
                break
            if reopen_after is None and not check_expiry and .30 in checkpoints and private == ws == 0:
                break
        if hidden is not None and reopen_after is not None:
            time.sleep(max(0, min(POLL - (time.perf_counter() - tick),
                                  hidden + reopen_after - time.perf_counter())))
        else:
            pause(tick)
    result = app.reply(request).get("result") is True
    after = checkpoints.get(.30, {})
    row = dict(dismiss_accepted=result,
                dismiss_title_ms=round((hidden - start) * 1000, 1) if observed and hidden and result else None,
                dismiss_resources_ms=round((recovered - start) * 1000, 1) if recovered and result else None,
                after_dismiss_private_bytes=after.get("private_bytes") if result else None,
                after_dismiss_working_set_bytes=after.get("working_set_bytes") if result else None,
                after_dismiss_2s={k: checkpoints[2.0][k] for k in ("private_bytes", "working_set_bytes")}
                if result and 2.0 in checkpoints else None,
                dismiss_component_peak_processes=dict(meter.counts),
                dismiss_new_same_session_console_peak=dict(meter.console))
    if check_expiry:
        row.update(warm_checkpoints={str(t): point for t, point in checkpoints.items()} if result else {},
                   runner_exit_after_hide_ms=round((runner_exit - hidden) * 1000, 1)
                   if observed and result and hidden is not None and runner_exit is not None else None)
    return row, hidden if observed and result else None, pids


def dismiss(app, meta, file, observed):
    return observe_close(app, meta, file, observed)[0]


def measure(app, meta, file, args, lane, trial, audio):
    meter = Meter(app, attribute_private=(app.whole_tree and file.name == "video-4k.mp4"))
    start = time.perf_counter()
    request = app.issue(file=str(file))
    row = observe(app, meter, meta, file, start, args, request)
    if lane == "playback":
        row.update(playback(app, meter, file, row["content"], audio))
    row.update(meter.result())
    if row["status"] in ("ready", "degraded", "notice"):
        row.update(dismiss(app, meta, file, row["title_ms"] is not None))
    return dict(app="FlashPeek", lane=lane, fixture=file.name, trial=trial, **row)


def warm_reopen(app, meta, file, args, trial):
    first_meter = Meter(app)
    first_start = time.perf_counter()
    initial = observe(app, first_meter, meta, file, first_start, args, app.issue(file=str(file)), direct_title=True)
    first_pids, _, _ = first_meter.sample()
    row = dict(app="FlashPeek", lane="warm-reopen", fixture=file.name, trial=trial,
               initial_title_ms=initial["title_ms"], initial_status=initial["status"],
               initial_runner_pids=first_pids, initial_measurement=first_meter.result(),
               title_observer="visible-enumwindows")
    if initial["status"] not in ("ready", "degraded"):
        return dict(row, status="initial-open-failed", title_ms=None)
    close, hidden, warm_pids = observe_close(app, meta, file, initial["title_ms"] is not None,
                                             reopen_after=WARM_REOPEN_S, direct_title=True)
    row.update(initial_close=close, pre_reopen_runner_pids=warm_pids)
    if hidden is None:
        return dict(row, status="initial-hide-unverified", title_ms=None)
    meter = Meter(app)
    start = time.perf_counter()
    request = app.issue(file=str(file))
    row["reopen_after_hide_ms"] = round((start - hidden) * 1000, 1)
    row.update(observe(app, meter, meta, file, start, args, request, direct_title=True))
    reopened_pids, _, _ = meter.sample()
    row.update(meter.result(), reopened_runner_pids=reopened_pids,
               reused_runner=bool(set(first_pids) & set(warm_pids) & set(reopened_pids)))
    if row["status"] in ("ready", "degraded"):
        row.update(observe_close(app, meta, file, row["title_ms"] is not None, direct_title=True)[0])
    return row


def warm_expiry(app, meta, file, args, trial):
    meter = Meter(app)
    start = time.perf_counter()
    row = observe(app, meter, meta, file, start, args, app.issue(file=str(file)), direct_title=True)
    row.update(meter.result(), title_observer="visible-enumwindows")
    if row["status"] in ("ready", "degraded"):
        row.update(observe_close(app, meta, file, row["title_ms"] is not None,
                                 check_expiry=True, direct_title=True)[0])
    return dict(app="FlashPeek", lane="warm-expiry", fixture=file.name, trial=trial, **row)


def burst(app, meta, files, args, trial):
    meter = Meter(app)
    first = time.perf_counter()
    requests = []
    intermediate = set()
    for i, file in enumerate(files):
        start = time.perf_counter()
        request = app.issue(file=str(file))
        requests.append((request, round((start - first) * 1000, 1)))
        if i == len(files) - 1:
            break
        stop = start + args.gap
        while (tick := time.perf_counter()) < stop:
            pids, _, _ = meter.sample()
            if i not in intermediate and has_title(meta, pids, file):
                intermediate.add(i)
            time.sleep(min(max(0, stop - time.perf_counter()), max(0, POLL - (time.perf_counter() - tick))))
    row = observe(app, meter, meta, files[-1], start, args, request)
    app.drain()
    steps = [dict(fixture=file.name, sent_ms=sent, title_before_next=i in intermediate if i < len(files)-1
                  else row["title_ms"] is not None,
                  **(outcome(app.replies.pop(key, None)) if i < len(files)-1 else
                     {k: row[k] for k in ("status", "preview_outcome", "preview_internal_ready_ms", "preview_recycled")}))
             for i, (file, (key, sent)) in enumerate(zip(files, requests))]
    row.update(meter.result())
    if row["status"] in ("ready", "degraded", "notice"):
        row.update(dismiss(app, meta, files[-1], row["title_ms"] is not None))
    return dict(app="FlashPeek", lane="burst", fixture=files[-1].name, trial=trial,
                request_count=len(files), intermediate_titles_before_next=len(intermediate),
                steps=steps, dispatch_span_ms=requests[-1][1], **row)


def idle(app, args, trial):
    meter = Meter(app, tray=True)
    app.start_tray()
    start = time.perf_counter()
    while (tick := time.perf_counter()) < start + 2.5:
        meter.sample()
        pause(tick)
    samples = [meter.sample()[1:]]
    for _ in range(4):
        time.sleep(.30)
        samples.append(meter.sample()[1:])
    if app.tray.poll() is not None or not all(a and b for a, b in samples):
        raise RuntimeError("FlashPeekHotkey.exe did not stay resident")
    if command(app.hotkey, ["--status"]).wait(3) != 0:
        raise RuntimeError("FlashPeekHotkey.exe did not report ready")
    return dict(app="FlashPeek", lane="idle", trial=trial, idle_samples_bytes=samples,
                idle_private_bytes=int(statistics.median(a for a, _ in samples)),
                idle_working_set_bytes=int(statistics.median(b for _, b in samples)), **meter.result())


def windows_info():
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Windows NT\CurrentVersion") as key:
        return {name: winreg.QueryValueEx(key, name)[0] for name in ("DisplayVersion", "CurrentBuild", "UBR")}


def printable(row):
    return {key: row[key] for key in ("app", "lane", "fixture", "trial", "status", "title_ms",
            "preview_internal_ready_ms", "playback_status", "playback_ms", "failure_reason", "notice")
            if row.get(key) is not None} or row


def run(args):
    if args.preview.name != "FlashPeek.exe" or not args.preview.is_file():
        raise ValueError("Use FlashPeek.exe from the latest unmodified portable package")
    manifest = json.loads(args.preview.with_name("nsh").joinpath("app.json").read_text(encoding="utf-8-sig"))
    if not manifest["id"].startswith("dev.flashpeek.windows") or not args.preview.with_name("FlashPeekHotkey.exe").is_file():
        raise ValueError("The benchmark requires the normal FlashPeek release and its tray executable")
    driver = args.workspace / "FlashPeekBenchmark.exe"
    root = args.workspace / "fixtures"
    files = [root / name for name in args.files]
    cold = [root / name for name in args.cold]
    play = [root / name for name in args.playback]
    burst_files = [root / f"switch-{i}.jpg" for i in range(6)] if args.burst else []
    for file in {*files, *cold, *play, *burst_files}:
        if file.is_dir():
            for child in file.rglob("*"):
                if child.is_file():
                    child.read_bytes()
        else:
            file.read_bytes()  # Warm file cache, not the viewer.
    rng = random.Random(60317)
    set_dpi(-4)
    desktop = private_desktop(args.preview.parent, manifest["id"]) if args.isolated else original_tray()
    with desktop, args.output.open("x", encoding="utf-8") as output, ExitStack() as stack:
        def emit(row):
            output.write(json.dumps(row, ensure_ascii=True) + "\n")
            output.flush()
            print(json.dumps(printable(row), ensure_ascii=True), flush=True)

        initial = list(processes())
        meta = Metadata(stack.enter_context(pipe(args.powershell, ["-NoProfile", "-File", HERE / "Observe-ProcessTitle.ps1"])))
        audio = None
        audio_error = None
        if any(f.name == "audio.wav" for f in play):
            try:
                audio = stack.enter_context(AudioPeak())
            except OSError as e:
                audio_error = str(e)
        app = FlashPeek(args.preview, stack.enter_context(pipe(driver, [args.preview, root])), initial, meta.proc.pid)
        emit(dict(type="run", benchmark="3.2", isolated_desktop=args.isolated, pixel_observer=args.pixels, time=time.strftime("%Y-%m-%dT%H:%M:%S%z"),
                  os=platform.version(), windows=windows_info(), cpu=os.environ.get("PROCESSOR_IDENTIFIER"),
                  memory=psutil.virtual_memory().total, preview_commit=args.preview_commit,
                  preview_version=manifest["version"], app_id=manifest["id"],
                  working_tree_build=args.working_tree_build, listener_binary=app.hotkey.name,
                  launcher_built_at=time.strftime("%Y-%m-%dT%H:%M:%S%z", time.localtime(args.preview.stat().st_mtime)),
                  python=platform.python_version(), pillow=PIL.__version__, psutil=psutil.__version__,
                  poll_ms=POLL * 1000, timeout_s=args.timeout, hold_s=args.hold, gap_s=args.gap, trials=args.trials,
                  warm_reopen_target_s=WARM_REOPEN_S if args.warm else None,
                  warm_window_s=WARM_WINDOW_S if args.warm else None,
                  warm_standby_env=os.environ.get("FLASHPEEK_WARM_STANDBY_MS"),
                  audio_observer_error=audio_error, file_bytes={f.name: f.stat().st_size for f in
                  sorted(set(files + cold + play + burst_files)) if f.is_file()}))
        try:
            for trial in range(1, args.trials + 1):
                for file in cold:
                    emit(measure(app, meta, file, args, "cold", trial, audio))
                    app.reset()
                try:
                    emit(idle(app, args, trial))
                    order = files.copy()
                    rng.shuffle(order)
                    for file in order:
                        emit(measure(app, meta, file, args, "idle-open", trial, audio))
                        app.reset()
                    for file in play:
                        emit(measure(app, meta, file, args, "playback", trial, audio))
                        app.reset()
                    if args.repeat:
                        for cycle in range(1, 4):
                            row = measure(app, meta, root / "small.txt", args, "reopen", trial, audio)
                            if cycle > 1:
                                emit(dict(row, cycle=cycle))
                            if row.get("dismiss_title_ms") is None or row.get("after_dismiss_working_set_bytes") != 0:
                                app.reset()
                    if args.burst:
                        emit(burst(app, meta, burst_files, args, trial))
                        app.reset()
                    if args.warm:
                        emit(warm_reopen(app, meta, root / "small.txt", args, trial))
                        app.reset()
                        emit(warm_expiry(app, meta, root / "small.txt", args, trial))
                        app.reset()
                finally:
                    app.stop_tray()
        finally:
            app.reset()
            live, consoles = app.discover()
            parent_counts = Counter(f"{name} <- {parent}" for name, parent in app.console_parents.values())
            emit(dict(type="cleanup", forced_terminations=app.forced, preview_processes_left=[p.pid for p, _ in live],
                      attributed_console_parent_counts=dict(parent_counts),
                      excluded_harness_console_counts=dict(Counter(f"{name} <- {parent}"
                          for name, parent in app.harness_consoles.values())),
                      last_new_same_session_console_counts=dict(consoles),
                      sampled_new_same_session_console_pids=sorted(app.console_seen)))
            if live:
                raise RuntimeError("Test FlashPeek processes remain")


def median(rows, key, divisor=1):
    nums = [r[key] for r in rows if r.get(key) is not None]
    return round(statistics.median(nums) / divisor, 1) if nums else None


def summarize(rows):
    return dict(n=len(rows), title_n=sum(r.get("title_ms") is not None for r in rows),
                statuses=dict(Counter(r["status"] for r in rows if r.get("status"))),
                play_verified=sum(r.get("playback_status") == "verified" for r in rows),
                recovered_n=sum(r.get("after_dismiss_private_bytes") == r.get("after_dismiss_working_set_bytes") == 0 for r in rows),
                title_max_ms=max((r["title_ms"] for r in rows if r.get("title_ms") is not None), default=None),
                **{key.replace("_bytes", "_mb"): median(rows, key, 1e6 if key.endswith("_bytes") else 1)
                   for key in ("title_ms", "client_pixels_ms", "launch_at_ms", "staged_at_ms", "preview_internal_ready_ms", "playback_ms", "dismiss_title_ms",
                               "dismiss_resources_ms", "peak_private_bytes", "peak_working_set_bytes",
                               "idle_private_bytes", "idle_working_set_bytes", "after_dismiss_private_bytes",
                               "after_dismiss_working_set_bytes", "sampled_cpu_ms", "intermediate_titles_before_next")})


def summary(path):
    groups = defaultdict(list)
    with path.open(encoding="utf-8") as stream:
        print(next(stream).strip())
        for line in stream:
            row = json.loads(line)
            if row.get("lane"):
                groups[row["lane"], row.get("fixture"), row["app"]].append(row)
            else:
                print(json.dumps(row))
    for (lane, fixture, app), rows in sorted(groups.items()):
        print(json.dumps(dict(lane=lane, fixture=fixture, app=app, **summarize(rows))))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    modes = cli.add_subparsers(dest="mode", required=True)
    measure_cli = modes.add_parser("run")
    for flag in ("workspace", "preview", "output"):
        measure_cli.add_argument("--" + flag, type=lambda s: Path(s).resolve(), required=True)
    measure_cli.add_argument("--preview-commit")
    measure_cli.add_argument("--isolated", action="store_true", help="Prepare-Isolated.ps1 companion on a private desktop")
    measure_cli.add_argument("--pixels", action=argparse.BooleanOptionalAction, default=False,
                             help="Capture client content; omit in historical title/memory comparison runs")
    measure_cli.add_argument("--working-tree-build", action="store_true")
    measure_cli.add_argument("--powershell", default="pwsh")
    measure_cli.add_argument("--files", nargs="*", choices=CORE + NEW, default=CORE + NEW)
    measure_cli.add_argument("--cold", nargs="*", choices=CORE, default=COLD)
    measure_cli.add_argument("--playback", nargs="*", choices=PLAYBACK, default=PLAYBACK)
    measure_cli.add_argument("--trials", type=int, default=5)
    measure_cli.add_argument("--timeout", type=float, default=4.5)
    measure_cli.add_argument("--hold", type=float, default=.85)
    measure_cli.add_argument("--gap", type=float, default=.30)
    measure_cli.add_argument("--burst", action=argparse.BooleanOptionalAction, default=True)
    measure_cli.add_argument("--repeat", action=argparse.BooleanOptionalAction, default=True)
    measure_cli.add_argument("--warm", action=argparse.BooleanOptionalAction, default=True)
    report = modes.add_parser("summary")
    report.add_argument("input", type=Path)
    config = cli.parse_args()
    if config.mode == "summary":
        summary(config.input)
    else:
        if config.trials < 1 or min(config.timeout, config.hold, config.gap) <= 0:
            cli.error("Use positive trials, timeout, hold and gap.")
        run(config)
