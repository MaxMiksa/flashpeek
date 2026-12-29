"""Windows Job Object & process-tree memory measurement helpers."""
from __future__ import annotations

import ctypes
from ctypes import wintypes
import subprocess
import time

import psutil


class _IO_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("ReadOperationCount", ctypes.c_uint64),
        ("WriteOperationCount", ctypes.c_uint64),
        ("OtherOperationCount", ctypes.c_uint64),
        ("ReadTransferCount", ctypes.c_uint64),
        ("WriteTransferCount", ctypes.c_uint64),
        ("OtherTransferCount", ctypes.c_uint64),
    ]


class _JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("PerProcessUserTimeLimit", ctypes.c_int64),
        ("PerJobUserTimeLimit", ctypes.c_int64),
        ("LimitFlags", wintypes.DWORD),
        ("MinimumWorkingSetSize", ctypes.c_size_t),
        ("MaximumWorkingSetSize", ctypes.c_size_t),
        ("ActiveProcessLimit", wintypes.DWORD),
        ("Affinity", ctypes.c_size_t),
        ("PriorityClass", wintypes.DWORD),
        ("SchedulingClass", wintypes.DWORD),
    ]


class _JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("BasicLimitInformation", _JOBOBJECT_BASIC_LIMIT_INFORMATION),
        ("IoInfo", _IO_COUNTERS),
        ("ProcessMemoryLimit", ctypes.c_size_t),
        ("JobMemoryLimit", ctypes.c_size_t),
        ("PeakProcessMemoryUsed", ctypes.c_size_t),
        ("PeakJobMemoryUsed", ctypes.c_size_t),
    ]


_JOB_OBJECT_EXTENDED_LIMIT_INFORMATION = 9
_JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000
_CREATE_SUSPENDED = 0x00000004
_CREATE_NO_WINDOW = 0x08000000
_PROCESS_ALL_ACCESS = 0x001F0FFF
_THREAD_SUSPEND_RESUME = 0x0002

_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateJobObjectW.argtypes = [wintypes.LPVOID, wintypes.LPCWSTR]
_k32.CreateJobObjectW.restype = wintypes.HANDLE
_k32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
_k32.AssignProcessToJobObject.restype = wintypes.BOOL
_k32.QueryInformationJobObject.argtypes = [
    wintypes.HANDLE,
    wintypes.INT,
    wintypes.LPVOID,
    wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD),
]
_k32.QueryInformationJobObject.restype = wintypes.BOOL
_k32.SetInformationJobObject.argtypes = [
    wintypes.HANDLE,
    wintypes.INT,
    wintypes.LPVOID,
    wintypes.DWORD,
]
_k32.SetInformationJobObject.restype = wintypes.BOOL
_k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
_k32.OpenProcess.restype = wintypes.HANDLE
_k32.OpenThread.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
_k32.OpenThread.restype = wintypes.HANDLE
_k32.ResumeThread.argtypes = [wintypes.HANDLE]
_k32.ResumeThread.restype = wintypes.DWORD
_k32.CloseHandle.argtypes = [wintypes.HANDLE]
_k32.CloseHandle.restype = wintypes.BOOL


def tree_memory_bytes(pid: int) -> dict[str, int]:
    """Sum private bytes and working set across a process and all live descendants."""
    total_priv = 0
    total_ws = 0
    count = 0
    try:
        root = psutil.Process(pid)
        procs = [root] + root.children(recursive=True)
    except psutil.Error:
        return {"private_bytes": 0, "working_set_bytes": 0, "process_count": 0}
    for p in procs:
        try:
            mem = p.memory_info()
            total_priv += int(getattr(mem, "private", 0))
            total_ws += int(getattr(mem, "wset", 0))
            count += 1
        except psutil.Error:
            continue
    return {"private_bytes": total_priv, "working_set_bytes": total_ws, "process_count": count}


def run_in_job_with_peak_memory(
    cmd: list[str],
    cwd,
    timeout_s: int = 120,
) -> dict[str, object]:
    """Run a command inside a Windows Job Object and capture OS-tracked peak process-tree commit."""
    job = _k32.CreateJobObjectW(None, None)
    if not job:
        raise OSError(f"CreateJobObjectW failed: {ctypes.get_last_error()}")

    ext = _JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
    ext.BasicLimitInformation.LimitFlags = _JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    _k32.SetInformationJobObject(
        job,
        _JOB_OBJECT_EXTENDED_LIMIT_INFORMATION,
        ctypes.byref(ext),
        ctypes.sizeof(ext),
    )

    t0 = time.perf_counter()
    proc = None
    try:
        proc = subprocess.Popen(
            cmd,
            cwd=cwd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            creationflags=_CREATE_NO_WINDOW | _CREATE_SUSPENDED,
        )
        h_proc = _k32.OpenProcess(_PROCESS_ALL_ACCESS, False, proc.pid)
        if h_proc:
            try:
                _k32.AssignProcessToJobObject(job, h_proc)
            finally:
                _k32.CloseHandle(h_proc)

        # Resume the main thread using psutil to locate the initial thread id.
        try:
            threads = psutil.Process(proc.pid).threads()
            for th in threads:
                h_th = _k32.OpenThread(_THREAD_SUSPEND_RESUME, False, th.id)
                if h_th:
                    try:
                        while _k32.ResumeThread(h_th) > 1:
                            pass
                    finally:
                        _k32.CloseHandle(h_th)
        except psutil.Error:
            pass

        try:
            stdout, stderr = proc.communicate(timeout=timeout_s)
            timed_out = False
        except subprocess.TimeoutExpired:
            proc.kill()
            stdout, stderr = proc.communicate()
            timed_out = True

        elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
        info = _JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
        ret_len = wintypes.DWORD(0)
        peak_job = 0
        peak_proc = 0
        if _k32.QueryInformationJobObject(
            job,
            _JOB_OBJECT_EXTENDED_LIMIT_INFORMATION,
            ctypes.byref(info),
            ctypes.sizeof(info),
            ctypes.byref(ret_len),
        ):
            peak_job = int(info.PeakJobMemoryUsed)
            peak_proc = int(info.PeakProcessMemoryUsed)

        return {
            "returncode": proc.returncode,
            "timed_out": timed_out,
            "elapsed_ms": elapsed_ms,
            "stdout": stdout,
            "stderr": stderr,
            "peak_job_private_bytes": peak_job,
            "peak_process_private_bytes": peak_proc,
        }
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
        _k32.CloseHandle(job)
