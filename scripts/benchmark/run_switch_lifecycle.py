"""Rapid mixed-format preview lifecycle regression; always uses an inactive Win32 desktop."""
import argparse
from collections import Counter
from contextlib import contextmanager, redirect_stderr, redirect_stdout
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import platform
from queue import Queue
import shutil
import subprocess
import sys
from threading import Thread
import time
import traceback

from PIL import Image
import psutil

from loading_desktop import on_private_desktop
from observe_windows import api, kernel
from run import private_desktop

HERE = Path(__file__).resolve().parent
FILES = (
    "large.png", "oversize.jpg", "document.pdf", "reading.md", "archive.zip",
    "audio.wav", "document.docx", "workbook.xlsx", "slides.pptx", "word97.doc",
    "data.json", "table.csv", "shape.svg", "data.xml", "settings.ini",
    "source.py", "animation.gif", "raster.bmp", "small.txt", "video-playback.mp4",
)
GAPS_MS = (55, 70, 65, 95, 105, 140, 80, 90, 110, 125, 60, 75, 85, 115, 130, 140, 65, 80, 120)
INFRASTRUCTURE = {"route.lease", "windows", "windows/v2", "windows/v2/sessions", "windows/v2/sessions/leases"}


def fixtures(source, dest):
    dest.mkdir()
    samples = {
        "data.json": '{"preview": true}', "table.csv": "key,value\npreview,true\n",
        "shape.svg": '<svg xmlns="http://www.w3.org/2000/svg" width="80" height="80"><rect width="80" height="80"/></svg>',
        "data.xml": "<preview>FlashPeek</preview>", "settings.ini": "[preview]\nenabled=true\n",
        "source.py": 'print("FlashPeek")\n',
    }
    for file in FILES:
        if file in samples:
            (dest / file).write_text(samples[file], encoding="utf-8")
        elif file == "animation.gif":
            frames = [Image.new("RGB", (640, 480), color) for color in ("red", "blue")]
            frames[0].save(dest / file, save_all=True, append_images=frames[1:], duration=90, loop=0)
        elif file == "raster.bmp":
            Image.new("RGB", (1200, 900), "green").save(dest / file)
        else:
            shutil.copyfile(source / file, dest / file)
    (dest / "anchor.txt").write_text("FlashPeek lifecycle starting view\n", encoding="utf-8")


class Accounting(c.Structure):
    _fields_ = [(name, c.c_longlong) for name in ("user", "system", "period_user", "period_system")] + [
        (name, w.DWORD) for name in ("faults", "total", "active", "terminated")]


class BasicLimits(c.Structure):
    _fields_ = [("proc_time", c.c_longlong), ("job_time", c.c_longlong), ("flags", w.DWORD),
                ("min_ws", c.c_size_t), ("max_ws", c.c_size_t), ("active", w.DWORD),
                ("affinity", c.c_size_t), ("priority", w.DWORD), ("scheduling", w.DWORD)]


class ExtendedLimits(c.Structure):
    _fields_ = [("basic", BasicLimits), ("io", c.c_ulonglong * 6), ("memory", c.c_size_t * 4)]


@contextmanager
def process_job():
    job = api(kernel, "CreateJobObjectW", w.HANDLE, c.c_void_p, w.LPCWSTR)(None, None)
    if not job:
        raise c.WinError(c.get_last_error())
    try:
        limits = ExtendedLimits()
        limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE; failure cleanup only
        if not api(kernel, "SetInformationJobObject", w.BOOL, w.HANDLE, c.c_int, c.c_void_p, w.DWORD)(
                job, 9, c.byref(limits), c.sizeof(limits)):
            raise c.WinError(c.get_last_error())
        yield job
    finally:
        kernel.CloseHandle(job)


def attach(job, pid):
    process = api(kernel, "OpenProcess", w.HANDLE, w.DWORD, w.BOOL, w.DWORD)(0x101, False, pid)
    if not process:
        raise c.WinError(c.get_last_error())
    try:
        if not api(kernel, "AssignProcessToJobObject", w.BOOL, w.HANDLE, w.HANDLE)(job, process):
            raise c.WinError(c.get_last_error())
    finally:
        kernel.CloseHandle(process)


def query(job, kind, data):
    if not api(kernel, "QueryInformationJobObject", w.BOOL, w.HANDLE, c.c_int, c.c_void_p, w.DWORD, c.c_void_p)(
            job, kind, c.byref(data), c.sizeof(data), None):
        raise c.WinError(c.get_last_error())
    return data


def checkpoint(job, requests, temp):
    # Job accounting retains even children that exit between samples.
    counts = query(job, 1, Accounting())
    private = working_set = 0
    processes = []
    if counts.active:
        class Pids(c.Structure):
            _fields_ = [("assigned", w.DWORD), ("listed", w.DWORD), ("pids", c.c_size_t * 128)]
        live = query(job, 3, Pids())
        for pid in live.pids[:live.listed]:
            try:
                p = psutil.Process(pid)
                memory = p.memory_info()
                processes.append({"pid": pid, "name": p.name()})
                private += memory.private
                working_set += memory.rss
            except psutil.NoSuchProcess:
                pass
    residue = sorted(path.relative_to(requests).as_posix() for path in requests.rglob("*")
                     if path.relative_to(requests).as_posix() not in INFRASTRUCTURE)
    residue.extend("TEMP/" + path.relative_to(temp).as_posix() for path in sorted(temp.rglob("*")))
    return dict(total_processes=counts.total, active_processes=counts.active, processes=processes,
                private_bytes=private, working_set_bytes=working_set, residue=residue)


def sleep_until(deadline):
    time.sleep(max(0, deadline - time.perf_counter()))


def stress(work, cold):
    package = work / "isolated" / "FlashPeek"
    app_id = json.loads((package / "nsh/app.json").read_text(encoding="utf-8-sig"))["id"]
    roaming, local, temp = (work / name for name in ("roaming", "local", "temp"))
    for path in (roaming, local, temp):
        path.mkdir()
    requests = roaming / "dev.flashpeek.windows" / "requests"
    env = dict(os.environ, FLASHPEEK_BENCH_ROAMING=str(roaming), FLASHPEEK_BENCH_LOCAL=str(local),
               TEMP=str(temp), TMP=str(temp), FLASHPEEK_WARM_STANDBY_MS="2500")
    env.pop("NSH_APP_DIR", None)
    queue = Queue()
    report = {
        "start": "cold" if cold else "warm", "windows": platform.platform(),
        "files": list(FILES), "file_bytes": {file: (work / "inputs" / file).stat().st_size for file in FILES},
        "gaps_ms": [], "steps": [], "checkpoints": {},
    }

    def read_replies():
        for line in host.stdout:
            queue.put(json.loads(line))
        queue.put({"type": "eof"})

    def send(**values):
        host.stdin.write(json.dumps(values) + "\n")
        host.stdin.flush()

    with private_desktop(package, app_id, isolated_storage=True):
        try:
            with process_job() as job, (work / "driver-stderr.log").open("w", encoding="utf-8") as err:
                host = subprocess.Popen(
                    [work / "driver/FlashPeekBenchmark.exe", package / "FlashPeek.exe", work / "inputs",
                     "--lifecycle", roaming], cwd=work, env=env, text=True, encoding="utf-8",
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=err,
                    creationflags=subprocess.CREATE_NO_WINDOW)
                try:
                    attach(job, host.pid)  # The driver blocks on its first command; no child can escape.
                    Thread(target=read_replies, daemon=True).start()
                    if queue.get(timeout=8) != {"type": "driver"}:
                        raise RuntimeError("Lifecycle driver did not start")
                    if not cold:
                        send(id=-1, file=str(work / "inputs/anchor.txt"))
                        report["anchor"] = queue.get(timeout=8)
                        if report["anchor"].get("result") != "dismissible":
                            raise RuntimeError("Starting preview was not ready")
                    previous = None
                    for index, file in enumerate(FILES):
                        now = time.perf_counter()
                        if previous is not None:
                            report["gaps_ms"].append(round(1000 * (now - previous), 2))
                        send(id=index, file=str(work / "inputs" / file))
                        if index < len(GAPS_MS):
                            sleep_until(now + GAPS_MS[index] / 1000)
                        previous = now
                    for index in range(len(FILES)):
                        row = queue.get(timeout=8)
                        report["steps"].append(row)
                        if row.get("id") != index or "lifecycle" not in row:
                            raise RuntimeError(f"Missing or unordered reply for {FILES[index]}: {row}")
                    report["before_close"] = checkpoint(job, requests, temp)
                    closing = time.perf_counter()
                    send(id=len(FILES), action="close")
                    report["checkpoints"]["0"] = checkpoint(job, requests, temp)
                    close = queue.get(timeout=5)
                    terminal = queue.get(timeout=5) if close.get("result") else None
                    report.update(close=close, terminal=terminal)
                    host.stdin.close()
                    for seconds in (1, 3, 15):
                        sleep_until(closing + seconds)
                        report["checkpoints"][str(seconds)] = checkpoint(job, requests, temp)
                    if host.poll() != 0:
                        raise RuntimeError("Lifecycle driver did not shut down normally")
                finally:
                    if not host.stdin.closed:
                        host.stdin.close()
        finally:
            (work / "lifecycle.json").write_text(json.dumps(report, indent=2), encoding="utf-8")

    outcomes = Counter(row["diagnostic"]["outcome"] for row in report["steps"])
    cancelled = [row["lifecycle"]["cancelledAfterMs"] for row in report["steps"]
                 if row["diagnostic"]["outcome"] == "cancelled"]
    workers = [worker for row in report["steps"] for worker in row["lifecycle"]["workers"]]
    stopped = [worker for worker in workers if worker["running"] and worker["obsolete"]]
    max_cancel = max((delay for delay in cancelled if delay is not None), default=0)
    print(f"Requests: {dict(outcomes)}; max cancellation {max_cancel:.1f} ms; "
          f"workers: {len(workers)} started, {len(stopped)} stopped on supersession")
    final = report["checkpoints"]["15"]
    last_media = (report["steps"][-1].get("content") or {}).get("media") or {}
    if (
        not all(50 <= gap <= 150 for gap in report["gaps_ms"])
        or outcomes["ready"] + outcomes["cancelled"] != len(FILES)
        or not cancelled or not all(delay is not None and 0 <= delay <= 250 for delay in cancelled)
        or not stopped or any(worker["running"] and not worker["obsolete"] for worker in workers)
        or any(worker["exitCode"] == 0 or worker["afterSupersededMs"] is None
               or not 0 <= worker["afterSupersededMs"] <= 150 for worker in stopped)
        or last_media.get("kind") != "video"
        or not any(p["name"].lower() == "flashpeek.runner.exe" for p in report["before_close"]["processes"])
        or not report["close"].get("result") or report["terminal"] != {"type": "terminal", "closed": True}
        or final["active_processes"] or final["residue"]
    ):
        raise RuntimeError(f"Lifecycle regression failed; inspect {work / 'lifecycle.json'}")
    print(f"Job: {final['total_processes']} processes, 0 active at 15 s; 0 artifacts; {work / 'lifecycle.json'}")


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--private-child":
        work = Path(sys.argv[2])
        with (work / "result.log").open("w", encoding="utf-8") as log, redirect_stdout(log), redirect_stderr(log):
            try:
                stress(work, cold=sys.argv[3] == "cold")
                return 0
            except Exception:
                traceback.print_exc()
                return 1
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("package-dir", "fixture-dir", "workspace"):
        parser.add_argument("--" + arg, type=Path, required=True)
    parser.add_argument("--cold", action="store_true", help="start without a priming text preview")
    args = parser.parse_args()
    work = args.workspace.resolve()
    work.mkdir()
    fixtures(args.fixture_dir.resolve(), work / "inputs")
    subprocess.run(["pwsh", "-NoProfile", "-File", HERE / "Prepare.ps1", "-DriverOnly",
                    "-Workspace", work / "driver"], check=True)
    subprocess.run(["pwsh", "-NoProfile", "-File", HERE / "Prepare-Isolated.ps1", "-IsolateStorage",
                    "-PackageDir", args.package_dir.resolve(), "-Workspace", work], check=True)
    result = on_private_desktop([sys.executable, __file__, "--private-child", work,
                                 "cold" if args.cold else "warm"], work)
    print((work / "result.log").read_text(encoding="utf-8"), end="")
    return result


if __name__ == "__main__":
    raise SystemExit(main())
