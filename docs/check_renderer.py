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


def check_stages(rows, groups, reports):
    """Reconcile busy-frame wall times with the flight intervals and draw counts."""
    expected = {(run, end) for run, series in reports.items()
                if run in {"player", "parallel", "repeat", "third", "stereo", "packets", "decode", "warm", "player468"}
                for end, _, draws, _, _ in series if draws >= 8000}
    observed = set()
    previous = {}
    totals = {}
    for run, end, segment, number, front, upload, submit, display in rows:
        report = (run, float(end))
        if report not in expected:
            raise ValueError(f"Unknown dense report for {run}")
        segments = groups[run, "flight"]
        i, j = int(segment), int(number)
        if not (1 <= i <= len(segments) and 1 <= j < len(segments[i - 1])):
            raise ValueError(f"Invalid stage index in {run}")
        if run in previous:
            a, b, last = previous[run]
            if (i, j) <= (a, b) or float(end) < last:
                raise ValueError(f"Out-of-order frame in {run}")
            if float(end) == last and (i, j) != (a, b + 1):
                raise ValueError(f"Skipped frame in {run}")
        previous[run] = i, j, float(end)
        phases = list(map(int, (front, upload, submit, display)))
        stamps = segments[i - 1]
        elapsed = stamps[j] - stamps[j - 1]
        if min(phases) < 0 or sum(phases) != elapsed:
            raise ValueError(f"Stage times disagree with {run} segment {i} interval {j}")
        observed.add(report)
        stats = totals.setdefault(run, [0] * 7)
        for k, v in enumerate([1, elapsed * 30 > 1_000_000_000, *phases, elapsed]):
            stats[k] += v
    if not totals or observed != expected:
        raise ValueError("Missing dense reports")
    for run, (n, late, *durations) in totals.items():
        values = " ".join(f"{ns / n / 1e6:.2f}" for ns in durations)
        print(f"{run} dense {late}/{n} late, mean ms before upload, upload, submit, display, total {values}")
    return totals


def check_lows(rows, groups):
    """Recover each player's worst rolling window, then account for every interval in it."""
    remaining = iter(rows)
    for run in ("player", "player468"):
        spans = groups[run, "flight"]
        windows = []
        for seg, times in enumerate(spans, 1):
            for i, start in enumerate(times):
                j = bisect_left(times, start + 5_000_000_000)
                if j < len(times):
                    windows.append(((j - i) * 1e9 / (times[j] - start), seg, i, j))
        if not windows:
            raise ValueError(f"No five-second window for {run}")
        _, seg, first, last = min(windows)
        stamps = spans[seg - 1]
        sums = [0] * 6
        late = 0
        for index in range(first + 1, last + 1):
            row = next(remaining, None)
            if row is None or len(row) != 9 or row[:3] != [run, str(seg), str(index)]:
                raise ValueError(f"Missing or misordered frame in the {run} low")
            parts = list(map(int, row[3:]))
            gap = stamps[index] - stamps[index - 1]
            if min(parts) < 0 or sum(parts) != gap:
                raise ValueError(f"Stage durations disagree with {run} interval {index}")
            late += gap * 30 > 1_000_000_000
            sums = [total + ns for total, ns in zip(sums, parts)]
        n = last - first
        means = " ".join(f"{v / n / 1e6:.2f}" for v in [*sums, sum(sums)])
        print(f"{run} low segment {seg} intervals {first + 1}-{last}, {late}/{n} late, "
              f"mean ms tail, recording gap, dispatch, upload, submit, display, total {means}")
    if next(remaining, None) is not None:
        raise ValueError("Extra frames outside the two player lows")


def check_threads(groups):
    """Join the game and graphics measurements to each primary display interval."""
    rows = iter(read("endor-threads.csv",
                     "run segment interval draws game_wall_ns game_cpu_ns draw_cpu_ns "
                     "gx_wait_ns fifo_wait_ns submit_wall_ns submit_cpu_ns"))
    for run in ("timed", "combined", "planes", "queue", "scan", "registers"):
        samples = {}
        lows = []
        for segment, stamps in enumerate(groups[run, "flight"], 1):
            for number, end in enumerate(stamps[1:], 1):
                row = next(rows, [])
                if len(row) != 11 or row[:3] != [run, str(segment), str(number)]:
                    raise ValueError(f"Missing or out-of-order thread data at {run} {segment}/{number}")
                values = list(map(int, row[3:]))
                if min(values) < 0 or values[3] > values[2] or not values[1]:
                    raise ValueError(f"Invalid thread time at {run} {segment}/{number}")
                samples[segment, number] = (end - stamps[number - 1], *values)
                first = number - 1
                last = bisect_left(stamps, stamps[first] + 5_000_000_000)
                if last < len(stamps):
                    fps = 1e9 * (last - first) / (stamps[last] - stamps[first])
                    lows.append((fps, segment, number, last))
        _, seg, first, last = min(lows)
        low = [samples[seg, j] for j in range(first, last + 1)]
        for label, group in [
            ("low", low),
            ("fleet", [x for x in samples.values() if x[1] >= 8000]),
            ("lighter", [x for x in samples.values() if x[1] <= 3500]),
        ]:
            if not group:
                raise ValueError(f"Empty {label} sample in {run}")
            n = len(group)
            over = sum(x[0] * 30 > 1_000_000_000 for x in group)
            if label == "fleet":
                game = sum(row[3] * 30 > 1_000_000_000 for row in group)
                draw = sum(row[4] * 30 > 1_000_000_000 for row in group)
                print(f"{run} over 1/30 second of game CPU {game}/{n}, drawing alone {draw}/{n}")
            means = [sum(col) / n for col in zip(*group)]
            times = " ".join(f"{v / 1e6:.2f}" for v in means[2:])
            print(f"{run} {label} {over}/{n} late, {means[1]:.1f} draws, "
                  f"mean interval {means[0]/1e6:.2f} ms, game wall, game CPU, draw CPU, "
                  f"GX wait, FIFO wait, submit wall, submit CPU in ms {times}")
    if next(rows, None) is not None:
        raise ValueError("Unexpected trailing thread data")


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
        stages = read("renderer-stages.csv",
                      "run report_end_s segment interval before_upload_ns upload_ns submit_ns display_ns")
        check_stages(stages, groups, seen)
        if ("player468", "flight") in groups:
            lows = read("renderer-lows.csv",
                        "run segment interval tail_ns record_ns dispatch_ns upload_ns submit_ns display_ns")
            check_lows(lows, groups)
        check_threads(groups)
    return actual


if __name__ == "__main__":
    check()
