"""Checks galaxy_merge_program_lists against the shipped program list."""
import pathlib
import subprocess
import sys
import tempfile

HEADER = "# galaxy program list 1\n"


def entries(path):
    return [line for line in path.read_text().splitlines() if line and not line.startswith("#")]


def merge(tool, shipped, *recorded):
    result = subprocess.run([tool, str(shipped), *map(str, recorded)], capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit(f"merge failed: {result.stderr}")
    return result.stdout


def main():
    tool, shipped_list = sys.argv[1], pathlib.Path(sys.argv[2])
    full = entries(shipped_list)
    with tempfile.TemporaryDirectory() as directory:
        work = pathlib.Path(directory)
        shipped = work / "shipped.list"
        shipped.write_text(HEADER + "\n".join(full[:50]) + "\n")
        recorded = work / "recorded.list"
        recorded.write_text(HEADER + "\n".join(full) + "\n0 1 2\n")

        report = merge(tool, shipped, recorded)
        merged = entries(shipped)
        if merged[:50] != full[:50]:
            sys.exit("the shipped entries changed")
        if len(merged) <= 50 or not set(merged) <= set(full):
            sys.exit(f"unexpected merge result: {len(merged)} entries\n{report}")
        if ", 1 unusable," not in report:
            sys.exit(f"unusable entries not reported:\n{report}")

        again = merge(tool, shipped, recorded)
        if entries(shipped) != merged or "(0 added)" not in again:
            sys.exit(f"a second merge changed the list:\n{again}")

        unrelated = work / "notes.txt"
        unrelated.write_text("hello\n")
        if "0 entries" not in merge(tool, shipped, unrelated) or entries(shipped) != merged:
            sys.exit("a file without a program list header changed the list")


main()
