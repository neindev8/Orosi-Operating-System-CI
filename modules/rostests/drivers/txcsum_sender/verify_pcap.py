#!/usr/bin/env python3
# PROJECT:     LiberNT kernel-mode tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Checks the TCP/UDP checksums on frames sent by txcsum_sender, from a
#              capture taken outside the guest, with its own checksum arithmetic
# COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
"""Usage: verify_pcap.py capture.pcap [--source-port-min 40000]

Reads a classic pcap file (little or big endian, microsecond or nanosecond).
For each IPv4 TCP/UDP frame from 10.0.2.15 to 10.0.2.2, or IPv6 frame from
fd00::f to fd00::2, port 9, prints the
checksum the frame carries and the checksum it should carry, and exits 1 if
any frame carries the wrong one. A UDP checksum of 0 is reported as 'none'.
"""
import struct
import sys


def fold(total):
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return total


def ones_sum(data):
    if len(data) & 1:
        data += b"\0"
    return sum(struct.unpack(">%dH" % (len(data) // 2), data))


def frames(path):
    with open(path, "rb") as f:
        head = f.read(24)
        magic = struct.unpack("<I", head[:4])[0]
        endian = "<" if magic in (0xA1B2C3D4, 0xA1B23C4D) else ">"
        while True:
            rec = f.read(16)
            if len(rec) < 16:
                return
            incl = struct.unpack(endian + "IIII", rec)[2]
            yield f.read(incl)


def check(frame):
    if len(frame) < 54:
        return None
    ether = frame[12:14]
    if ether == b"\x08\x00":
        ip = frame[14:]
        ihl = (ip[0] & 0xF) * 4
        proto = ip[9]
        if proto not in (6, 17) or ip[12:20] != bytes([10, 0, 2, 15, 10, 0, 2, 2]):
            return None
        total = struct.unpack(">H", ip[2:4])[0]
        l4 = ip[ihl:total]
        addrs = ip[12:20]
        ip_ok = fold(ones_sum(ip[:ihl])) == 0xFFFF
        fam = "v4"
    elif ether == b"\x86\xdd":
        ip = frame[14:]
        proto = ip[6]
        if proto not in (6, 17) or ip[8] != 0xFD or ip[24] != 0xFD:
            return None
        plen = struct.unpack(">H", ip[4:6])[0]
        l4 = ip[40:40 + plen]
        addrs = ip[8:40]
        ip_ok = True
        fam = "v6"
    else:
        return None
    if len(l4) < 8 or struct.unpack(">H", l4[2:4])[0] != 9:
        return None
    off = 16 if proto == 6 else 6
    carried = struct.unpack(">H", l4[off:off + 2])[0]
    zeroed = l4[:off] + b"\0\0" + l4[off + 2:]
    pseudo = addrs + (struct.pack(">I", len(l4)) + bytes([0, 0, 0, proto]) if fam == "v6"
                      else bytes([0, proto]) + struct.pack(">H", len(l4)))
    want = (~fold(ones_sum(pseudo) + ones_sum(zeroed))) & 0xFFFF
    if proto == 17 and want == 0:
        want = 0xFFFF
    ok = carried == want
    return (fam + ("tcp" if proto == 6 else "udp"), struct.unpack(">H", l4[:2])[0], carried, want, ok, ip_ok)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    bad = seen = 0
    for frame in frames(sys.argv[1]):
        r = check(frame)
        if not r:
            continue
        seen += 1
        name, sport, carried, want, ok, ip_ok = r
        shown = "none" if name.endswith("udp") and carried == 0 else "%04x" % carried
        print("%s sport=%d carried=%s expected=%04x %s ip=%s" %
              (name, sport, shown, want, "OK" if ok else "WRONG", "ok" if ip_ok else "BAD"))
        bad += (not ok) or (not ip_ok)
    print("frames=%d wrong=%d" % (seen, bad))
    return 1 if bad or not seen else 0


sys.exit(main())
