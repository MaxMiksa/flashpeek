"""Independent first-paint and natural-close measurements for raster fixtures."""
from contextlib import contextmanager
import time

import psutil
import win32api
import win32con
import win32job

from observe_windows import client_probe, visible_preview_window
from run import POLL, outcome


RECOVERY_SECONDS = (0, 1, 3, 15)
FIXTURES = {
    "paint.png": ((214, 46, 106), (19, 162, 113), (234, 169, 29), (66, 93, 219)),
    "paint.pdf": ((27, 124, 197), (191, 50, 54), (117, 59, 185), (39, 164, 77)),
}


def ms(seconds):
    return round(seconds * 1000, 3)


def content_matches(width, height, pixel, palette):
    """Require evidence in all four interior quadrants, not just a contrast change."""
    bands = ((30, 36, 42), (58, 64, 70))
    for index, rgb in enumerate(palette):
        hits = 0
        for y in bands[index // 2]:
            for x in bands[index % 2]:
                value = pixel(width * x // 100, height * y // 100)
                if value != 0xffffffff and all(abs(((value >> (8 * i)) & 255) - channel) <= 18
                                                for i, channel in enumerate(rgb)):
                    hits += 1
        if hits < 3:
            return False
    return True


def painted(window, palette):
    return client_probe(window, lambda w, h, pixel: content_matches(w, h, pixel, palette))


@contextmanager
def request_job(driver_pid):
    # Attach the pipe driver before the first command; it has not launched a
    # request yet. Descendants inherit the job even if their parent exits.
    job = win32job.CreateJobObject(None, "")
    try:
        limits = win32job.QueryInformationJobObject(job, win32job.JobObjectExtendedLimitInformation)
        limits["BasicLimitInformation"]["LimitFlags"] = win32job.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        win32job.SetInformationJobObject(job, win32job.JobObjectExtendedLimitInformation, limits)
        access = win32con.PROCESS_SET_QUOTA | win32con.PROCESS_TERMINATE
        process = win32api.OpenProcess(access, False, driver_pid)
        try:
            win32job.AssignProcessToJobObject(job, process)
        finally:
            process.Close()

        def members():
            return set(win32job.QueryInformationJobObject(job, win32job.JobObjectBasicProcessIdList)) - {driver_pid}

        yield members
    finally:
        job.Close()


def tree_memory(members, read_memory=lambda pid: psutil.Process(pid).memory_info()):
    """Sum a stable set of live descendants; never report partial totals as zero."""
    for _ in range(3):  # Allow normal process exits between enumeration and read.
        pids = members()
        unreadable = []
        private = working_set = 0
        for pid in sorted(pids):
            try:
                info = read_memory(pid)
                private += info.private
                working_set += info.wset
            except psutil.Error:
                unreadable.append(pid)
        changed = members() != pids
        if not unreadable and not changed:
            break
    complete = not unreadable and not changed
    return dict(private_bytes=private if complete else None, working_set_bytes=working_set if complete else None,
                pids=sorted(pids), unreadable_pids=unreadable, membership_changed=changed)


def observe_open(app, file, members, timeout, *, clock=time.perf_counter, sleep=time.sleep,
                 find_window=visible_preview_window, has_content=painted):
    start = clock()
    request = app.issue(file=str(file))
    shown = first_paint = capture_ms = reply = None
    while (tick := clock()) < start + timeout:
        window = find_window(members())
        if window:
            if shown is None:
                shown = clock()
            if first_paint is None:
                capture_start = clock()
                if has_content(window, FIXTURES[file.name]):
                    first_paint = clock()
                    capture_ms = ms(first_paint - capture_start)
        app.drain()
        if reply is None:
            reply = app.replies.pop(request, None)
        if reply is not None and (first_paint is not None or outcome(reply)["status"] not in ("ready", "degraded")):
            break
        sleep(max(0, POLL - (clock() - tick)))
    return dict(window_appeared_ms=ms(shown - start) if shown is not None else None,
                first_content_paint_ms=ms(first_paint - start) if first_paint is not None else None,
                paint_capture_ms=capture_ms, request_staged_ms=(reply or {}).get("stagedAt"),
                **outcome(reply))


def observe_recovery(app, members, timeout, *, clock=time.perf_counter, sleep=time.sleep,
                     find_window=visible_preview_window, read_tree=tree_memory):
    row = dict(close_accepted=False, window_hidden_ms=None, memory_before_close=None,
               memory_after_hide={str(second): None for second in RECOVERY_SECONDS})
    row["memory_before_close"] = read_tree(members)
    if not find_window(members()):
        return row  # Without a visible window there is no observed hide transition.
    start = clock()
    request = app.issue(action="close")
    while clock() < start + timeout:
        if not find_window(members()):
            hidden = clock()
            break
        sleep(POLL)
    else:
        row["close_accepted"] = app.reply(request).get("result") is True
        return row

    for second in RECOVERY_SECONDS:
        due = hidden + second
        while (remaining := due - clock()) > 0:
            sleep(remaining)
        sample_started = clock()  # 0 s is the immediate sample after observing the hide.
        sample = read_tree(members)
        row["memory_after_hide"][str(second)] = dict(
            sampled_after_hide_ms=ms(sample_started - hidden), sample_duration_ms=ms(clock() - sample_started), **sample)
    row["close_accepted"] = app.reply(request).get("result") is True
    if row["close_accepted"]:
        row["window_hidden_ms"] = ms(hidden - start)
    else:
        row["memory_after_hide"] = dict.fromkeys(row["memory_after_hide"])
    return row


def complete(row):
    """Smoke passes only with actual paint, accepted close and complete samples."""
    points = row.get("memory_after_hide", {})
    shown, paint = row.get("window_appeared_ms"), row.get("first_content_paint_ms")
    return (row.get("status") in ("ready", "degraded") and shown is not None and paint is not None
            and 0 <= shown <= paint and row.get("close_accepted") is True and row.get("window_hidden_ms") is not None
            and all((point := points.get(str(second))) is not None
                    and all(type(point.get(key)) is int and point[key] >= 0
                            for key in ("private_bytes", "working_set_bytes"))
                    # Do not present a delayed sample as a checkpoint for a different second.
                    and second * 1000 <= point["sampled_after_hide_ms"] < second * 1000 + 250
                    for second in RECOVERY_SECONDS))
