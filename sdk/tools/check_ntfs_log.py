#!/usr/bin/env python3
# PROJECT:     Orosi build tools
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Refuse an NTFS image whose $LogFile is open: Orosi mounts such a volume read-only
"""check_ntfs_log.py PARTITION_FILE [OFFSET]

Passes when the $LogFile of the NTFS volume at OFFSET (bytes, default 0) is
unused (both restart pages all 0xFF, as freshly formatted) or both restart
pages say the log was closed (no client in use, or the clean flag set).
Anything else would start as a read-only system volume and stop the boot
with 0xC0000218.
"""
import struct
import sys

LFS_NO_CLIENT = 0xFFFF
LFS_RESTART_AREA_CLEAN = 0x0002
USA_STRIDE = 512


def sectors_per_cluster(value):
    # up to 0x80 the count itself, above that 2^(256 - value) sectors
    return value if value <= 0x80 else 1 << (256 - value)


def file_record_size(value, cluster_size):
    # signed: positive = clusters, negative = 2^-value bytes
    return value * cluster_size if value > 0 else 1 << -value


def fixup(record):
    usa_offset, usa_count = struct.unpack_from("<HH", record, 4)
    usa = record[usa_offset:usa_offset + usa_count * 2]
    for i in range(1, usa_count):
        end = i * USA_STRIDE
        if record[end - 2:end] != usa[0:2]:
            raise ValueError("update sequence mismatch")
        record[end - 2:end] = usa[i * 2:i * 2 + 2]
    return record


def first_lcn(record, attr_offset):
    runs = attr_offset + struct.unpack_from("<H", record, attr_offset + 0x20)[0]
    header = record[runs]
    length_size, offset_size = header & 0x0F, header >> 4
    start = runs + 1 + length_size
    return int.from_bytes(record[start:start + offset_size], "little", signed=True)


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    path = sys.argv[1]
    base = int(sys.argv[2]) if len(sys.argv) == 3 else 0
    with open(path, "rb") as image:
        image.seek(base)
        boot = image.read(512)
        if boot[3:11] != b"NTFS    ":
            sys.exit(f"{path}: no NTFS boot sector at offset {base}")
        sector_size = struct.unpack_from("<H", boot, 11)[0]
        cluster_size = sectors_per_cluster(boot[13]) * sector_size
        record_size = file_record_size(struct.unpack_from("<b", boot, 0x40)[0], cluster_size)
        mft_lcn = struct.unpack_from("<q", boot, 0x30)[0]

        image.seek(base + mft_lcn * cluster_size + 2 * record_size)
        record = fixup(bytearray(image.read(record_size)))
        offset = struct.unpack_from("<H", record, 0x14)[0]
        log_lcn = None
        while offset + 8 <= record_size:
            attr_type, attr_length = struct.unpack_from("<II", record, offset)
            if attr_type == 0xFFFFFFFF or attr_length == 0:
                break
            if attr_type == 0x80 and record[offset + 8]:
                log_lcn = first_lcn(record, offset)
                break
            offset += attr_length
        if log_lcn is None:
            sys.exit(f"{path}: $LogFile has no non-resident data")

        log = base + log_lcn * cluster_size
        image.seek(log)
        head = image.read(512)
        if head == b"\xff" * len(head):
            # unused log: the second restart page must be unused too
            image.seek(log)
            pages = image.read(2 * 4096)
            if pages != b"\xff" * len(pages):
                sys.exit(f"{path}: $LogFile restart page 0 is unused but page 1 is not")
            print(f"{path}: $LogFile unused (all 0xFF): OK")
            return
        if head[:4] != b"RSTR":
            sys.exit(f"{path}: $LogFile restart page 0 is neither unused nor RSTR")
        page_size = struct.unpack_from("<I", head, 0x10)[0]
        for page in range(2):
            image.seek(log + page * page_size)
            data = bytearray(image.read(page_size))
            if data[:4] != b"RSTR":
                sys.exit(f"{path}: $LogFile restart page {page} is not RSTR")
            data = fixup(data)
            area = struct.unpack_from("<H", data, 0x18)[0]
            minor, major = struct.unpack_from("<hh", data, 0x1A)
            in_use, flags = struct.unpack_from("<HH", data, area + 0x0C)
            if in_use != LFS_NO_CLIENT and not (flags & LFS_RESTART_AREA_CLEAN):
                sys.exit(f"{path}: $LogFile {major}.{minor} restart page {page} is open "
                         f"(client in use, not clean): the volume would mount read-only")
        print(f"{path}: $LogFile closed cleanly: OK")


if __name__ == "__main__":
    main()
