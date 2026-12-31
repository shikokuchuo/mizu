#!/usr/bin/env python3

import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().with_name("vendor-libmizu.sh")
VERIFIER = Path(__file__).resolve().with_name("verify_vendor_libmizu.py")
STRIPPER = Path(__file__).resolve().with_name("strip_c_comments.py")

sys.path.insert(0, str(STRIPPER.parent))
from strip_c_comments import strip  # noqa: E402


class StripCommentsTests(unittest.TestCase):
    def test_removes_comments_and_keeps_line_numbers(self):
        source = (
            "/* head\n"
            " * more */\n"
            "int a; // tail\n"
            "int/* gap */b;\n"
            "// spliced \\\n"
            "still comment\n"
            "int c;\n"
        )
        self.assertEqual(strip(source), "\n\nint a;\nint b;\n\n\nint c;\n")

    def test_keeps_comment_markers_inside_literals(self):
        source = (
            'const char *s = "// not /* a */ comment \\" //";\n'
            "char q = '\"'; /* gone */\n"
            "char r = '\\''; // gone\n"
        )
        self.assertEqual(
            strip(source),
            'const char *s = "// not /* a */ comment \\" //";\n'
            "char q = '\"';\n"
            "char r = '\\'';\n",
        )

    def test_keeps_macro_continuations(self):
        source = (
            "#define F(x) \\\n"
            "  do { /* body */ \\\n"
            "    g(x); \\\n"
            "  } while (0)\n"
            "#define G 1 \\ \n"
            "int d;\n"
        )
        self.assertEqual(
            strip(source),
            "#define F(x) \\\n"
            "  do {   \\\n"
            "    g(x); \\\n"
            "  } while (0)\n"
            "#define G 1 \\ \n"
            "int d;\n",
        )

    def test_is_idempotent(self):
        source = "int a; /* one */ // two\n/* three\n */ int b;\n"
        self.assertEqual(strip(strip(source)), strip(source))


class VendorLibmizuTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(dir=os.environ.get("PA_SCRATCH_DIR"))
        base = Path(self.temp.name)
        self.package = base / "package"
        self.upstream = base / "upstream"
        (self.package / "tools").mkdir(parents=True)
        shutil.copy2(SCRIPT, self.package / "tools" / SCRIPT.name)
        shutil.copy2(VERIFIER, self.package / "tools" / VERIFIER.name)
        shutil.copy2(STRIPPER, self.package / "tools" / STRIPPER.name)
        files = {
            "include/mizu.h": "/* public */\n",
            "include/mizu_ext.h": "/* ext */\n",
            "src/internal.h": "/* internal */\n",
            "src/mizu_attr.h": "/* shared attributes */\n#define MIZU_ATTR 1 // one\n",
            "src/core.c": "int core(void) { return 0; }\n",
            "tests/interop/cases.txt": "case-one\n",
            "tests/interop/corpus.txt": "corpus-one\n",
            "tests/interop/attribute-shapes.txt": "attribute-one\n",
            "tests/interop/layout.txt": "layout-one\n",
            "tests/interop/policy-parity.txt": "policy-one\n",
        }
        for name, contents in files.items():
            path = self.upstream / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(contents)
        self.git("init", "-q", ".")
        self.git("config", "user.email", "test@example.com")
        self.git("config", "user.name", "Test")
        self.git("add", ".")
        self.git("commit", "-q", "-m", "fixture")
        self.ref = self.git("rev-parse", "HEAD").stdout.strip()

    def tearDown(self):
        self.temp.cleanup()

    def git(self, *args):
        return subprocess.run(
            ["git", "-C", str(self.upstream), *args],
            check=True,
            capture_output=True,
            text=True,
        )

    def vendor(self, ref=None, allow_dirty=False):
        env = os.environ.copy()
        env["LIBMIZU_SRC"] = str(self.upstream)
        if allow_dirty:
            env["LIBMIZU_ALLOW_DIRTY"] = "1"
        return subprocess.run(
            ["bash", str(self.package / "tools" / SCRIPT.name), ref or self.ref],
            env=env,
            capture_output=True,
            text=True,
        )

    def verify(self, cwd):
        return subprocess.run(
            [sys.executable, str(self.package / "tools" / VERIFIER.name)],
            cwd=cwd,
            capture_output=True,
            text=True,
        )

    def manifest(self):
        return (self.package / "src/vendor/libmizu/VENDOR").read_text()

    def test_strips_mizu_attr_and_records_digest(self):
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        copied = self.package / "src/vendor/libmizu/mizu_attr.h"
        contents = b"\n#define MIZU_ATTR 1\n"
        self.assertEqual(copied.read_bytes(), contents)
        digest = hashlib.sha256(contents).hexdigest()
        self.assertIn(
            f"{digest}  src/vendor/libmizu/mizu_attr.h", self.manifest()
        )
        self.assertIn("base: ../../..", self.manifest())
        self.assertIn("form: comments stripped", self.manifest())

    def test_verifier_works_inside_and_outside_repository_cwd(self):
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        for cwd in (self.package, Path(self.temp.name)):
            with self.subTest(cwd=cwd):
                result = self.verify(cwd)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("verified 10 vendored libmizu files", result.stdout)

    def test_verifier_rejects_missing_or_unsafe_base(self):
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest_path = self.package / "src/vendor/libmizu/VENDOR"
        original = self.manifest()
        for replacement, message in (
            ("", "missing base record"),
            ("base: /tmp\n", "unsafe base record"),
            ("base: ../../\n", "unsafe base record"),
        ):
            with self.subTest(replacement=replacement):
                manifest_path.write_text(
                    original.replace("base: ../../..\n", replacement)
                )
                result = self.verify(Path(self.temp.name))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(message, result.stderr)

    def test_verifier_detects_duplicate_manifest_entry(self):
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest_path = self.package / "src/vendor/libmizu/VENDOR"
        duplicate = next(
            line
            for line in self.manifest().splitlines()
            if line.endswith("  src/vendor/libmizu/core.c")
        )
        manifest_path.write_text(self.manifest() + duplicate + "\n")
        result = self.verify(Path(self.temp.name))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(
            "duplicate manifest entry: src/vendor/libmizu/core.c", result.stderr
        )

    def test_verifier_detects_modified_generated_file(self):
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        target = self.package / "src/vendor/libmizu/core.c"
        target.write_text("int core(void) { return 1; }\n")
        result = self.verify(Path(self.temp.name))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("modified: src/vendor/libmizu/core.c", result.stderr)

    def test_verifier_detects_missing_generated_file(self):
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        target = self.package / "tests/testthat/interop-corpus/corpus.txt"
        target.unlink()
        result = self.verify(Path(self.temp.name))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(
            "missing: tests/testthat/interop-corpus/corpus.txt", result.stderr
        )

    def test_verifier_detects_unrecorded_generated_files(self):
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        (self.package / "src/vendor/libmizu/extra.c").write_text("int extra;\n")
        (self.package / "tests/testthat/interop-corpus/extra.txt").write_text(
            "extra\n"
        )
        result = self.verify(Path(self.temp.name))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unrecorded: src/vendor/libmizu/extra.c", result.stderr)
        self.assertIn(
            "unrecorded: tests/testthat/interop-corpus/extra.txt", result.stderr
        )

    def test_clean_checkout_records_fixture_digests(self):
        fixtures = self.package / "tests/testthat/interop-corpus"
        fixtures.mkdir(parents=True)
        (fixtures / "stale.txt").write_text("stale\n")
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest = self.manifest()
        for name in (
            "cases.txt",
            "corpus.txt",
            "attribute-shapes.txt",
            "layout.txt",
            "policy-parity.txt",
        ):
            contents = (self.upstream / "tests/interop" / name).read_bytes()
            digest = hashlib.sha256(contents).hexdigest()
            self.assertIn(
                f"{digest}  tests/testthat/interop-corpus/{name}", manifest
            )
            self.assertEqual((fixtures / name).read_bytes(), contents)
        self.assertFalse((fixtures / "stale.txt").exists())

    def test_local_checkout_must_match_requested_ref(self):
        (self.upstream / "src/core.c").write_text("int core(void) { return 1; }\n")
        self.git("add", ".")
        self.git("commit", "-q", "-m", "advance")
        result = self.vendor()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("does not match requested ref", result.stderr)
        self.assertFalse((self.package / "src/vendor/libmizu/VENDOR").exists())

    def test_dirty_checkout_requires_explicit_opt_in(self):
        (self.upstream / "tests/interop/cases.txt").write_text("case-two\n")
        result = self.vendor()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("dirty", result.stderr)
        self.assertFalse((self.package / "src/vendor/libmizu/VENDOR").exists())

        result = self.vendor(allow_dirty=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest = self.manifest()
        digest_lines = [
            line
            for line in manifest.splitlines()
            if re.fullmatch(r"[0-9a-f]{64}  .+", line)
        ]
        content_digest = hashlib.sha256(
            ("\n".join(digest_lines) + "\n").encode()
        ).hexdigest()
        commit = next(
            line for line in manifest.splitlines() if line.startswith("commit: ")
        )
        self.assertEqual(commit, f"commit: {self.ref}-dirty-{content_digest}")
        self.assertIn("dirty-tree: allowed (LIBMIZU_ALLOW_DIRTY=1)", manifest)
        self.assertEqual(
            (self.package / "tests/testthat/interop-corpus/cases.txt").read_text(),
            "case-two\n",
        )

        (self.upstream / "tests/interop/cases.txt").write_text("case-three\n")
        result = self.vendor(allow_dirty=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        changed = next(
            line
            for line in self.manifest().splitlines()
            if line.startswith("commit: ")
        )
        self.assertNotEqual(changed, commit)
        self.assertRegex(changed, rf"-dirty-[0-9a-f]{{64}}$")


if __name__ == "__main__":
    unittest.main()
