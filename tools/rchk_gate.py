#!/usr/bin/env python3
"""Fail on package findings in an rchk bcheck log.

The only ignored diagnostics are the three R-internal ``too many states``
lines documented in AGENTS.md. Every ``Function`` report block in the bcheck
section is a package finding; an empty or aborted log is not a clean run.
"""

import re
import sys
from pathlib import Path


SUMMARY = re.compile(r"^Analyzed ([1-9][0-9]*) functions, traversed [0-9]+ states\.$")
TOO_MANY = re.compile(
    r"^ERROR: too many states \(abstraction error\?\) in function (\S+)$"
)
R_INTERNAL = {"strptime_internal", "bcEval_loop", "RunGenCollect"}


def findings(text):
    problems = []
    lines = text.splitlines()
    if not any(SUMMARY.match(line) for line in lines):
        problems.append("no 'Analyzed N functions, traversed N states.' summary")
    in_bcheck = False
    for line in lines:
        if line.startswith("==== rchk bcheck "):
            in_bcheck = True
            continue
        if SUMMARY.match(line):
            in_bcheck = False
            continue
        too_many = TOO_MANY.match(line)
        if too_many:
            if too_many.group(1) not in R_INTERNAL:
                problems.append(f"unexpected analysis-limit diagnostic: {line}")
            continue
        if not in_bcheck:
            continue
        if line.startswith("Function "):
            problems.append(f"package finding block: {line}")
        elif "[UP]" in line or "[PB]" in line:
            problems.append(f"package finding: {line.strip()}")
        elif line.startswith("ERROR:") or line.startswith("  ERROR:"):
            problems.append(f"unexpected bcheck error: {line.strip()}")
    return problems


def main(argv):
    if len(argv) != 2:
        print("usage: python3 tools/rchk_gate.py <rchk.log>", file=sys.stderr)
        return 2
    text = Path(argv[1]).read_text(errors="replace")
    problems = findings(text)
    if problems:
        for problem in problems:
            print(f"rchk gate: {problem}", file=sys.stderr)
        return 1
    summary = next(line for line in text.splitlines() if SUMMARY.match(line))
    print(f"rchk gate: zero package findings ({summary})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
