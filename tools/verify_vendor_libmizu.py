#!/usr/bin/env python3

import hashlib
from pathlib import Path, PurePosixPath
import re
import sys


DIGEST_LINE = re.compile(r"^([0-9a-f]{64})  (.+)$")
REQUIRED_RECORDS = frozenset(
    {
        "src/vendor/libmizu/internal.h",
        "src/vendor/libmizu/mizu.h",
        "src/vendor/libmizu/mizu_attr.h",
        "src/vendor/libmizu/mizu_ext.h",
        "tests/testthat/interop-corpus/cases.txt",
        "tests/testthat/interop-corpus/corpus.txt",
        "tests/testthat/interop-corpus/attribute-shapes.txt",
        "tests/testthat/interop-corpus/layout.txt",
        "tests/testthat/interop-corpus/policy-parity.txt",
    }
)


def resolve_base(lines, manifest, repo_root):
    base_lines = [line for line in lines if line.startswith("base: ")]
    if not base_lines:
        raise ValueError("missing base record")
    if len(base_lines) != 1:
        raise ValueError("unsafe base record")
    base = PurePosixPath(base_lines[0].removeprefix("base: "))
    if base.is_absolute() or not base.parts:
        raise ValueError("unsafe base record")
    root = manifest.parent.joinpath(*base.parts).resolve()
    if root != repo_root:
        raise ValueError("unsafe base record")
    return root


def resolve_record(record, repo_root):
    path = PurePosixPath(record)
    if path.is_absolute() or not path.parts or ".." in path.parts:
        raise ValueError(f"unsafe manifest path: {record}")
    return repo_root.joinpath(*path.parts)


def display_path(path, repo_root):
    try:
        return path.relative_to(repo_root).as_posix()
    except ValueError:
        return str(path)


def generated_files(repo_root):
    files = set()
    directories = (
        (repo_root / "src/vendor/libmizu", {".c", ".h"}),
        (repo_root / "tests/testthat/interop-corpus", {".txt"}),
    )
    for directory, suffixes in directories:
        if directory.is_dir():
            files.update(
                path
                for path in directory.iterdir()
                if path.is_file() and path.suffix in suffixes
            )
    return files


def main():
    repo_root = Path(__file__).resolve().parent.parent
    manifest = repo_root / "src/vendor/libmizu/VENDOR"
    errors = []

    try:
        lines = manifest.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        print(f"verify-vendor-libmizu: cannot read {manifest}: {exc}", file=sys.stderr)
        return 1

    try:
        repo_root = resolve_base(lines, manifest, repo_root)
    except ValueError as exc:
        print(f"verify-vendor-libmizu: {exc}", file=sys.stderr)
        return 1

    records = {}
    record_paths = {}
    for line in lines:
        match = DIGEST_LINE.fullmatch(line)
        if match is None:
            continue
        expected, record = match.groups()
        if record in records:
            errors.append(f"duplicate manifest entry: {record}")
            continue
        try:
            path = resolve_record(record, repo_root)
        except ValueError as exc:
            errors.append(str(exc))
            continue
        if path in record_paths:
            errors.append(f"duplicate manifest entry: {record}")
            continue
        records[record] = (path, expected)
        record_paths[path] = record

    for record in sorted(REQUIRED_RECORDS - records.keys()):
        errors.append(f"missing manifest entry: {record}")

    for record, (path, expected) in records.items():
        label = display_path(path, repo_root)
        if not path.is_file():
            errors.append(f"missing: {label}")
            continue
        try:
            actual = hashlib.sha256(path.read_bytes()).hexdigest()
        except OSError as exc:
            errors.append(f"unreadable: {label}: {exc}")
            continue
        if actual != expected:
            errors.append(f"modified: {label}")

    for path in sorted(generated_files(repo_root) - record_paths.keys()):
        errors.append(f"unrecorded: {display_path(path, repo_root)}")

    if errors:
        for error in errors:
            print(f"verify-vendor-libmizu: {error}", file=sys.stderr)
        return 1

    print(f"verified {len(records)} vendored libmizu files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
