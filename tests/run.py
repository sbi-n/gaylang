#!/usr/bin/env python3
"""Runs every .gay file under tests/cases and compares it with the expectations in its comments.

    // output: text           a line the program prints; all of them, in this order
    // input: text            a line that the program can read; there are no others
    // error: text            a compile error on this line (part of the message)
    // warning: text          a warning on this line
    // runtime error: text    an uncaught runtime error on this line
    // called from: name      the trace of that error goes through this line of the function; all of them, if any

The files under examples only have to compile: some of them wait for a person, and some never end. Those in
examples/embedding need the program around them, which has its own test.

Usage: run.py <gay_lang binary> [--native] [part of a case name]
With --native, all functions run as machine code. The results must be the same.
"""

import pathlib
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

ROOT = pathlib.Path(__file__).parent.parent
CASES = ROOT / "tests" / "cases"
EXAMPLES = ROOT / "examples"
EXPECTATION = re.compile(r"// (output|input|error|warning|runtime error|called from): ?(.*)$")
DIAGNOSTIC = re.compile(r"^(error|warning): (.*)\n +--> .*:(\d+):\d+$", re.MULTILINE)
TRACE = re.compile(r"^  called from .*:(\d+) \((.*)\)$", re.MULTILINE)
RUN_FAILED = 1
TIMEOUT_SECONDS = 60


def read_expectations(path):
    output, lines, diagnostics, calls = [], [], [], []
    for number, line in enumerate(path.read_text("utf-8").splitlines(), 1):
        match = EXPECTATION.search(line)
        if not match:
            continue
        kind, text = match.groups()
        if kind == "output":
            output.append(text)
        elif kind == "input":
            lines.append(text + "\n")
        elif kind == "called from":
            calls.append((number, text))
        else:
            diagnostics.append((kind, number, text))
    return output, "".join(lines), diagnostics, calls


def check(command, path):
    """Returns the differences. An empty list means the case passed."""
    expected_output, given, expected, expected_calls = read_expectations(path)
    try:
        result = subprocess.run([*command, path], input=given, capture_output=True, encoding="utf-8", timeout=TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        return [f"did not finish within {TIMEOUT_SECONDS} seconds"]
    actual = []
    for kind, message, line in DIAGNOSTIC.findall(result.stderr):
        is_runtime = kind == "error" and result.returncode == RUN_FAILED
        actual.append(("runtime error" if is_runtime else kind, int(line), message))

    problems = []
    if result.stdout.splitlines() != expected_output:
        problems.append(f"wrong output\n  expected: {expected_output}\n  actual:   {result.stdout.splitlines()}")
    for kind, line, text in expected:
        found = next((item for item in actual if item[:2] == (kind, line) and text in item[2]), None)
        if found:
            actual.remove(found)
        else:
            problems.append(f"missing {kind} on line {line}: {text}")
    problems += [f"unexpected {kind} on line {line}: {message}" for kind, line, message in actual]

    calls = sorted((int(line), name) for line, name in TRACE.findall(result.stderr))
    if expected_calls and calls != expected_calls:
        problems.append(f"wrong trace\n  expected: {expected_calls}\n  actual:   {calls}")

    should_fail = any(kind != "warning" for kind, _, _ in expected)
    if (result.returncode != 0) != should_fail or result.returncode not in (0, 1, 3):
        problems.append(f"exit code {result.returncode}\n{result.stderr}")
    return problems


def write_large_case(directory):
    """Jumps and constants with numbers of more than 16 bits. The program is too long to be kept as a file."""
    path = pathlib.Path(directory) / "large_function.gay"
    path.write_text("\n".join([
        f"쪼이고 수들 = [{', '.join(map(str, range(70_000)))}]",
        "조이고 합 = 0",
        "조이고 i = 0",
        "앙앙 (i < 4) {",
        *["합 += i; 합 -= 1"] * 20_000,
        "i += 1",
        "}",
        "쪼이고 답 = { 합, 개수: len(수들) }",
        "print(답.합, 답.개수) // output: 40000 70000",
    ]), "utf-8")
    return path


def check_example(binary, path):
    result = subprocess.run([binary, "check", path], capture_output=True, encoding="utf-8", timeout=TIMEOUT_SECONDS)
    return [result.stderr] if result.returncode != 0 or result.stderr else []


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    binary, *options = sys.argv[1:]
    command = [binary, "run"]
    if options and options[0] == "--native":
        command.append(options.pop(0))
    pattern = options[0] if options else ""
    # Files starting with `_` are only imported by other cases.
    cases = [p for p in sorted(CASES.rglob("*.gay")) if not p.name.startswith("_") and pattern in str(p)]
    examples = [p for p in sorted(EXAMPLES.rglob("*.gay")) if p.parent.name != "embedding" and pattern in str(p)]
    with tempfile.TemporaryDirectory() as directory, ThreadPoolExecutor() as pool:
        if not pattern:
            cases.append(write_large_case(directory))
        results = [*pool.map(lambda path: check(command, path), cases),
                   *pool.map(lambda path: check_example(binary, path), examples)]
    failures = 0
    paths = cases + examples
    for path, problems in zip(paths, results):
        if problems:
            failures += 1
            print(f"FAILED {path.relative_to(ROOT) if path.is_relative_to(ROOT) else path.name}")
            for problem in problems:
                print("  " + problem.replace("\n", "\n  "))
    print(f"{len(paths) - failures}/{len(paths)} passed")
    return 1 if failures or not paths else 0


if __name__ == "__main__":
    sys.exit(main())
