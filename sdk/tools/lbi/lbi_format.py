#!/usr/bin/env python3
"""
PROJECT:     LiberNT - Leeway Development Works
LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
PURPOSE:     Leeway Build Identity (LBI) label grammar: format, parse, digest.
COPYRIGHT:   Copyright 2026 Leeway Open Software

WS-B prototype (shared/libernt/lbi/WS-B-LBI-SPEC.md, section 3). This module is
the single definition of the label grammar; the CMake generator, the allocator,
the tests and any diagnostic parser must agree with it.

    label    = seq "." rev "." arch type "." channel "." stamp
    seq      = 1*7DIGIT             ; never 0 in an allocated label
    rev      = 1*5DIGIT             ; servicing revision, 0 = fresh build
    arch     = "amd64" / "x86" / "arm64" / "riscv64" / "ppc"
    type     = "fre" / "chk"
    channel  = LOALPHA *31( LOALPHA / DIGIT / "_" )
    stamp    = 6DIGIT "-" 4DIGIT    ; yymmdd-hhmm, UTC

    lab        = 1*32( LOALPHA / DIGIT / "_" )  ; OROSI_BUILD_LAB, else the channel
    version    = 1*10DIGIT 3( "." 1*10DIGIT )   ; OROSI_VERSION_STR, 5.0.<cut>
    buildlab   = 1*10DIGIT "." lab "." stamp    ; NT BuildLab shape, first number of the cut
    buildlabex = version "." arch type "." lab "." stamp   ; NT BuildLabEx shape
    buildlablbi = label                         ; registry BuildLabLbi

An unallocated build has the lab "unallocated" and the configure time as stamp
in BuildLab/BuildLabEx, and the bare word "unallocated" as label.
"""
import hashlib
import json
import re

ARCHES = ("amd64", "x86", "arm64", "riscv64", "ppc")
TYPES = ("fre", "chk")
CHANNELS = ("ldw_dev", "ldw_ci", "ldw_lab", "ldw_rel")
UNALLOCATED = "unallocated"

_LABEL_RE = re.compile(
    r"^(?P<seq>\d{1,7})\.(?P<rev>\d{1,5})\."
    r"(?P<arch>amd64|x86|arm64|riscv64|ppc)(?P<type>fre|chk)\."
    r"(?P<channel>[a-z][a-z0-9_]{0,31})\."
    r"(?P<stamp>\d{6}-\d{4})$")
_BUILDLAB_RE = re.compile(
    r"^(?P<number>\d{1,10})\.(?P<lab>[a-z0-9_]{1,32})\.(?P<stamp>\d{6}-\d{4})$")
_BUILDLABEX_RE = re.compile(
    r"^(?P<version>\d{1,10}(?:\.\d{1,10}){3})\."
    r"(?P<arch>amd64|x86|arm64|riscv64|ppc)(?P<type>fre|chk)\."
    r"(?P<lab>[a-z0-9_]{1,32})\.(?P<stamp>\d{6}-\d{4})$")
_LAB_RE = re.compile(r"^[a-z0-9_]{1,32}$")
_VERSION_RE = re.compile(r"^\d{1,10}(?:\.\d{1,10}){3}$")
_STAMP_RE = re.compile(r"^(\d{2})(\d{2})(\d{2})-(\d{2})(\d{2})$")


class LbiFormatError(ValueError):
    pass


def validate_fields(seq, rev, arch, btype, channel, stamp):
    if not (isinstance(seq, int) and 0 <= seq <= 9999999):
        raise LbiFormatError("sequence out of range: %r" % (seq,))
    if not (isinstance(rev, int) and 0 <= rev <= 99999):
        raise LbiFormatError("revision out of range: %r" % (rev,))
    if arch not in ARCHES:
        raise LbiFormatError("unknown arch: %r" % (arch,))
    if btype not in TYPES:
        raise LbiFormatError("unknown build type: %r" % (btype,))
    if not re.match(r"^[a-z][a-z0-9_]{0,31}$", channel or ""):
        raise LbiFormatError("bad channel: %r" % (channel,))
    m = _STAMP_RE.match(stamp or "")
    if not m:
        raise LbiFormatError("bad stamp: %r" % (stamp,))
    mo, d, h, mi = int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5))
    if not (1 <= mo <= 12 and 1 <= d <= 31 and h <= 23 and mi <= 59):
        raise LbiFormatError("stamp is not a date: %r" % (stamp,))


def format_label(seq, rev, arch, btype, channel, stamp):
    """BuildLabEx-shaped LBI label, e.g. 1042.1.amd64fre.ldw_dev.261107-0207"""
    validate_fields(seq, rev, arch, btype, channel, stamp)
    return "%d.%d.%s%s.%s.%s" % (seq, rev, arch, btype, channel, stamp)


def validate_lab(lab):
    if not _LAB_RE.match(lab or ""):
        raise LbiFormatError("bad lab: %r" % (lab,))


def format_buildlab(number, lab, stamp):
    """BuildLab-shaped string, e.g. 1062.leeway_main.261228-2330"""
    if not (isinstance(number, int) and 0 <= number <= 9999999999):
        raise LbiFormatError("build number out of range: %r" % (number,))
    validate_lab(lab)
    validate_fields(0, 0, ARCHES[0], TYPES[0], "a", stamp)
    return "%d.%s.%s" % (number, lab, stamp)


def format_buildlabex(version, arch, btype, lab, stamp):
    """BuildLabEx-shaped string, e.g. 5.0.1062.30.amd64fre.leeway_main.261228-2330"""
    if not _VERSION_RE.match(version or ""):
        raise LbiFormatError("bad version: %r" % (version,))
    validate_lab(lab)
    validate_fields(0, 0, arch, btype, "a", stamp)
    return "%s.%s%s.%s.%s" % (version, arch, btype, lab, stamp)


def parse_label(text):
    m = _LABEL_RE.match(text or "")
    if not m:
        raise LbiFormatError("not an LBI label: %r" % (text,))
    f = m.groupdict()
    out = {"sequence": int(f["seq"]), "revision": int(f["rev"]), "arch": f["arch"],
           "type": f["type"], "channel": f["channel"], "stamp": f["stamp"]}
    validate_fields(out["sequence"], out["revision"], out["arch"], out["type"], out["channel"], out["stamp"])
    out["known_channel"] = out["channel"] in CHANNELS
    return out


def validate_channel(channel):
    """Allocation-time rule (owner decision 2026-11-07): only the four Leeway
    channels can be allocated. The grammar stays wider so parsers keep working
    on labels from other channels."""
    if channel not in CHANNELS:
        raise LbiFormatError("channel %r is not one of %s" % (channel, "/".join(CHANNELS)))


def parse_buildlab(text):
    m = _BUILDLAB_RE.match(text or "")
    if not m:
        raise LbiFormatError("not an LBI BuildLab: %r" % (text,))
    validate_fields(0, 0, ARCHES[0], TYPES[0], "a", m.group("stamp"))
    return {"number": int(m.group("number")), "lab": m.group("lab"), "stamp": m.group("stamp")}


def parse_buildlabex(text):
    m = _BUILDLABEX_RE.match(text or "")
    if not m:
        raise LbiFormatError("not an LBI BuildLabEx: %r" % (text,))
    validate_fields(0, 0, m.group("arch"), m.group("type"), "a", m.group("stamp"))
    return {"version": m.group("version"), "arch": m.group("arch"), "type": m.group("type"),
            "lab": m.group("lab"), "stamp": m.group("stamp")}


def stamp_from_iso(iso_utc):
    """'2026-11-07T02:07:00Z' -> '261107-0207'"""
    m = re.match(r"^(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2})(?::\d{2})?Z$", iso_utc or "")
    if not m:
        raise LbiFormatError("timestamp must be ISO-8601 UTC with Z: %r" % (iso_utc,))
    return "%s%s%s-%s%s" % (m.group(1)[2:], m.group(2), m.group(3), m.group(4), m.group(5))


def inputs_digest(source_commit, source_dirty, arch, btype, channel,
                  toolchain_id, toolchain_version, config_items, manifest_schema):
    """
    Reproducible-inputs digest (spec section 4): identical inputs give the same
    digest on every attempt; the attempt id and sequence never enter it.
    config_items: iterable of 'KEY=VALUE' strings (sorted here).
    Returns the full sha256 hex; consumers show the first 16 characters.
    """
    canon = {
        "v": 1,
        "source_commit": source_commit,
        "source_dirty": bool(source_dirty),
        "arch": arch, "type": btype, "channel": channel,
        "toolchain": [toolchain_id, toolchain_version],
        "config": sorted(set(config_items or [])),
        "manifest_schema": manifest_schema,
    }
    blob = json.dumps(canon, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(blob).hexdigest()


def canonical_record(rec):
    """Canonical JSON text of an LBI record (stable key order, LF)."""
    return json.dumps(rec, sort_keys=True, indent=2) + "\n"
