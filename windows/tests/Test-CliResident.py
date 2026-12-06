"""Integration test for the resident and standalone CLI brokers (no real tray or desktop input)."""
import argparse
import ctypes as ct
from ctypes import wintypes as wt
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

import psutil


k = ct.WinDLL("kernel32", use_last_error=True)


def api(name, result, *args):
    fn = getattr(k, name)
    fn.restype, fn.argtypes = result, args
    return fn


handle = wt.HANDLE
pointer = ct.c_void_p
mapping = api("CreateFileMappingW", handle, handle, pointer, wt.DWORD, wt.DWORD, wt.DWORD, wt.LPCWSTR)
map_view = api("MapViewOfFile", pointer, handle, wt.DWORD, wt.DWORD, wt.DWORD, ct.c_size_t)
unmap = api("UnmapViewOfFile", wt.BOOL, pointer)
create_event = api("CreateEventW", handle, pointer, wt.BOOL, wt.BOOL, wt.LPCWSTR)
set_event = api("SetEvent", wt.BOOL, handle)
close = api("CloseHandle", wt.BOOL, handle)
current = api("GetCurrentProcess", handle)
duplicate = api("DuplicateHandle", wt.BOOL, handle, handle, handle, ct.POINTER(handle), wt.DWORD, wt.BOOL, wt.DWORD)

PROBE = r"""
using System;
using System.IO;
using System.Diagnostics;
using System.Threading;
internal static class Probe {
    static int Main(string[] args) {
        if (args.Length != 1) return 2;
        var folder = Path.GetDirectoryName(args[0]);
        File.WriteAllText(Path.Combine(folder, "isolated"), Process.GetCurrentProcess().Id.ToString());
        File.WriteAllText(Path.Combine(folder, "ready"), "");
        var receipt = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "session");
        File.WriteAllText(receipt + ".tmp", folder);
        File.Move(receipt + ".tmp", receipt);
        var timer = Stopwatch.StartNew();
        string finish = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, Path.GetFileName(folder) + ".close");
        while (!File.Exists(finish) && timer.ElapsedMilliseconds < 15000)
            Thread.Sleep(10);
        File.WriteAllText(Path.Combine(folder, "closed"), "");
        return 0;
    }
}
"""


def until(condition, message):
    end = time.monotonic() + 8
    while time.monotonic() < end:
        if condition():
            return
        time.sleep(0.01)
    raise AssertionError(message)


def spawn_listener(package, cwd, env):
    shared = mapping(handle(-1), None, 4, 0, 56, None)
    wake, stop = create_event(None, False, False, None), create_event(None, False, False, None)
    owner = handle()
    assert duplicate(current(), current(), current(), ct.byref(owner), 0x100000, True, 0)
    view = map_view(shared, 2, 0, 0, 56)
    assert view and wake and stop
    ct.c_int.from_address(view + 48).value = 1  # Shared.Resident
    assert unmap(view)
    handles = [shared, wake, stop, owner.value]
    for value in handles:
        os.set_handle_inheritable(value, True)
    info = subprocess.STARTUPINFO(lpAttributeList={"handle_list": handles})
    try:
        return subprocess.Popen([str(package / "FlashPeekRequestHost.exe"), *map(str, handles)],
                                cwd=cwd, env=env, startupinfo=info), stop
    finally:
        for value in handles:
            if value != stop:
                close(value)


def hosts(package):
    owned = set()
    for process in psutil.process_iter(["name", "exe"]):
        try:
            if process.info["name"].casefold() == "flashpeekrequesthost.exe":
                exe = process.info["exe"]
                if exe and Path(exe).parent == package:
                    owned.add(process.pid)
        except (psutil.NoSuchProcess, psutil.AccessDenied):
            pass
    return owned


def run(binary_dir):
    with tempfile.TemporaryDirectory(prefix="flashpeek-cli-resident-") as tmp:
        root = Path(tmp)
        hot, cold, caller = [root / name for name in ("Hot 测试", "Cold 测试", "caller")]
        for directory in (hot, cold, caller):
            directory.mkdir()
        source = root / "Probe.cs"
        source.write_text(PROBE, encoding="utf8")
        compiler = Path(os.environ["WINDIR"]) / "Microsoft.NET/Framework64/v4.0.30319/csc.exe"
        subprocess.run([str(compiler), "/nologo", "/target:winexe",
                        "/out:" + str(hot / "FlashPeek.Runner.exe"), str(source)], check=True)
        shutil.copy2(hot / "FlashPeek.Runner.exe", cold)
        for directory in (hot, cold):
            for name in ("FlashPeek.exe", "FlashPeekRequestHost.exe"):
                shutil.copy2(binary_dir / name, directory)
        env = {key: value for key, value in os.environ.items()
               if key not in {"FLASHPEEK_WARM_STANDBY_MS", "NSH_APP_DIR", "FLASHPEEK_NESTED"}}
        target = "-文本 2 KiB.txt"
        (caller / target).write_text("x" * 2048, encoding="utf8")
        (caller / "second.txt").write_text("second", encoding="utf8")
        listener, stop = spawn_listener(hot, root, env)

        def cli(package, *args):
            return subprocess.Popen([str(package / "FlashPeek.exe"), *args], cwd=caller, env=env,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE)

        def output(package, args, code):
            with cli(package, *args) as command:
                out, err = command.communicate(timeout=5)
                assert command.returncode == code, (args, command.returncode, out, err)
                return out, err

        try:
            # Wait for CLR startup / first listener admission; no preview is staged.
            time.sleep(0.5)
            assert listener.poll() is None
            for package, wait, disconnect in ((hot, True, False), (cold, False, False),
                                              (hot, False, False), (hot, True, True)):
                args = ["--read-only", "--lang", "zh"] + (["--wait"] if wait else []) + ["--", target]
                receipt = package / "session"
                with cli(package, *args) as command:
                    until(lambda: receipt.exists() or command.poll() not in (None, 0), "no runner receipt")
                    assert receipt.exists(), command.communicate(timeout=1)
                    session = Path(receipt.read_text(encoding="utf8"))
                    receipt.unlink()
                    try:
                        payload = json.loads((session / "request.previewreq").read_text(encoding="utf8"))
                        assert payload["name"] == target and payload["body"] == "x" * 2048
                        assert payload["zh"] and not payload.get("editable")
                        if wait:
                            assert command.poll() is None
                        else:
                            assert command.communicate(timeout=2) == (b"", b"") and command.returncode == 0
                        pids = hosts(package)
                        assert len(pids) == 1, pids
                        assert (listener.pid in pids) == (package == hot), pids
                        if disconnect:
                            command.terminate()
                            command.communicate(timeout=2)
                            assert not (session / "cancelled").exists()
                    finally:
                        (package / (session.name + ".close")).touch()
                    if not disconnect:
                        assert command.communicate(timeout=3) == (b"", b"") and command.returncode == 0
                    until(lambda: not session.exists(), "broker did not retire the closed session")
                if package == cold:
                    until(lambda: not hosts(cold), "standalone host did not exit")
            for args, code, prefix in [
                (["--version"], 0, b"FlashPeek "), (["--help"], 0, b"Usage: flashpeek"),
                (["--neighbors", "second.txt"], 0, b"{"),
                (["--close"], 0, b""), (["--nonexistent"], 2, b"flashpeek: Unexpected option"),
                (["missing.txt"], 1, b"flashpeek: "),
            ]:
                hot_reply = output(hot, args, code)
                cold_reply = output(cold, args, code)
                assert hot_reply == cold_reply and hot_reply[int(code != 0)].startswith(prefix), (args, hot_reply, cold_reply)
            assert hosts(hot) == {listener.pid}
            print("Resident CLI: isolated install, caller cwd, wait/EOF, flags, output/exit codes and one cold CLR verified.")
        finally:
            try:
                # Wait for fixture processes only, even after a test assertion.
                until(lambda: not hosts(cold) and hosts(hot) <= {listener.pid}, "test broker still owns a session")
            finally:
                set_event(stop)
                close(stop)
                try:
                    listener.wait(timeout=5)
                finally:
                    if listener.poll() is None:
                        listener.kill()
                        listener.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    run(parser.parse_args().package.resolve())
