import io
import json
from pathlib import Path
import subprocess
import sys
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from PIL import Image
import psutil

from observations import (FIXTURES, RECOVERY_SECONDS, complete, content_matches, observe_open,
                          observe_recovery, request_job, tree_memory)
from observe_windows import visible_preview_window
from run_observations import observe_trial


def colorref(rgb):
    return sum(channel << (8 * i) for i, channel in enumerate(rgb))


class Clock:
    now = 0.

    def __call__(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


class FakeDriver:
    def __init__(self, accepted=True):
        self.replies = {}
        self.accepted = accepted
        self.commands = []

    def issue(self, **command):
        self.commands.append(command)
        return len(self.commands)

    def drain(self):
        self.replies.setdefault(1, dict(diagnostic={"outcome": "ready"}, elapsedMs=35))

    def reply(self, _):
        return {"result": self.accepted}


class PaintTests(unittest.TestCase):
    def test_fixture_signature_rejects_blank_chrome_wrong_page_and_small_placeholder(self):
        colors = FIXTURES["paint.pdf"]

        def chart(x, y):
            return colors[(y >= 50) * 2 + (x >= 50)]

        def matches(pixel):
            return content_matches(100, 100, pixel, colors)

        self.assertTrue(matches(lambda x, y: colorref(chart(x, y))))
        self.assertFalse(matches(lambda x, y: 0xffffffff))
        self.assertFalse(matches(lambda x, y: colorref((240, 240, 240) if y > 34 else (48, 48, 48))))
        self.assertFalse(matches(lambda x, y: colorref(colors[((y >= 50) * 2 + (x >= 50) + 1) % 4])))
        self.assertFalse(matches(lambda x, y: colorref(chart(x, y)) if 45 <= x <= 55 and 45 <= y <= 55 else 0))
        other = FIXTURES["paint.png"]
        self.assertFalse(matches(lambda x, y: colorref(other[(y >= 50) * 2 + (x >= 50)])))
        image = Image.new("RGB", (100, 100))
        image.putdata([chart(x, y) for y in range(100) for x in range(100)])
        jpeg = io.BytesIO()
        image.save(jpeg, format="JPEG")
        with Image.open(jpeg) as decoded:
            self.assertTrue(matches(lambda x, y: colorref(decoded.getpixel((x, y)))))

    def test_window_lookup_uses_class_visibility_and_owned_pid_without_title(self):
        def enumerate_windows(callback, _):
            for hwnd in (1, 2, 3, 4):
                if not callback(hwnd, 0):
                    break

        def read_pid(hwnd, out):
            out._obj.value = 99 if hwnd == 2 else 16
            return 1

        def read_class(hwnd, buffer, _):
            buffer.value = "OtherWindow" if hwnd == 3 else "NshWindow"
            return len(buffer.value)

        with (patch("observe_windows.enum_windows", enumerate_windows),
              patch("observe_windows.visible", lambda hwnd: hwnd != 1),
              patch("observe_windows.window_pid", read_pid),
              patch("observe_windows.class_name", read_class),
              patch("observe_windows.title", side_effect=AssertionError("Do not use the title"))):
            self.assertEqual(visible_preview_window({16}), 4)
            self.assertIsNone(visible_preview_window({17}))

    def test_separate_window_ready_paint_and_timeout(self):
        for paint_at in (.075, 2):
            with self.subTest(paint_at=paint_at):
                clock = Clock()
                row = observe_open(FakeDriver(), Path("paint.png"), lambda: {16}, .15,
                                   clock=clock, sleep=clock.sleep, find_window=lambda _: 8 if clock() >= .025 else None,
                                   has_content=lambda _, colors: colors == FIXTURES["paint.png"] and clock() >= paint_at)
                self.assertEqual(row["preview_internal_ready_ms"], 35)
                self.assertEqual(row["window_appeared_ms"], 25)
                self.assertEqual(row["first_content_paint_ms"], 75 if paint_at < .15 else None)
                self.assertEqual(row["paint_capture_ms"], 0 if paint_at < .15 else None)


class RecoveryTests(unittest.TestCase):
    def test_cold_trial_resets_cache_only_after_recording_recovery(self):
        data = io.StringIO()
        order = []
        app = FakeDriver()

        def reset(**command):
            self.assertEqual(command, {"action": "reset"})
            self.assertEqual(json.loads(data.getvalue())["memory_after_hide"]["15"], "sampled")
            order.append("reset")
            return 1

        def opened(*_):
            order.append("open")
            return dict(status="ready")

        def recovered(*_):
            order.append("recovery")
            return dict(memory_after_hide={"15": "sampled"})

        with (patch.object(app, "issue", side_effect=reset),
              patch("run_observations.observe_open", side_effect=opened),
              patch("run_observations.time.sleep"),
              patch("run_observations.observe_recovery", side_effect=recovered),
              patch("run_observations.complete", return_value=True)):
            self.assertTrue(observe_trial(app, set, Path("paint.png"), 1, data))
        self.assertEqual(order, ["open", "recovery", "reset"])

    def test_tree_totals_missing_counters_and_true_empty_tree(self):
        def memory(pid):
            if pid == 30:
                raise psutil.AccessDenied(pid)
            return SimpleNamespace(private=pid * 3, wset=pid * 7)

        measured = tree_memory(lambda: {10, 20}, memory)
        self.assertEqual((measured["private_bytes"], measured["working_set_bytes"]), (90, 210))
        missing = tree_memory(lambda: {10, 30}, memory)
        self.assertIsNone(missing["private_bytes"])
        self.assertIsNone(missing["working_set_bytes"])
        self.assertEqual(missing["unreadable_pids"], [30])
        empty = tree_memory(set, memory)
        self.assertEqual((empty["private_bytes"], empty["working_set_bytes"]), (0, 0))
        snapshots = iter(({30}, set(), set(), set()))
        self.assertEqual(tree_memory(lambda: next(snapshots), memory), empty)
        changing = iter(({10}, {20}) * 3)
        partial = tree_memory(lambda: next(changing), memory)
        self.assertTrue(partial["membership_changed"])
        self.assertIsNone(partial["working_set_bytes"])

    def test_job_includes_live_descendant_after_its_parent_exits(self):
        child = "import time; time.sleep(20)"
        middle = ("import os, subprocess, sys; "
                  f"print(os.getpid(), subprocess.Popen([sys.executable, '-c', {child!r}], "
                  "creationflags=subprocess.CREATE_NO_WINDOW).pid)")
        driver = ("import subprocess, sys; input(); "
                  f"p = subprocess.run([sys.executable, '-c', {middle!r}], check=True, "
                  "creationflags=subprocess.CREATE_NO_WINDOW, capture_output=True, text=True); "
                  "print(p.stdout.strip(), flush=True); input()")
        with subprocess.Popen([sys.executable, "-c", driver], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              text=True, creationflags=subprocess.CREATE_NO_WINDOW) as root:
            try:
                with request_job(root.pid) as members:
                    root.stdin.write("\n")
                    root.stdin.flush()
                    # stdout is forwarded only after subprocess.run waited for
                    # the middle process. Console hosts may also belong to the job.
                    parent, grandchild = map(int, root.stdout.readline().split())
                    self.assertEqual(psutil.Process(grandchild).ppid(), parent)
                    self.assertIn(grandchild, members())
                    self.assertNotIn(root.pid, members())
                    root.stdin.write("\n")
                    root.stdin.flush()
                    root.wait(5)
            finally:
                if root.poll() is None:
                    root.kill()
                    root.wait(5)

    def test_schedule_is_relative_to_observed_hide_and_never_stops_at_zero(self):
        clock = Clock()
        app = FakeDriver()

        def read(_):
            value = 4096 if clock() < 1.01 else 0
            clock.sleep(.007)
            return dict(private_bytes=value, working_set_bytes=value * 2)

        row = observe_recovery(app, set, 2, clock=clock, sleep=clock.sleep,
                               find_window=lambda _: 8 if clock() < .25 else None, read_tree=read)
        points = row["memory_after_hide"]
        self.assertEqual(list(points), list(map(str, RECOVERY_SECONDS)))
        self.assertGreater(row["window_hidden_ms"], 200)
        self.assertEqual([p["sampled_after_hide_ms"] for p in points.values()], [0, 1000, 3000, 15000])
        self.assertEqual([p["sample_duration_ms"] for p in points.values()], [7] * 4)
        self.assertEqual([p["working_set_bytes"] for p in points.values()], [8192, 0, 0, 0])
        row.update(status="ready", window_appeared_ms=30, first_content_paint_ms=60)
        self.assertTrue(complete(row))
        points["3"]["sampled_after_hide_ms"] = 3400
        self.assertFalse(complete(row))
        points["3"]["sampled_after_hide_ms"] = 3000
        points["3"]["private_bytes"] = None
        self.assertFalse(complete(row))

    def test_no_hide_or_rejected_close_does_not_publish_checkpoints(self):
        for visible_at in (lambda _: False, lambda _: True, lambda t: t < .25):
            with self.subTest(visible_at=visible_at):
                clock = Clock()
                row = observe_recovery(FakeDriver(accepted=False), set, 1, clock=clock, sleep=clock.sleep,
                                       find_window=lambda _: 8 if visible_at(clock()) else None)
                self.assertIsNone(row["window_hidden_ms"])
                self.assertFalse(row["close_accepted"])
                self.assertEqual(list(row["memory_after_hide"].values()), [None] * 4)
