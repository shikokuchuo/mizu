#!/usr/bin/env python3

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().with_name("vendor-libmizu.sh")


class VendorLibmizuTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(dir=os.environ.get("PA_SCRATCH_DIR"))
        base = Path(self.temp.name)
        self.package = base / "package"
        self.upstream = base / "upstream"
        (self.package / "tools").mkdir(parents=True)
        shutil.copy2(SCRIPT, self.package / "tools" / SCRIPT.name)
        files = {
            "include/mizu.h": "/* public */\n",
            "include/mizu_ext.h": "/* ext */\n",
            "src/internal.h": "/* internal */\n",
            "src/core.c": "int core(void) { return 0; }\n",
            "tests/interop/cases.txt": "case-one\n",
            "tests/interop/corpus.txt": "corpus-one\n",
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

    def manifest(self):
        return (self.package / "src/vendor/libmizu/VENDOR").read_text()

    def test_clean_checkout_records_fixture_digests(self):
        result = self.vendor()
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest = self.manifest()
        for name in ("cases.txt", "corpus.txt"):
            contents = (self.upstream / "tests/interop" / name).read_bytes()
            digest = hashlib.sha256(contents).hexdigest()
            self.assertIn(
                f"{digest}  tests/testthat/interop-corpus/{name}", manifest
            )
            self.assertEqual(
                (self.package / "tests/testthat/interop-corpus" / name).read_bytes(),
                contents,
            )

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
        self.assertIn(f"commit: {self.ref}-dirty", manifest)
        self.assertIn("dirty-tree: allowed (LIBMIZU_ALLOW_DIRTY=1)", manifest)
        self.assertEqual(
            (self.package / "tests/testthat/interop-corpus/cases.txt").read_text(),
            "case-two\n",
        )


if __name__ == "__main__":
    unittest.main()
