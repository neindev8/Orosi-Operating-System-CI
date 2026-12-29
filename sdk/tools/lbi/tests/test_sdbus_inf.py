#!/usr/bin/env python3
"""
PROJECT:     LiberNT - Leeway Development Works
LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
PURPOSE:     sdbus.inf binds only controllers that are SDHCI hosts.
COPYRIGHT:   Copyright 2026 Leeway Open Software

Run:  python3 -I sdk/tools/lbi/tests/test_sdbus_inf.py
"""
import os
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))

# Realtek PCIe card readers: a proprietary register file and PCI class FF00, not SDHCI hosts.
# The Realtek package (10.0.26100.21374) binds 5227, 522A and 525A as PCI\VEN_10EC&DEV_xxxx&CC_FF00;
# it does not list 5209 or 5229.
REALTEK_CARD_READERS = ("5209", "5227", "5229", "522A", "525A")


class SdbusInf(unittest.TestCase):
    def test_realtek_card_readers_are_not_bound(self):
        with open(os.path.join(ROOT, "drivers", "bus", "sd", "sdbus.inf"), encoding="utf-8",
                  errors="replace") as f:
            text = f.read().upper()
        for dev in REALTEK_CARD_READERS:
            self.assertNotIn("VEN_10EC&DEV_" + dev, text, dev)


if __name__ == "__main__":
    unittest.main()
