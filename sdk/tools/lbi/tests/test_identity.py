#!/usr/bin/env python3
"""
PROJECT:     LiberNT - Leeway Development Works
LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
PURPOSE:     The kernel and product identity comes from one generated definition.
COPYRIGHT:   Copyright 2026 Leeway Open Software

Run:  python3 -I sdk/tools/lbi/tests/test_identity.py
"""
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))


def read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8", errors="replace") as f:
        return f.read()


class IdentityDefinition(unittest.TestCase):
    def test_buildno_defines_identity(self):
        text = read("sdk/include/reactos/buildno.h.cmake")
        for name in ("OROSI_ARCH_STR", "OROSI_KERNEL_IDENTITY_STR", "OROSI_KERNEL_IDENTITY_WSTR",
                     "OROSI_KERNEL_IDENTITY_RC", "OROSI_BUILD_TIMESTAMP_STR"):
            self.assertRegex(text, r"#define\s+" + name + r"\b", name)

    def test_identity_shape(self):
        text = read("sdk/include/reactos/version.cmake")
        # empty stage (Release) must not leave a double space or a dangling separator
        self.assertIn("${OROSI_VERSION_STR}${OROSI_STAGE_SUFFIX} - ${OROSI_ARCH}", text)
        self.assertIn('"Orosi NT Kernel - ', text)
        self.assertIn("-dirty", text)
        # a fresh checkout or a touched file must not read as dirty
        self.assertIn("update-index", text)
        self.assertIn("orosi_build_timestamp(", text)




class CrashScreenIdentity(unittest.TestCase):
    def test_build_column_carries_the_stage(self):
        text = read("ntoskrnl/ke/crashpres.c")
        self.assertIn("OROSI_VERSION_WSTR OROSI_STAGE_SUFFIX_WSTR", text)
        # a build label wider than its column falls back to the bare version
        self.assertRegex(text, r"CrBuildLabel\(")

    def test_no_bare_version_is_drawn(self):
        text = read("ntoskrnl/ke/crashpres.c")
        uses = [l for l in text.splitlines() if "OROSI_VERSION_WSTR" in l and "OROSI_STAGE_SUFFIX_WSTR" not in l]
        self.assertEqual(len(uses), 1, uses)  # only the fallback keeps the bare version

@unittest.skipUnless(shutil.which("cmake"), "cmake not available")
class BuildTimestamp(unittest.TestCase):
    def run_rule(self, epoch, source_dir):
        script = os.path.join(ROOT, "sdk", "include", "reactos", "orosi_identity.cmake")
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "t.cmake")
            with open(path, "w") as f:
                f.write('include("%s")\norosi_build_timestamp(T "%s")\nmessage("TS=${T}")\n'
                        % (script.replace("\\", "/"), source_dir.replace("\\", "/")))
            env = dict(os.environ)
            env.pop("SOURCE_DATE_EPOCH", None)
            if epoch is not None:
                env["SOURCE_DATE_EPOCH"] = epoch
            r = subprocess.run(["cmake", "-P", path], env=env, capture_output=True, text=True)
            m = re.search(r"TS=(.*)", r.stderr + r.stdout)
            self.assertIsNotNone(m, r.stderr)
            return m.group(1).strip()

    def test_environment_epoch_wins(self):
        self.assertEqual(self.run_rule("1700000000", ROOT), "2023-11-14 22:13:20Z")

    def test_commit_time_when_unset(self):
        if not os.path.exists(os.path.join(ROOT, ".git")) or not shutil.which("git"):
            self.skipTest("not a git checkout")
        epoch = subprocess.check_output(["git", "show", "-s", "--format=%ct", "HEAD"], cwd=ROOT, text=True).strip()
        self.assertEqual(self.run_rule(None, ROOT), self.run_rule(epoch, ROOT))

    def test_marked_when_not_reproducible(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertTrue(self.run_rule(None, tmp).endswith("(non-reproducible)"))


class IdentityConsumers(unittest.TestCase):
    """The legacy LiberNT <KERNEL_VERSION_STR> product line must be gone."""

    SITES = (
        "ntoskrnl/kd64/kdinit.c",
        "ntoskrnl/kd/kdinfo.c",
        "boot/freeldr/freeldr/arch/i386/i386bug.c",
        "base/applications/drwtsn32/sysinfo.cpp",
    )

    def test_no_legacy_product_line(self):
        for rel in self.SITES:
            text = read(rel)
            self.assertIsNone(re.search(r"LiberNT\s*\"?\s*KERNEL_VERSION_STR", text), rel)
            self.assertNotIn("KERNEL_VERSION_STR", text, rel)

    def test_kdinfo_keeps_os_key_and_adds_identity(self):
        text = read("ntoskrnl/kd/kdinfo.c")
        self.assertIn('"os=Orosi %s\\nidentity=%s\\n', text)
        self.assertIn("OROSI_VERSION_STR, OROSI_KERNEL_IDENTITY_STR", text)
        self.assertIn("KERNEL_VERSION_COMMIT_HASH OROSI_COMMIT_SUFFIX_STR", text)

    def test_sites_use_identity(self):
        for rel in self.SITES:
            self.assertIn("OROSI_KERNEL_IDENTITY_", read(rel), rel)


if __name__ == "__main__":
    unittest.main()
