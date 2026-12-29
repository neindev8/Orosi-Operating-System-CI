/*
 * PROJECT:     Orosi isohba miniport
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Private attach and detach interface of the virtual DVD-ROM adapter
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#define IOCTL_ISOHBA_REQUEST CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define ISOHBA_DEVICE_NAME L"\\Device\\IsoHbaCtl"
#define ISOHBA_LINK_NAME   L"\\DosDevices\\ISOHBA"
#define ISOHBA_WIN32_NAME  L"\\\\.\\ISOHBA"

#define ISOHBA_CMD_ATTACH  1
#define ISOHBA_CMD_DETACH  2
#define ISOHBA_CMD_QUERY   3
#define ISOHBA_CMD_CYCLE   4  /* stop and restart the adapter as the port does on a power cycle */

#define ISOHBA_TARGET      0
#define ISOHBA_LUN         1
#define ISOHBA_PATH_MAX    520

/* The buffer of IOCTL_ISOHBA_REQUEST on \\.\ISOHBA, input and output. */
typedef struct _ISOHBA_REQUEST
{
    ULONG Command;
    ULONG Flags;        /* ATTACH: 1 = read only (always required) */
    ULONG Present;      /* QUERY: a disc is attached */
    ULONG Blocks;       /* QUERY: size in 2048-byte blocks */
    UCHAR DeviceId[16]; /* QUERY: the VPD 0x83 identifier of this attach */
    WCHAR Path[ISOHBA_PATH_MAX / 2]; /* ATTACH: NT path of the image */
} ISOHBA_REQUEST, *PISOHBA_REQUEST;
