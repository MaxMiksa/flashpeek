"""Start a worker on a new Win32 desktop without ever switching to it."""
import ctypes as c
from ctypes import wintypes as w
import subprocess
import uuid

from observe_windows import api, kernel, user


class Startup(c.Structure):
    _fields_ = [
        ("size", w.DWORD), ("reserved", w.LPWSTR), ("desktop", w.LPWSTR), ("title", w.LPWSTR),
        ("x", w.DWORD), ("y", w.DWORD), ("width", w.DWORD), ("height", w.DWORD),
        ("chars_x", w.DWORD), ("chars_y", w.DWORD), ("fill", w.DWORD), ("flags", w.DWORD),
        ("show", w.WORD), ("reserved_size", w.WORD), ("reserved_bytes", c.c_void_p),
        ("input", w.HANDLE), ("output", w.HANDLE), ("error", w.HANDLE),
    ]


class Process(c.Structure):
    _fields_ = [("process", w.HANDLE), ("thread", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]


def on_private_desktop(argv, cwd):
    name = "PreviewLoading_" + uuid.uuid4().hex
    create_desktop = api(user, "CreateDesktopW", w.HANDLE, w.LPCWSTR, w.LPCWSTR,
                         c.c_void_p, w.DWORD, w.DWORD, c.c_void_p)
    create_process = api(kernel, "CreateProcessW", w.BOOL, w.LPCWSTR, w.LPWSTR, c.c_void_p,
                         c.c_void_p, w.BOOL, w.DWORD, c.c_void_p, w.LPCWSTR,
                         c.POINTER(Startup), c.POINTER(Process))
    desktop = create_desktop(name, None, None, 0, 0x000F01FF, None)
    if not desktop:
        raise c.WinError(c.get_last_error())
    try:
        start, child = Startup(), Process()
        start.size, start.desktop = c.sizeof(start), name
        line = c.create_unicode_buffer(subprocess.list2cmdline(list(map(str, argv))))
        if not create_process(str(argv[0]), line, None, None, False, subprocess.CREATE_NO_WINDOW,
                              None, str(cwd), c.byref(start), c.byref(child)):
            raise c.WinError(c.get_last_error())
        try:
            wait = api(kernel, "WaitForSingleObject", w.DWORD, w.HANDLE, w.DWORD)
            if wait(child.process, 0xFFFFFFFF) != 0:
                raise c.WinError(c.get_last_error())
            code = w.DWORD()
            if not api(kernel, "GetExitCodeProcess", w.BOOL, w.HANDLE, c.POINTER(w.DWORD))(
                    child.process, c.byref(code)):
                raise c.WinError(c.get_last_error())
            return code.value
        finally:
            kernel.CloseHandle(child.thread)
            kernel.CloseHandle(child.process)
    finally:
        api(user, "CloseDesktop", w.BOOL, w.HANDLE)(desktop)
