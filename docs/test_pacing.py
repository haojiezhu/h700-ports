"""Check frame deadlines, discontinuities and the published late counts."""
import csv
import io
from pathlib import Path
import unittest

from check_pacing import Span, groups_from_csv, pacing


class PacingTests(unittest.TestCase):
    def test_deadline_and_ties(self):
        result = pacing([[33_333_333, 33_333_334, 33_333_333]], 30)
        self.assertEqual(result.steady, Span(1, 1, 1, 33_333_333))
        self.assertEqual(result.slow, Span(1, 2, 1, 33_333_334))
        self.assertEqual(result.late, 1)
        self.assertEqual(pacing([[20_000_000]], 50).late, 0)
        self.assertEqual(pacing([[16_666_666, 16_666_667]], 60).late, 1)

    def test_segments_do_not_join(self):
        result = pacing([[40_000_000, 40_000_000], [90_000_000]], 30)
        self.assertEqual(result.slow, Span(2, 1, 1, 90_000_000))
        self.assertEqual(result.steady, Span())
        self.assertEqual(result.frames, result.late)
        self.assertEqual(pacing([[5], [7]], 30).steady, Span(2, 1, 1, 7))

    def test_invalid_samples(self):
        for groups, fps in (([], 30), ([[]], 30), ([[1]], 0), ([[0]], 30), ([[-1]], 30)):
            with self.assertRaises(ValueError):
                pacing(groups, fps)
        header = "run,section,segment,interval,elapsed_ns\n"
        first = "a,flight,1,1,4\n"
        for rest in (first, "a,flight,2,2,4", "a,flight,3,1,4", "a,flight,1,2,-8"):
            with self.assertRaises(ValueError):
                groups_from_csv(io.StringIO(header + first + rest))

    def test_published_counts(self):
        root = Path(__file__).resolve().parent
        with (root / "renderer-gaps.csv").open(encoding="ascii", newline="") as source:
            groups = groups_from_csv(source)
        with (root / "renderer-results.csv").open(encoding="ascii", newline="") as source:
            for row in csv.DictReader(source):
                result = pacing(groups.pop((row["run"], row["section"])), 30)
                self.assertEqual(result.frames, int(row["intervals"]))
                self.assertEqual(result.late, int(row["late_at_30"]))
        self.assertFalse(groups)


if __name__ == "__main__":
    unittest.main()
