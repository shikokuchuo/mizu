#!/usr/bin/env python3
from pathlib import Path
import re
import sys

SRC = Path(__file__).resolve().parents[1] / "src"
MAKEVARS = (SRC / "Makevars", SRC / "Makevars.win")


def assignment(text, name):
    match = re.search(rf"(?ms)^{re.escape(name)}\s*=\s*(.*?)(?=\n\s*\n)", text)
    if match is None:
        raise ValueError(f"missing {name} assignment")
    return " ".join(match.group(1).replace("\\", " ").split())


def prerequisites(text):
    match = re.search(r"(?ms)^\$\(OBJECTS\):\s*(.*?)(?=\n\s*\n)", text)
    if match is None:
        raise ValueError("missing $(OBJECTS) prerequisites")
    return set(match.group(1).replace("\\", " ").split())


def main():
    texts = [path.read_text() for path in MAKEVARS]
    objects = [assignment(text, "OBJECTS") for text in texts]
    if objects[0] != objects[1]:
        print("Makevars OBJECTS lists differ", file=sys.stderr)
        return 1

    required = set()
    for path in SRC.rglob("*"):
        if path.suffix not in {".c", ".h"}:
            continue
        for include in re.findall(r'(?m)^\s*#\s*include\s+"([^"]+)"', path.read_text()):
            candidate = path.parent / include
            if not candidate.exists():
                candidate = SRC / include
            if not candidate.exists():
                matches = list(SRC.rglob(Path(include).name))
                if len(matches) != 1:
                    print(f"cannot resolve {include} in {path}", file=sys.stderr)
                    return 1
                candidate = matches[0]
            required.add(candidate.resolve().relative_to(SRC).as_posix())

    failed = False
    for path, text in zip(MAKEVARS, texts):
        missing = sorted(required - prerequisites(text))
        if missing:
            failed = True
            print(f"{path.name}: missing header prerequisites: {', '.join(missing)}", file=sys.stderr)
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
