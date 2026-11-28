"""Repeatable Windows process/dispatch benchmark; no synthetic keyboard or pixel reads."""
import argparse
from collections import Counter, defaultdict
import json
import os
from pathlib import Path
import platform
import queue
import random
import statistics
import subprocess
import threading
import time

import psutil


HERE = Path(__file__).resolve().parent
TEST_ID = "dev.preview.benchmark"
APPS = ("Preview", "QuickLook", "Peek")
CORE = ("small.txt", "code.ts", "reading.md", "table.md", "small.png", "large.jpg", "large.png")
EDGE = ("log-8m.log", "log-32m.log", "oversize.jpg", "orientation.jpg", "video-4k.mp4", "document.pdf",
        "broken.png", "unsupported.bin")
POLL = 0.025


def command(program, args, cwd=None, lines=False):
    return subprocess.Popen([str(program), *map(str, args)], cwd=cwd,
                            stdin=subprocess.PIPE if lines else subprocess.DEVNULL,
                            stdout=subprocess.PIPE if lines else subprocess.DEVNULL,
                            stderr=None if lines else subprocess.DEVNULL,
                            text=lines, encoding="utf-8" if lines else None,
                            creationflags=subprocess.CREATE_NO_WINDOW)


def line(proc, text):
    proc.stdin.write(text + "\n")
    proc.stdin.flush()


class Metadata:
    def __init__(self, powershell):
        self.proc = command(powershell, ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                                        HERE / "Observe-ProcessTitle.ps1"], lines=True)
        if self.proc.stdout.readline().strip() != "ready":
            raise RuntimeError("Process metadata observer did not start")

    def titles(self, processes):
        if not processes:
            return {}
        line(self.proc, ",".join(map(str, processes)))
        value = json.loads(self.proc.stdout.readline())
        return {item["id"]: item["title"] for item in value}

    def close(self):
        self.proc.stdin.close()
        self.proc.wait(4)


class App:
    def __init__(self, name, exe, args):
        self.name, self.exe, self.args = name, exe, args
        self.started = []
        self.owned = {}
        self.driver = None
        self.messages = queue.Queue()
        self.replies = {}
        self.serial = 0
        if name == "Preview":
            self.driver = command(args.workspace / "PreviewBenchmark.exe", [exe, args.fixtures], lines=True)
            threading.Thread(target=self._messages, daemon=True).start()
            event = self.messages.get(timeout=8)
            if event.get("type") != "driver":
                raise RuntimeError("Isolated Preview benchmark host did not start")
        self.launcher_names = {
            "Preview": ("preview.exe", "preview.runner.exe", "previewmedia.exe"),
            "QuickLook": ("quicklook.exe",),
            "Peek": ("powertoys.peek.ui.exe",),
        }[name]

    def _messages(self):
        for value in self.driver.stdout:
            self.messages.put(json.loads(value))

    def drain(self):
        while not self.messages.empty():
            value = self.messages.get_nowait()
            if value.get("id", 0) > 0:
                self.replies[value["id"]] = value

    def track(self, p):
        try:
            self.owned.setdefault(p.pid, (p, p.create_time()))
        except psutil.Error:
            pass

    def launch(self, args):
        p = command(self.exe, args, self.exe.parent)
        self.started.append(p)
        try:
            self.track(psutil.Process(p.pid))
        except psutil.NoSuchProcess:
            pass

    def discover(self):
        self.drain()
        if self.name == "Preview":
            # Track the already-running host's child tree, not the host baseline.
            try:
                for p in psutil.Process(self.driver.pid).children(recursive=True):
                    self.track(p)
            except psutil.Error:
                pass
            # A launcher can have exited before a sample. Only rediscover this isolated folder.
            for p in psutil.process_iter(["name"]):
                try:
                    if p.info["name"] and p.info["name"].lower() in self.launcher_names and (
                            Path(p.exe()).parent == self.exe.parent):
                        self.track(p)
                except psutil.Error:
                    pass
        else:
            for p, stamp in list(self.owned.values()):
                try:
                    if p.is_running() and p.create_time() == stamp:
                        for child in p.children(recursive=True):
                            self.track(child)
                except psutil.Error:
                    pass

    def live(self):
        self.discover()
        return [p for p, stamp in self.owned.values() if p.is_running() and p.create_time() == stamp]

    def open(self, file):
        self.serial += 1
        if self.driver:
            line(self.driver, json.dumps({"id": self.serial, "file": str(file)}))
        else:
            self.launch([file])
        return self.serial

    def ready_idle(self):
        if self.name == "QuickLook":
            self.launch(["/autorun"])
            time.sleep(2.5)

    def close_naturally(self, file):
        if self.name == "QuickLook":
            self.launch([file])  # Official CLI toggles the current file.
        elif self.driver:
            line(self.driver, json.dumps({"id": -1, "action": "close"}))
        else:
            return False  # No documented CLI dismiss on this Peek build.
        return True

    def reset(self):
        try:
            if self.driver:
                line(self.driver, json.dumps({"id": -2, "action": "reset"}))
                deadline = time.perf_counter() + 5
                while True:
                    message = self.messages.get(timeout=max(0, deadline - time.perf_counter()))
                    if message.get("id") == -2:
                        if message.get("result") is not True:
                            raise RuntimeError("Isolated Preview benchmark host could not reset")
                        break
                self.replies.clear()
        finally:
            # Only stop processes spawned by this run, or under the isolated Preview package.
            for p in reversed(self.live()):
                try:
                    p.terminate()
                except psutil.Error:
                    pass
            psutil.wait_procs([p for p, _ in self.owned.values()], timeout=3)
            for proc in self.started:
                proc.poll()
            self.started.clear()
            self.owned.clear()

    def shutdown(self):
        try:
            self.reset()
        finally:
            if self.driver:
                self.driver.stdin.close()
                self.driver.wait(5)


class Meter:
    def __init__(self, app):
        self.app = app
        self.last = {}
        self.base = {}
        self.peak_private = 0
        self.peak_ws = 0
        self.samples = 0
        self.component_peaks = {}
        self.host_base = None
        self.host_peak = 0
        self.initial = self.sample()
        self.base = self.last.copy()

    def sample(self):
        app_pids, private, ws = [], 0, 0
        components = defaultdict(lambda: [0, 0])
        for p in self.app.live():
            try:
                with p.oneshot():
                    m, cpu, io = p.memory_info(), p.cpu_times(), p.io_counters()
                    name = p.name().lower()
                    if name in self.app.launcher_names:
                        app_pids.append(p.pid)
                private += m.private
                ws += m.wset
                components[name][0] += m.private
                components[name][1] += m.wset
                self.last[(p.pid, p.create_time())] = (cpu.user + cpu.system, io.read_bytes, io.write_bytes)
            except psutil.Error:
                pass
        self.peak_private = max(self.peak_private, private)
        self.peak_ws = max(self.peak_ws, ws)
        for name, values in components.items():
            previous = self.component_peaks.setdefault(name, [0, 0])
            self.component_peaks[name] = [max(a, b) for a, b in zip(previous, values)]
        if self.app.driver:
            try:
                host_private = psutil.Process(self.app.driver.pid).memory_info().private
                if self.host_base is None:
                    self.host_base = host_private
                self.host_peak = max(self.host_peak, host_private)
            except psutil.Error:
                pass
        self.samples += 1
        return app_pids, private, ws

    def result(self):
        delta = [0, 0, 0]
        for key, end in self.last.items():
            for i, start in enumerate(self.base.get(key, (0, 0, 0))):
                delta[i] += max(0, end[i] - start)
        return dict(peak_private_bytes=self.peak_private, peak_working_set_bytes=self.peak_ws,
                    sampled_cpu_ms=round(1000 * delta[0], 1), sampled_read_bytes=delta[1],
                    sampled_write_bytes=delta[2], samples=self.samples, idle_before_private_bytes=self.initial[1],
                    idle_before_working_set_bytes=self.initial[2],
                    component_peaks_bytes=self.component_peaks,
                    host_private_growth_bytes=(self.host_peak - self.host_base) if self.host_base is not None else None)


def observe(app, meter, metadata, file, t0, deadline, serial, hold):
    shown, status, stable, internal = None, "no-matching-title", None, None
    outcome, stage, reason, notice, recycled = None, None, None, None, None
    event = None
    finish = deadline_at = t0 + deadline
    while time.perf_counter() < finish:
        t1 = time.perf_counter()
        pids, private, ws = meter.sample()
        if not shown:
            # All three programs name their top-level window after the file.
            for title in metadata.titles(pids).values():
                if file.name.casefold() in title.casefold():
                    shown = time.perf_counter()
                    finish = max(shown + hold, deadline_at) if app.driver and not event else shown + hold
                    if not app.driver:
                        status = "title"
                    break
        app.drain()
        stable = (private, ws)
        reply = app.replies.pop(serial, None)
        if reply is not None:
            event = reply
            diagnostic = event.get("diagnostic") or {}
            outcome, stage, reason = (diagnostic.get(key) for key in ("outcome", "stage", "reason"))
            recycled = diagnostic.get("recycled")
            notice = event.get("notice")
            if event.get("result") == "dismissible" or outcome in ("ready", "degraded"):
                internal = event.get("elapsedMs")
            if notice or outcome in ("unsupported", "limit") or (
                    event.get("result") == "dismissible" and outcome in ("failed", "timeout")):
                status = "notice"
                notice = notice or dict(kind=outcome if outcome in ("unsupported", "limit") else "failed", code=reason)
                internal = event.get("elapsedMs")
            elif outcome:
                status = outcome
            elif event.get("result") == "dismissible":
                status = "ready"
            elif event.get("result") is True:
                status = "unconfirmed"
            else:
                status = "rejected"
                reason = "request-rejected" if not event.get("error") else "driver-error"
            if shown:
                finish = shown + hold
            elif event.get("result") is False or event.get("error") or status in ("cancelled", "blocked"):
                break
        time.sleep(max(0, POLL - (time.perf_counter() - t1)))
    if app.driver and event is None:
        status, stage, reason = "timeout", "observe", "no-driver-reply"
    result = meter.result()
    result.update(status=status, title_ms=round((shown - t0) * 1000, 1) if shown else None,
                  preview_internal_ready_ms=internal,
                  preview_outcome=outcome, preview_recycled=recycled, notice=notice,
                  failure_stage=stage if reason and status != "degraded" else None,
                  failure_reason=reason if status != "degraded" else None, degradation=reason if status == "degraded" else None,
                  end_private_bytes=stable[0] if stable else None,
                  end_working_set_bytes=stable[1] if stable else None)
    return result


def one(app, meta, file, args, lane, trial):
    meter = Meter(app)
    t0 = time.perf_counter()
    serial = app.open(file)
    result = observe(app, meter, meta, file, t0, args.timeout, serial, args.hold)
    if result["title_ms"] is not None and result["status"] in ("title", "ready", "degraded", "notice") and (
            lane != "cold" and app.close_naturally(file)):
        closed = time.perf_counter()
        deadline = closed + 2
        while time.perf_counter() < deadline:
            pids, private, ws = meter.sample()
            if not metadata_has(meta, pids, file):
                result["dismiss_title_ms"] = round((time.perf_counter() - closed) * 1000, 1)
                time.sleep(0.30)
                _, private, ws = meter.sample()
                result.update(after_dismiss_private_bytes=private, after_dismiss_working_set_bytes=ws)
                break
            time.sleep(POLL)
    return dict(app=app.name, lane=lane, fixture=file.name, trial=trial, **result)


def metadata_has(meta, pids, file):
    return any(file.name.casefold() in title.casefold() for title in meta.titles(pids).values())


def burst(app, meta, files, args, trial):
    meter = Meter(app)
    t_start = time.perf_counter()
    intermediate = set()
    for i, file in enumerate(files):
        sent = time.perf_counter()
        serial = app.open(file)
        if i == len(files) - 1:
            break
        while time.perf_counter() - sent < args.gap:
            pids, _, _ = meter.sample()
            if i not in intermediate and metadata_has(meta, pids, file):
                intermediate.add(i)
            time.sleep(POLL)
    result = observe(app, meter, meta, files[-1], sent, args.timeout, serial, args.hold)
    return dict(app=app.name, lane="burst", fixture=files[-1].name, trial=trial,
                request_count=len(files), intermediate_titles_before_next=len(intermediate),
                dispatch_span_ms=round((sent - t_start) * 1000, 1), **result)


def assert_empty(names):
    busy = [p.info["name"] for p in psutil.process_iter(["name"])
            if p.info["name"] and p.info["name"].lower() in names]
    if busy:
        raise RuntimeError(f"Close existing preview windows before running: {busy}")


def resident_snapshot(path):
    path = Path(path).resolve() if path else None
    if not path:
        return None
    rows = []
    for p in psutil.process_iter(["exe", "name"]):
        try:
            if p.info["name"].lower() == path.name.lower() and p.info["exe"] and Path(p.info["exe"]) == path:
                m = p.memory_info()
                rows.append(dict(private_bytes=m.private, working_set_bytes=m.wset))
        except (psutil.Error, AttributeError):
            pass
    return rows or None


def peek_idle(app, runner_id, trial):
    runner = psutil.Process(runner_id)
    expected = app.exe.parent.parent / "PowerToys.exe"
    if Path(runner.exe()) != expected:
        raise ValueError("The runner PID is not from the same installed PowerToys.")
    try:
        app.launch([runner_id])
        time.sleep(3)
        meter = Meter(app)
        samples = [meter.sample()[1:]]
        for _ in range(4):
            time.sleep(.30)
            samples.append(meter.sample()[1:])
        if not all(a and b for a, b in samples):
            raise RuntimeError("Peek's standby process did not remain running.")
        return dict(app=app.name, lane="runner-standby", trial=trial,
                    idle_private_bytes=int(statistics.median(a for a, _ in samples)),
                    idle_working_set_bytes=int(statistics.median(b for _, b in samples)),
                    **meter.result())
    finally:
        app.reset()


def printable(row):
    return {k: row[k] for k in ("app", "lane", "fixture", "trial", "status", "title_ms",
                                "notice", "failure_stage", "failure_reason") if row.get(k) is not None}


def inspect(app, meta, args, emit):
    files = [args.fixtures / name for name in args.inspect]
    if any(not file.is_file() for file in files):
        raise ValueError("All inspected fixtures must exist.")
    if len(files) > 1 and app.name != "Peek":
        raise ValueError("Only Peek's documented CLI takes multiple paths.")
    app.ready_idle()
    meter = Meter(app)
    started = time.perf_counter()
    if len(files) > 1:
        app.launch(files)
    else:
        app.open(files[0])
    previous, hidden_at, seen = None, None, []
    while time.perf_counter() - started < args.watch_seconds:
        pids, private, ws = meter.sample()
        titles = meta.titles(pids).values()
        names = [file.name for file in files if any(file.name.casefold() in t.casefold() for t in titles)]
        if names != previous:
            if names:
                seen.extend(names)
                hidden_at = None
            elif seen:
                hidden_at = time.perf_counter()
            emit(dict(type="observe", app=app.name, epoch_ms=round(time.time_ns()/1e6, 1),
                      elapsed_ms=round((time.perf_counter()-started)*1000, 1), matching_titles=names,
                      private_bytes=private, working_set_bytes=ws))
            previous = names
        if hidden_at and time.perf_counter() - hidden_at > 2:
            break
        time.sleep(POLL)
    _, private, ws = meter.sample()
    emit(dict(type="inspect-final", app=app.name, seen=seen, dismissed=bool(hidden_at),
              remaining_private_bytes=private, remaining_working_set_bytes=ws, **meter.result()))


def run(args):
    all_exes = {name: getattr(args, name.lower()) for name in APPS}
    actual = {name: all_exes[name] for name in args.apps}
    for name in ("Preview", "QuickLook"):
        if name in actual and args.workspace not in actual[name].parents:
            raise ValueError(f"{name} must be staged in the isolated benchmark workspace.")
    if "Preview" in actual:
        manifest = actual["Preview"].parent / "nsh" / "app.json"
        if json.loads(manifest.read_text(encoding="utf-8-sig"))["id"] != TEST_ID:
            raise ValueError("Use Prepare.ps1 to build the isolated Preview, not the installed copy.")
        if actual["Preview"].name.lower() != "preview.exe" or not (args.workspace / "PreviewBenchmark.exe").is_file():
            raise ValueError("Use the Preview launcher and benchmark host built by Prepare.ps1.")
    if "QuickLook" in actual and not (actual["QuickLook"].parent / "portable.lock").is_file():
        raise ValueError("Use the isolated portable QuickLook distribution.")
    if args.workspace not in args.fixtures.parents:
        raise ValueError("The fixture directory must be inside the benchmark workspace.")
    guarded = {p.name.lower() for name, p in actual.items() if name != "Preview"}
    if "Preview" in actual:
        guarded.update(("preview.runner.exe", "previewrequesthost.exe", "previewmedia.exe", "previewbenchmark.exe"))
    assert_empty(guarded)
    rng = random.Random(60317)
    fixtures = [args.fixtures / name for name in (args.inspect or args.files)]
    if args.inspect and len(actual) != 1:
        raise ValueError("Inspection requires exactly one app.")
    if args.peek_resident_runner and (set(actual) != {"Peek"} or args.inspect):
        raise ValueError("Standby sampling is a separate run: use --apps Peek only.")
    # Warm file cache, not the viewer. No OS cache flush or desktop reboot.
    for file in fixtures:
        file.read_bytes()
    headers = dict(type="inspect" if args.inspect else "run", benchmark="2.0",
                   time=time.strftime("%Y-%m-%dT%H:%M:%S%z"),
                   os=platform.version(), cpu=os.environ.get("PROCESSOR_IDENTIFIER"), memory=psutil.virtual_memory().total,
                   preview_commit=args.preview_commit,
                   quicklook_version=args.quicklook_version, peek_version=args.peek_version,
                   poll_ms=1000 * POLL, timeout_s=args.timeout, hold_s=args.hold, gap_s=args.gap,
                   trials=args.trials, preview_listener=resident_snapshot(args.preview_listener),
                   file_bytes={file.name: file.stat().st_size for file in fixtures})
    with args.output.open("x", encoding="utf-8") as output:
        def emit(row):
            output.write(json.dumps(row, ensure_ascii=True) + "\n")
            output.flush()
            print(json.dumps(printable(row) or row, ensure_ascii=True), flush=True)

        emit(headers)
        meta = Metadata(args.powershell)
        apps = {}
        try:
            for name, exe in actual.items():
                apps[name] = App(name, exe, args)
            if args.inspect:
                inspect(next(iter(apps.values())), meta, args, emit)
                return
            if args.peek_resident_runner:
                for n in range(1, args.trials + 1):
                    emit(peek_idle(apps["Peek"], args.peek_resident_runner, n))
                return
            for n in range(1, args.trials + 1):
                order = list(apps.values())
                rng.shuffle(order)
                if args.cold:
                    for app in order:
                        try:
                            for name in args.cold:
                                emit(one(app, meta, args.fixtures / name, args, "cold", n))
                                app.reset()
                        finally:
                            app.reset()
                shuffled = fixtures.copy()
                rng.shuffle(shuffled)
                for app in order:
                    try:
                        app.ready_idle()
                        initial = Meter(app).initial
                        emit(dict(app=app.name, lane="idle", trial=n, idle_private_bytes=initial[1],
                                  idle_working_set_bytes=initial[2]))
                        for file in shuffled:
                            emit(one(app, meta, file, args, "idle-open", n))
                            if app.name == "Peek":
                                app.reset()
                            # Don't silently reuse an unclosed viewer on the next trial.
                            elif app.name == "Preview" and app.live():
                                time.sleep(.18)
                                if app.live():
                                    app.reset()
                        if args.repeat and app.name != "Peek":
                            file = args.fixtures / "small.txt"
                            # Cycle 1 primes a repeat; cycles 2 and 3 have an
                            # identical file and a measured preceding dismissal.
                            for cycle in range(1, 4):
                                row = one(app, meta, file, args, "reopen", n)
                                if cycle > 1:
                                    emit(dict(row, cycle=cycle))
                                if "dismiss_title_ms" not in row:
                                    break
                        if args.burst and app.name != "Peek":
                            files = [args.fixtures / f"switch-{i}.jpg" for i in range(6)]
                            emit(burst(app, meta, files, args, n))
                    finally:
                        app.reset()
        finally:
            for app in apps.values():
                app.shutdown()
            meta.close()


def summary(path):
    groups = defaultdict(list)
    with path.open(encoding="utf-8") as stream:
        header = json.loads(next(stream))
        if header["type"] != "run":
            raise ValueError("Use the directly recorded inspect timeline for an interactive run.")
        for line_text in stream:
            row = json.loads(line_text)
            groups[row["lane"], row.get("fixture"), row["app"]].append(row)
    def median(rows, key):
        nums = [r[key] for r in rows if r.get(key) is not None]
        return round(statistics.median(nums), 1) if nums else None
    print(json.dumps(header, ensure_ascii=True))
    for (lane, fixture, app), rows in sorted(groups.items()):
        m = {"lane": lane, "fixture": fixture, "app": app, "n": len(rows)}
        m["title_n"] = sum(r.get("title_ms") is not None for r in rows)
        m["rejected_n"] = sum(r.get("status") == "rejected" for r in rows)
        m["recycle_n"] = sum(r.get("preview_recycled") is True for r in rows)
        m["outcomes"] = dict(Counter(r["status"] for r in rows if r.get("status") is not None))
        m["notices"] = dict(Counter(r["notice"]["kind"] for r in rows if r.get("notice")))
        m["failures"] = dict(Counter(f"{r.get('failure_stage') or 'unknown'}:{r['failure_reason']}"
                                     for r in rows if r.get("failure_reason")))
        m["title_median_ms"] = median(rows, "title_ms")
        titles = sorted(r["title_ms"] for r in rows if r.get("title_ms") is not None)
        m["title_max_ms"] = titles[-1] if titles else None
        if len(titles) >= 20:
            m["title_p95_ms"] = titles[(19 * len(titles) + 19) // 20 - 1]
        for key in ("idle_private_bytes", "idle_working_set_bytes", "peak_private_bytes", "peak_working_set_bytes",
                    "end_private_bytes", "end_working_set_bytes", "after_dismiss_working_set_bytes"):
            value = median(rows, key)
            if value is not None:
                m[key.replace("_bytes", "_mb")] = round(value / 1e6, 1)
        for key in ("dismiss_title_ms", "preview_internal_ready_ms", "sampled_cpu_ms", "sampled_read_bytes",
                    "sampled_write_bytes", "intermediate_titles_before_next"):
            value = median(rows, key)
            if value is not None:
                m[key] = value
        print(json.dumps(m, ensure_ascii=True))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    modes = cli.add_subparsers(dest="mode", required=True)
    measure = modes.add_parser("run")
    for flag in ("workspace", "fixtures", "preview", "quicklook", "peek", "output"):
        measure.add_argument("--" + flag, type=lambda s: Path(s).resolve(), required=True)
    for flag in ("preview-commit", "quicklook-version", "peek-version", "preview-listener"):
        measure.add_argument("--" + flag)
    measure.add_argument("--powershell", default="pwsh")
    measure.add_argument("--apps", nargs="+", choices=APPS, default=APPS)
    measure.add_argument("--files", nargs="+", choices=CORE + EDGE, default=CORE + EDGE)
    measure.add_argument("--cold", nargs="*", choices=CORE + EDGE, default=("small.txt", "large.png"))
    measure.add_argument("--trials", type=int, default=7)
    measure.add_argument("--timeout", type=float, default=4.5)
    measure.add_argument("--hold", type=float, default=.85)
    measure.add_argument("--gap", type=float, default=.30)
    measure.add_argument("--burst", action=argparse.BooleanOptionalAction, default=True)
    measure.add_argument("--repeat", action=argparse.BooleanOptionalAction, default=True)
    measure.add_argument("--inspect", nargs="+", help="Leave one app open for visual verification and record its title timeline.")
    measure.add_argument("--watch-seconds", type=float, default=60)
    measure.add_argument("--peek-resident-runner", type=int,
                         help="For Peek 0.97.2, launch only its standby UI with a verified PowerToys runner PID.")
    report = modes.add_parser("summary")
    report.add_argument("input", type=Path)
    config = cli.parse_args()
    if config.mode == "summary":
        summary(config.input)
    else:
        run(config)
