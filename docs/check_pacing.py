"""Report consecutive late frames in the H700 ports and Halo 2 benchmark CSVs."""
import argparse
import csv
from pathlib import Path
from typing import NamedTuple


class Span(NamedTuple):
    segment: int = 0
    first: int = 0
    frames: int = 0
    ns: int = 0


class Pacing(NamedTuple):
    frames: int
    late: int
    slow: Span
    steady: Span


def pacing(groups, fps):
    """Find the longest elapsed runs on either side of the deadline, per continuous segment."""
    if not isinstance(fps, int) or fps <= 0:
        raise ValueError("The frame rate must be a positive integer")
    best = [Span(), Span()]
    count = late = 0
    for segment, gaps in enumerate(groups, 1):
        current = Span()
        state = None
        for number, ns in enumerate(gaps, 1):
            if not isinstance(ns, int) or ns <= 0:
                raise ValueError("Frame times must be positive integer nanoseconds")
            missed = ns * fps > 1_000_000_000
            count += 1
            late += missed
            if state != missed:
                state = missed
                current = Span(segment, number)
            current = Span(segment, current.first, current.frames + 1, current.ns + ns)
            if current.ns > best[state].ns:
                best[state] = current
        if state is None:
            raise ValueError("Empty segment")
    if not count:
        raise ValueError("Missing measurements")
    return Pacing(count, late, best[1], best[0])


def groups_from_csv(stream):
    table = csv.reader(stream)
    if next(table, []) != "run section segment interval elapsed_ns".split():
        raise ValueError("Unexpected frame table header")
    grouped = {}
    for run, section, segment, interval, duration in table:
        groups = grouped.setdefault((run, section), [])
        part, index, ns = map(int, (segment, interval, duration))
        if part == len(groups) + 1:
            groups.append([])
        if (not run or not section or ns < 1 or part <= 0 or part != len(groups)
                or index != len(groups[-1]) + 1):
            raise ValueError(f"Invalid frame at line {table.line_num}")
        groups[-1].append(ns)
    if not grouped:
        raise ValueError("Empty frame table")
    return grouped


def describe(span):
    if not span.frames:
        return "none"
    end = span.first + span.frames - 1
    return f"{span.ns / 1e9:.3f} s (segment {span.segment}, frames {span.first}-{end})"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", nargs="*", help="Run labels from the CSV, defaults to all")
    parser.add_argument("--csv", type=Path, default=Path(__file__).with_name("renderer-gaps.csv"))
    parser.add_argument("--fps", type=int, default=30)
    args = parser.parse_args()
    if args.fps <= 0:
        parser.error("Use a positive integer frame rate")
    with args.csv.open(encoding="ascii", newline="") as stream:
        data = groups_from_csv(stream)
    unknown = set(args.runs) - {name for name, section in data}
    if unknown:
        parser.error("Unknown run " + ", ".join(sorted(unknown)))
    for (name, section), groups in data.items():
        if not args.runs or name in args.runs:
            score = pacing(groups, args.fps)
            print(f"{name} {section} at {args.fps} fps missed {score.late}/{score.frames} deadlines, "
                  f"longest late stretch {describe(score.slow)}, longest on time {describe(score.steady)}")


if __name__ == "__main__":
    main()
