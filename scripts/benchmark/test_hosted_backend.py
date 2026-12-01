import json
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from hosted_backend import CASES, SIDES, case_ok, outcome, plan, run_case, summarize


class HostedBenchmarkTests(unittest.TestCase):
    def test_balanced_and_repeatable_pair_order(self):
        cases = ["a", "b", "c"]
        rows = list(plan(cases, 8))
        self.assertEqual(rows, list(plan(cases, 8)))
        for name in cases:
            self.assertEqual([s for _, n, s in rows if n == name].count(SIDES), 4)

    def test_only_comparable_outputs_are_timed(self):
        rows = [dict(trial=i, file="x", side=s, outcome="body", ms=(10 if s == SIDES[0] else 20))
                for i in range(1, 21) for s in SIDES]
        n, lines = summarize(rows, 20, ["x"])
        self.assertEqual(n, 20)
        self.assertIn("20.0 / 20.0", lines[-1])
        self.assertIn("Review slowdown", lines[-1])
        rows[-1]["outcome"] = "timeout"
        n, lines = summarize(rows, 20, ["x"])
        self.assertEqual(n, 19)
        self.assertIn("Not comparable", lines[-1])
        self.assertIn("timeout", lines[-1])

    def test_fallback_and_shape(self):
        self.assertEqual(outcome({"notice": {"code": "unsupported"}}, None), "expected-fallback:unsupported")
        self.assertEqual(outcome({"body": "content", "notice": {"code": "unsupported"}}, None), "unexpected-response")
        self.assertEqual(outcome({"media": {"width": 3840, "height": 2160}}, "media"), "media:3840x2160")
        self.assertNotEqual(outcome({"notice": {"code": "codec"}}, "image"), "image")
        self.assertEqual(outcome({"poster": True, "notice": {"code": "media-failed"}}, "image"),
                         "missing:image:media-failed")
        self.assertEqual(outcome({"image": "preview.jpg", "poster": True}, "image"), "image-poster")

    def test_overviews_require_complete_scans_with_matching_counts(self):
        folder = dict(kind="folder", files=300, folders=12, total=312, bytes=1100, packedBytes=0,
                      skipped=0, truncated=False, timedOut=False, listLimited=False, entries=[{}] * 12)
        key = CASES["folder-overview"]
        full = outcome({"overview": folder}, key)
        self.assertTrue(case_ok(full))
        self.assertFalse(case_ok(outcome({"body": "not an overview"}, key)))
        for change in (dict(truncated=True), dict(timedOut=True), dict(listLimited=True), dict(skipped=1),
                       dict(entries=[{"partial": True}]), dict(total=0), dict(kind="zip")):
            with self.subTest(change=change):
                partial = outcome({"overview": dict(folder, **change)}, key)
                self.assertFalse(case_ok(partial))
                rows = [dict(file="folder-overview", trial=1, side=side, outcome=partial, ms=1) for side in SIDES]
                self.assertEqual(summarize(rows, 1, ["folder-overview"])[0], 0)
        for changed in (dict(files=299, total=311), dict(bytes=1099), dict(entries=[{}] * 11)):
            different = outcome({"overview": dict(folder, **changed)}, key)
            self.assertTrue(case_ok(different))
            rows = [dict(file="folder-overview", trial=1, side=side, outcome=state, ms=1)
                    for side, state in zip(SIDES, (full, different))]
            self.assertEqual(summarize(rows, 1, ["folder-overview"])[0], 0)

    def test_zip_raw_attempt_preserves_flags_and_counts(self):
        overview = dict(kind="zip", files=2, folders=1, total=3, bytes=20, packedBytes=10,
                        skipped=0, truncated=False, timedOut=False, listLimited=False, entries=[{}] * 3)
        with patch("hosted_backend.subprocess.run") as inspect:
            inspect.return_value = SimpleNamespace(returncode=0, stdout=json.dumps({"overview": overview}).encode())
            row = run_case(Path("build"), Path("archive.zip"), Path("stage"), CASES["archive.zip"])
        self.assertTrue(case_ok(row["outcome"]))
        self.assertEqual(row["overview"], dict({k: v for k, v in overview.items() if k != "entries"},
                                              entryCount=3, partialEntries=0))
        self.assertFalse(case_ok(outcome({"overview": dict(overview, entries=[{}] * 2)}, CASES["archive.zip"])))


if __name__ == "__main__":
    unittest.main()
