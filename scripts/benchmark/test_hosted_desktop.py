import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from compare_hosted_desktop import table, timed_escape_sample
from probe_hosted_desktop import close_viewer


class EscapeSamplingTests(unittest.TestCase):
    def test_sample_precedes_slow_hide_wait(self):
        now = 10.
        sample = dict(private_bytes=32, working_set_bytes=16)
        row = {}

        def sleep(seconds):
            nonlocal now
            now += seconds

        def read(_):
            self.assertAlmostEqual(now, 10.3)
            sleep(.01)
            return sample

        def wait_for(hidden, _):
            self.assertFalse(hidden())
            self.assertEqual(row["after_300ms"], sample)
            sleep(.39)
            return hidden()

        with (patch("probe_hosted_desktop.win32gui") as gui,
              patch("probe_hosted_desktop.key", return_value=now),
              patch("probe_hosted_desktop.package_processes", return_value={}),
              patch("probe_hosted_desktop.memory", side_effect=read),
              patch("probe_hosted_desktop.wait_for", side_effect=wait_for)):
            gui.GetForegroundWindow.return_value = 8
            gui.IsWindow.return_value = True
            gui.IsWindowVisible.side_effect = lambda _: now < 10.6
            close_viewer(8, None, row, clock=lambda: now, sleep=sleep)
            gui.PostMessage.assert_not_called()
        self.assertEqual(row["after_300ms_elapsed_ms"], 300)
        self.assertEqual(row["after_300ms_sample_duration_ms"], 10)
        self.assertTrue(timed_escape_sample(row))

    def test_late_unstamped_and_fallback_samples_are_not_comparable(self):
        row = dict(close_method="viewer-escape", after_300ms={"private_bytes": 0})
        self.assertFalse(timed_escape_sample(row))
        self.assertFalse(timed_escape_sample(dict(row, after_300ms_elapsed_ms=325)))
        self.assertFalse(timed_escape_sample(dict(row, after_300ms_elapsed_ms=300, close_method="test-window-close")))

    def test_report_omits_only_the_late_fixtures_escape_metrics(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            memory = dict(private_bytes=32, working_set_bytes=16)
            for side in ("baseline", "candidate"):
                for part in (1, 2):
                    block = root / f"{side}-{part}"
                    block.mkdir()
                    rows = [dict(fixture=f"flashpeek-probe-{i}.png", close_method="viewer-escape",
                                 after_300ms_elapsed_ms=330 if i == 1 and side == "candidate" else 300,
                                 after_300ms=memory, sampled_peak=memory, pixels_verified_ms=70)
                            for i in (0, 1)]
                    (block / "probe.json").write_text(json.dumps(dict(
                        status="tested", guard_verified=True, idle=memory, trials=rows)), encoding="utf-8")
            report = "\n".join(table(root, 2))
        self.assertIn("probe-0.png · Esc+300 ms sample", report)
        self.assertNotIn("probe-1.png · Esc+300 ms sample", report)
        self.assertIn("probe-1.png · verified screen", report)
