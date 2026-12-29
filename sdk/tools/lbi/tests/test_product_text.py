#!/usr/bin/env python3
"""
PROJECT:     LiberNT - Leeway Development Works
LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
PURPOSE:     User-visible and debug product text names the system Orosi.
COPYRIGHT:   Copyright 2026 Leeway Open Software

Run:  python3 -I sdk/tools/lbi/tests/test_product_text.py
"""
import os
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))

STALE = (
    ("base/applications/mstsc/win32.c", "LiberNT Remote Desktop"),
    ("base/applications/charmap_new/MainWindow.cpp", "LiberNT Character Map"),
    ("dll/win32/devmgr/devmgmt/MainWindow.cpp", "LiberNT Device Manager"),
    ("base/applications/screensavers/3dtext/settings.c", "LiberNT Rocks"),
    ("base/applications/wordpad/host/include/reactos/version.rc", "LiberNT WordPad (standalone"),
    ("drivers/network/nwifi/nwifi.c", "LiberNT Native WiFi Filter"),
    ("drivers/usb/usbrndis/usbrndis.c", "USBRNDIS: LiberNT USB RNDIS"),
    ("sdk/lib/rtl/acl.c", "LiberNT: Object ACE"),
    ("base/system/services/services.c", "LiberNT Setup currently"),
    ("bootloader/gui/bmui.c", "startup option for LiberNT"),
    ("drivers/bluetooth/bthmini/hci.c", 'BTH_MAX_NAME_SIZE, "LiberNT"'),
    ("drivers/bluetooth/vbthhci/vbthhci.c", "LiberNT Headphones"),
)


class ProductText(unittest.TestCase):
    def test_text_names_orosi(self):
        for rel, literal in STALE:
            with open(os.path.join(ROOT, rel), encoding="utf-8", errors="replace") as f:
                self.assertNotIn(literal, f.read(), rel)

    def test_wordpad_host_version_is_the_nt_version(self):
        with open(os.path.join(ROOT, "base/applications/wordpad/host/include/reactos/version.rc"),
                  encoding="utf-8", errors="replace") as f:
            text = f.read()
        self.assertIn("FILEVERSION 5,2,3790,3959", text)
        self.assertIn("PRODUCTVERSION 5,2,3790,3959", text)

    def test_guest_and_linux_identity(self):
        def read(rel):
            with open(os.path.join(ROOT, rel), encoding="utf-8", errors="replace") as f:
                return f.read()
        self.assertNotIn('L"LiberNT"', read("drivers/base/vmic/vmic.c"))
        self.assertNotIn('"LiberNT", "Desktop"', read("subsystems/linux/lxwayland/lxwayland.c"))
        header = read("subsystems/linux/lxcore/lxcore.h")
        self.assertNotIn("-libernt", header)
        self.assertNotIn("@libernt", header)
        self.assertIn("OROSI_VERSION_STR", header)
        # a long build stage must fail the build, not overflow the uname buffer
        self.assertIn("C_ASSERT(sizeof(LX_KERNEL_UTS_VERSION)", header)
        self.assertIn("C_ASSERT(sizeof(LX_KERNEL_RELEASE)", header)


if __name__ == "__main__":
    unittest.main()
