/*
 * PROJECT:     Orosi NTFS library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Change stamps that keep a block read earlier from replacing newer cached bytes
 */

#pragma once

#define NTFS_CACHE_STAMP_SETS 2048

typedef struct _NTFS_CACHE_STAMPS
{
    unsigned long long Seq;
    unsigned long long Set[NTFS_CACHE_STAMP_SETS];
} NTFS_CACHE_STAMPS;

/* A block took new bytes (cached or written straight to the device). */
static inline void
NtfsCacheStampNote(NTFS_CACHE_STAMPS* Stamps, unsigned long long Block)
{
    Stamps->Set[Block & (NTFS_CACHE_STAMP_SETS - 1)] = ++Stamps->Seq;
}

/* Taken before a block is read from the device for the cache. */
static inline unsigned long long
NtfsCacheStampSnapshot(const NTFS_CACHE_STAMPS* Stamps)
{
    return Stamps->Seq;
}

/* Nonzero when nothing in the block's set changed since the snapshot. */
static inline int
NtfsCacheStampAllowsStore(const NTFS_CACHE_STAMPS* Stamps, unsigned long long Block, unsigned long long Snapshot)
{
    return Stamps->Set[Block & (NTFS_CACHE_STAMP_SETS - 1)] <= Snapshot;
}
