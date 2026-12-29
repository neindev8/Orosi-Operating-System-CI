/*
 * PROJECT:     Orosi isohba miniport
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Private attach and detach interface of the virtual DVD-ROM adapter
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#define ISOHBA_SIGNATURE   "ISOHBA  "
#define ISOHBA_LINK_NAME   L"\\DosDevices\\ISOHBA"
#define ISOHBA_WIN32_NAME  L"\\\\.\\ISOHBA"

#define ISOHBA_CMD_ATTACH  1
#define ISOHBA_CMD_DETACH  2
#define ISOHBA_CMD_QUERY   3

#define ISOHBA_TARGET      0
#define ISOHBA_LUN         1
#define ISOHBA_PATH_MAX    520

/* Carried by IOCTL_SCSI_MINIPORT: SRB_IO_CONTROL header, then this record. */
typedef struct _ISOHBA_REQUEST
{
    ULONG Command;
    ULONG Flags;        /* ATTACH: 1 = read only (always required) */
    ULONG Present;      /* QUERY: a disc is attached */
    ULONG Blocks;       /* QUERY: size in 2048-byte blocks */
    UCHAR DeviceId[16]; /* QUERY: the VPD 0x83 identifier of this attach */
    WCHAR Path[ISOHBA_PATH_MAX / 2]; /* ATTACH: NT path of the image */
} ISOHBA_REQUEST, *PISOHBA_REQUEST;
