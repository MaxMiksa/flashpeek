"""Windows-only observers. No keyboard injection or screenshots are saved."""
from contextlib import ExitStack, contextmanager
import ctypes as c
from ctypes import wintypes as w
from uuid import UUID


def api(dll, name, result, *params):
    fn = getattr(dll, name)
    fn.restype, fn.argtypes = result, params
    return fn


class ProcessEntry(c.Structure):
    _fields_ = [("size", w.DWORD), ("usage", w.DWORD), ("pid", w.DWORD),
                ("heap", c.c_size_t), ("module", w.DWORD), ("threads", w.DWORD),
                ("parent", w.DWORD), ("priority", w.LONG), ("flags", w.DWORD),
                ("name", w.WCHAR * 260)]


kernel = c.WinDLL("kernel32", use_last_error=True)
snapshot = api(kernel, "CreateToolhelp32Snapshot", w.HANDLE, w.DWORD, w.DWORD)
first = api(kernel, "Process32FirstW", w.BOOL, w.HANDLE, c.POINTER(ProcessEntry))
next_entry = api(kernel, "Process32NextW", w.BOOL, w.HANDLE, c.POINTER(ProcessEntry))
close_handle = api(kernel, "CloseHandle", w.BOOL, w.HANDLE)
session_id = api(kernel, "ProcessIdToSessionId", w.BOOL, w.DWORD, c.POINTER(w.DWORD))


def processes():
    handle = snapshot(2, 0)
    if handle == c.c_void_p(-1).value:
        raise c.WinError(c.get_last_error())
    try:
        row = ProcessEntry()
        row.size = c.sizeof(row)
        okay = first(handle, c.byref(row))
        if not okay:
            raise c.WinError(c.get_last_error())
        while okay:
            yield row.pid, row.parent, row.name.lower()
            okay = next_entry(handle, c.byref(row))
    finally:
        close_handle(handle)


def session(pid):
    value = w.DWORD()
    return value.value if session_id(pid, c.byref(value)) else None


user = c.WinDLL("user32", use_last_error=True)
gdi = c.WinDLL("gdi32", use_last_error=True)
window_pid = api(user, "GetWindowThreadProcessId", w.DWORD, w.HWND, c.POINTER(w.DWORD))
enum_func = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
enum_windows = api(user, "EnumWindows", w.BOOL, enum_func, w.LPARAM)
visible = api(user, "IsWindowVisible", w.BOOL, w.HWND)
title = api(user, "GetWindowTextW", c.c_int, w.HWND, w.LPWSTR, c.c_int)
class_name = api(user, "GetClassNameW", c.c_int, w.HWND, w.LPWSTR, c.c_int)
get_dc = api(user, "GetDC", w.HDC, w.HWND)
release_dc = api(user, "ReleaseDC", c.c_int, w.HWND, w.HDC)
print_window = api(user, "PrintWindow", w.BOOL, w.HWND, w.HDC, w.UINT)
window_rect = api(user, "GetWindowRect", w.BOOL, w.HWND, c.POINTER(w.RECT))
get_pixel = api(gdi, "GetPixel", w.DWORD, w.HDC, c.c_int, c.c_int)
make_dc = api(gdi, "CreateCompatibleDC", w.HDC, w.HDC)
make_bitmap = api(gdi, "CreateCompatibleBitmap", w.HBITMAP, w.HDC, c.c_int, c.c_int)
select = api(gdi, "SelectObject", w.HGDIOBJ, w.HDC, w.HGDIOBJ)
delete = api(gdi, "DeleteObject", w.BOOL, w.HGDIOBJ)
delete_dc = api(gdi, "DeleteDC", w.BOOL, w.HDC)
set_dpi = api(user, "SetProcessDpiAwarenessContext", w.BOOL, w.HANDLE)
client_rect = api(user, "GetClientRect", w.BOOL, w.HWND, c.POINTER(w.RECT))
is_hung = api(user, "IsHungAppWindow", w.BOOL, w.HWND)


def client_painted(window, expected_rgb=None):
    """Read target HWND only. Exclude header, side borders and bottom controls."""
    def painted(width, height, pixel):
        if expected_rgb:  # Require fixture content, not player chrome or the outgoing image.
            p = pixel(width // 2, height * 2 // 5)
            return all(abs(((p >> (8*i)) & 255) - v) < 36 for i, v in enumerate(expected_rgb))
        low, high = 255, 0
        for j in range(17):
            for i in range(29):
                p = pixel(12 + (width - 24)*i//29, 52 + (height-92)*j//17)
                if p == 0xffffffff:
                    continue
                lum = ((p & 255)*3 + ((p >> 8) & 255)*6 + ((p >> 16) & 255))//10
                low, high = min(low, lum), max(high, lum)
                if high-low >= 28:
                    return True
        return False

    return client_probe(window, painted)


def client_probe(window, probe):
    """Apply a pixel predicate to the target HWND's client bitmap."""
    rect = w.RECT()
    if not window or is_hung(window) or not client_rect(window, c.byref(rect)):
        return False
    width, height = rect.right, rect.bottom
    if not (100 <= width <= 4096 and 120 <= height <= 4096):
        return False
    dc = get_dc(window)
    if not dc:
        return False
    mem, bmp = make_dc(dc), make_bitmap(dc, width, height)
    try:
        if not mem or not bmp:
            return False
        old = select(mem, bmp)
        try:
            if not print_window(window, mem, 3):  # PW_CLIENTONLY | PW_RENDERFULLCONTENT
                return False
            return probe(width, height, lambda x, y: get_pixel(mem, x, y))
        finally:
            select(mem, old)
    finally:
        if bmp:
            delete(bmp)
        if mem:
            delete_dc(mem)
        release_dc(window, dc)


def viewer_window(pids, fixture):
    found = []
    def check(window, _):
        pid, label = w.DWORD(), c.create_unicode_buffer(512)
        if (visible(window) and window_pid(window, c.byref(pid)) and pid.value in pids
                and title(window, label, len(label)) and fixture.casefold() in label.value.casefold()):
            found.append(window)
            return False
        return True
    enum_windows(enum_func(check), 0)
    return found[0] if found else None


def visible_preview_window(pids):
    """Find the visible NSH surface in the owned request tree, without reading its title."""
    if not pids:
        return None
    found = []

    def check(window, _):
        pid, name = w.DWORD(), c.create_unicode_buffer(64)
        if (visible(window) and window_pid(window, c.byref(pid)) and pid.value in pids
                and class_name(window, name, len(name)) and name.value == "NshWindow"):
            found.append(window)
            return False
        return True

    enum_windows(enum_func(check), 0)
    return found[0] if found else None


def video_color(window, pids):
    """Read one center pixel from the exact test window's compositor capture."""
    pid, rect = w.DWORD(), w.RECT()
    if not window:
        return None, "no-titled-window"
    if not window_pid(window, c.byref(pid)) or pid.value not in pids:
        return None, "window-not-live"
    if not window_rect(window, c.byref(rect)):
        return None, "no-window-rect"
    width, height = rect.right - rect.left, rect.bottom - rect.top
    if not (1 <= width <= 4096 and 1 <= height <= 4096):
        return None, "window-rect-out-of-range"
    dc = get_dc(None)
    if not dc:
        return None, "no-desktop-dc"
    try:
        mem = make_dc(dc)
        bmp = make_bitmap(dc, width, height)
        if not mem or not bmp:
            if mem:
                delete_dc(mem)
            if bmp:
                delete(bmp)
            return None, "capture-buffer-unavailable"
        old = select(mem, bmp)
        try:
            if not print_window(window, mem, 2):
                return None, "window-capture-failed"
            pixel = get_pixel(mem, width // 2, height * 2 // 5)
        finally:
            select(mem, old)
            delete(bmp)
            delete_dc(mem)
    finally:
        release_dc(None, dc)
    if pixel == 0xffffffff:
        return None, "unreadable-window-pixel"
    return [pixel & 255, (pixel >> 8) & 255, (pixel >> 16) & 255], None


# Default render endpoint -> audio session enumerator -> exact FlashPeek PID -> peak.
# Slots are from mmdeviceapi.h, audiopolicy.h and endpointvolume.h, including IUnknown.
ole = c.OleDLL("ole32")
ole.CoUninitialize.restype = None
PTR = c.c_void_p
OUT = c.POINTER(PTR)


def guid(text):
    return (c.c_ubyte * 16).from_buffer_copy(UUID(text).bytes_le)


def com_method(obj, slot, *types, result=c.HRESULT):
    address = c.cast(obj, c.POINTER(c.POINTER(PTR))).contents[slot]
    impl = c.WINFUNCTYPE(result, PTR, *types)(address)
    return lambda *args: impl(obj, *args)


@contextmanager
def com_out(fn, *args):
    ptr = PTR()
    fn(*args, c.byref(ptr))
    if not ptr:
        raise OSError("Audio observer received a null COM interface")
    try:
        yield ptr
    finally:
        com_method(ptr, 2, result=w.ULONG)()


class AudioPeak:
    def __enter__(self):
        ole.CoInitializeEx(None, 0)
        self.resources = ExitStack()
        try:
            clsid = guid("BCDE0395-E52F-467C-8E3D-C4579291692E")
            iid = guid("A95664D2-9614-4F35-A746-DE8DB63617E6")
            dev_enum = self.resources.enter_context(com_out(ole.CoCreateInstance, c.byref(clsid), None, 1, c.byref(iid)))
            dev = self.resources.enter_context(com_out(com_method(dev_enum, 4, c.c_int, c.c_int, OUT), 0, 0))
            iid = guid("77AA99A0-1BD6-484F-8BC7-2C654C9A9B6F")
            self.manager = self.resources.enter_context(com_out(com_method(dev, 3, PTR, w.DWORD, PTR, OUT),
                                                                c.byref(iid), 23, None))
            return self
        except BaseException:
            self.__exit__()
            raise

    def __exit__(self, *_):
        try:
            self.resources.close()
        finally:
            ole.CoUninitialize()

    def peak(self, pid_set):
        control_id = guid("BFB7FF88-7239-4FC9-8FA2-07C950BE9C6D")
        meter_id = guid("C02216F6-8C67-4B5B-9D00-D008E73E0064")
        peak = 0.0
        with com_out(com_method(self.manager, 5, OUT)) as rooms:
            count = c.c_int()
            com_method(rooms, 3, c.POINTER(c.c_int))(c.byref(count))
            get_session = com_method(rooms, 4, c.c_int, OUT)
            for index in range(count.value):
                with com_out(get_session, index) as room:
                    query = com_method(room, 0, PTR, OUT)
                    with com_out(query, c.byref(control_id)) as control:
                        pid = w.DWORD()
                        com_method(control, 14, c.POINTER(w.DWORD))(c.byref(pid))
                        if pid.value not in pid_set:
                            continue
                    with com_out(query, c.byref(meter_id)) as meter:
                        value = c.c_float()
                        com_method(meter, 3, c.POINTER(c.c_float))(c.byref(value))
                        peak = max(peak, value.value)
        return peak
