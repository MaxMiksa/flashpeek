import unittest

from hosted_backend import SIDES, outcome, plan, summarize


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


if __name__ == "__main__":
    unittest.main()
