"""Verify renderer comparisons using only the accompanying frame intervals."""
from bisect import bisect_left
import csv
from math import ceil, isfinite
from pathlib import Path

HERE = Path(__file__).resolve().parent


def intervals(rows):
    grouped = {}
    for run, section, segment, frame, elapsed in rows:
        key = (run, section)
        groups = grouped.setdefault(key, [])
        i, j, gap = map(int, (segment, frame, elapsed))
        if i == len(groups) + 1:
            groups.append([0])
        if i < 1 or i != len(groups) or j != len(groups[-1]) or gap <= 0:
            raise ValueError(f"Invalid interval in {run} {section}")
        groups[-1].append(groups[-1][-1] + gap)
    return grouped


def measure(groups):
    gaps = sorted(b - a for times in groups for a, b in zip(times, times[1:]))
    rates = []
    for times in groups:
        for i, stamp in enumerate(times):
            j = bisect_left(times, stamp + 5_000_000_000)
            if j < len(times):
                rates.append(1e9 * (j - i) / (times[j] - stamp))
    if not rates:
        raise ValueError("Need at least five seconds of continuous control")
    n, total = len(gaps), sum(gaps)
    p95, p99 = (gaps[ceil(n * p) - 1] / 1e6 for p in (0.95, 0.99))
    metrics = (1e9 * n / total, min(rates), p95, p99, gaps[-1] / 1e6)
    late = sum(gap * 30 > 1_000_000_000 for gap in gaps)
    return [str(n), str(total), *(f"{value:.2f}" for value in metrics), str(late)]


def read(name, header):
    with (HERE / name).open(encoding="ascii", newline="") as source:
        table = csv.reader(source)
        if next(table) != header.split():
            raise ValueError(f"Unexpected header in {name}")
        return list(table)


def check():
    gaps = read("renderer-gaps.csv", "run section segment interval elapsed_ns")
    summary = read("renderer-results.csv",
                   "run section intervals elapsed_ns mean_fps lowest_5s_fps p95_ms p99_ms max_ms late_at_30")
    groups = intervals(gaps)
    actual = [[*key, *measure(runs)] for key, runs in groups.items()]
    if not actual or actual != summary:
        raise ValueError("Published totals differ from the raw intervals")
    for run, section, n, _, rate, low, _, _, _, late in actual:
        print(f"{run} {section} averaged {rate} fps, low {low} fps, {late} of {n} over budget")
    if any(section == "flight" for _, section in groups):
        load = read("renderer-load.csv",
                    "run end_s duration_s fps draws_per_frame audio_gaps audio_dropped")
        seen = {}
        for run, end, seconds, fps, draws, gaps, dropped in load:
            timestamp, rate = float(end), float(fps)
            density, missing, lost = map(int, (draws, gaps, dropped))
            if (run, "flight") not in groups or seconds not in ("5", "6") or min(density, missing, lost) < 0:
                raise ValueError(f"Invalid report for {run}")
            if not (isfinite(rate) and isfinite(timestamp) and rate > 0):
                raise ValueError(f"Invalid rate or time for {run}")
            reports = seen.setdefault(run, [])
            if timestamp <= 0 or (reports and timestamp <= reports[-1][0]):
                raise ValueError(f"Invalid report order for {run}")
            reports.append((timestamp, rate, density, missing, lost))
        if set(seen) != {run for run, section in groups if section == "flight"}:
            raise ValueError("Flight reports incomplete")
        for run, reports in seen.items():
            dense = [rate for _, rate, draws, _, _ in reports if draws >= 8000]
            gaps = sum(row[3] for row in reports)
            lost = sum(row[4] for row in reports)
            print(f"{run} had {len(reports)} reports, {gaps} audio gaps, {lost} drops, dense fps {dense}")
    return actual


if __name__ == "__main__":
    check()
