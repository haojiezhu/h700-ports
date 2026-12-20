#!/usr/bin/env python3
"""Compile each Petari native candidate independently; never link PPC fallbacks."""
import argparse
import collections
import concurrent.futures
import hashlib
import json
from pathlib import Path
import re
import subprocess


def category(path):
    family = path.parts[1]
    if family in ("Game", "JSystem", "nw4r", "RVLFaceLib"):
        return family
    if family == "RVL_SDK":
        return "platform-replacement"
    return "compiler-runtime-excluded"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tree", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--flag", action="append", default=[])
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--mode", choices=("syntax", "object"), default="syntax")
    args = parser.parse_args()
    tree = args.tree.resolve()
    versions = ("RMGJ01", "RMGE01", "RMGP01", "RMGK01")
    lock = Path(__file__).resolve().parents[2] / "third_party/petari.lock.json"
    region = json.loads(lock.read_text())["region"]
    if region not in versions:
        parser.error(f"Unsupported pinned region: {region}")
    region_flags = [f"-D{name}={i}" for i, name in enumerate(versions)] + [f"-DVERSION={region}"]
    includes = [tree / "include"] + [
        tree / "libs" / name / "include"
        for name in ("JSystem", "RVL_SDK", "nw4r", "RVLFaceLib", "Runtime")
    ]
    sources = sorted(p.relative_to(tree) for p in (tree / "src").rglob("*")
                     if p.suffix in (".c", ".cpp", ".s", ".S"))
    excluded = [str(p) for p in sources if category(p) in
                ("platform-replacement", "compiler-runtime-excluded")]
    candidates = [p for p in sources if str(p) not in excluded]

    def compile_one(path):
        cpp = path.suffix == ".cpp"
        command = [args.cxx if cpp else args.cc,
                   "-std=c++17" if cpp else "-std=c11",
                   "-ferror-limit=4", "-fsigned-char"]
        command += (["-fsyntax-only"] if args.mode == "syntax" else ["-c", "-o", "/dev/null"])
        if cpp:
            command.append("-Wno-register")
        command += region_flags + args.flag
        command += [part for inc in includes for part in ("-I", str(inc))]
        command.append(str(tree / path))
        try:
            result = subprocess.run(command, capture_output=True, text=True,
                                    errors="replace", timeout=30)
            errors = re.findall(r"(?:fatal )?error: (.+)", result.stderr)
            return {"source": str(path), "category": category(path),
                    "exit_code": result.returncode,
                    "first_error": errors[0] if errors else None,
                    "diagnostics": result.stderr[-12000:]}
        except subprocess.TimeoutExpired:
            return {"source": str(path), "category": category(path),
                    "exit_code": None, "first_error": "compile timed out"}

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results = list(pool.map(compile_one, candidates))
    groups = {}
    for name in sorted(set(r["category"] for r in results)):
        subset = [r for r in results if r["category"] == name]
        groups[name] = {"total": len(subset),
                        "passed": sum(r["exit_code"] == 0 for r in subset)}
    headers = sorted(p for inc in includes for p in inc.rglob("*") if p.is_file())
    report = {"tree": str(tree), "mode": args.mode, "flags": region_flags + args.flag,
              "header_digest": hashlib.sha256("".join(
                  str(p.relative_to(tree)) + hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in headers).encode()).hexdigest(),
              "compiler": subprocess.check_output([args.cxx, "--version"], text=True),
              "source_digest": hashlib.sha256("".join(
                  str(p) + hashlib.sha256((tree / p).read_bytes()).hexdigest()
                  for p in sources).encode()).hexdigest(),
              "coverage": groups, "excluded": excluded,
              "first_errors": collections.Counter(r["first_error"] for r in results
                                                   if r["exit_code"] != 0),
              "results": results}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({"coverage": groups, "excluded": len(excluded),
                      "first_errors": report["first_errors"]}, indent=2))


if __name__ == "__main__":
    main()
