/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Interface between txcsum_sender and its control program
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#pragma once

#define TXCSUM_DEVICE_NAME  L"\\Device\\TxCsumSender"
#define TXCSUM_LINK_NAME    L"\\DosDevices\\TxCsumSender"
#define TXCSUM_USER_PATH    L"\\\\.\\TxCsumSender"

#define IOCTL_TXCSUM_SEND   CTL_CODE(FILE_DEVICE_NETWORK, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Value placed in the TCP or UDP checksum field before the miniport sees the frame */
#define TXCSUM_FIELD_ZERO       0   /* 0x0000 */
#define TXCSUM_FIELD_PSEUDO     1   /* folded pseudo-header sum, not complemented */
#define TXCSUM_FIELD_FINAL      2   /* complete correct checksum, software control */

#define TXCSUM_PROTO_TCP    6
#define TXCSUM_PROTO_UDP    17

#define TXCSUM_FLAG_NO_OFFLOAD      0x1  /* send without any checksum request */
#define TXCSUM_FLAG_OFFSET_ZERO     0x2  /* request offload with TcpHeaderOffset = 0 */

typedef struct _TXCSUM_SEND_REQUEST
{
    ULONG Protocol;
    ULONG FieldMode;
    ULONG Flags;
    ULONG PayloadLength;    /* bytes after the TCP or UDP header, 0..1400 */
    ULONG Count;            /* frames to send, 1..64 */
    ULONG AdapterIndex;     /* nth bound adapter in bind order */
    ULONG Tag;              /* copied into source port and IP id so frames can be told apart */
    ULONG Family;           /* 4 (or 0) for IPv4, 6 for IPv6 */
} TXCSUM_SEND_REQUEST, *PTXCSUM_SEND_REQUEST;

typedef struct _TXCSUM_SEND_RESULT
{
    ULONG BoundAdapters;
    ULONG Completed;
    ULONG Failed;
    LONG  FirstStatus;      /* NDIS status of the first failed frame, 0 if none */
    ULONG InfoValue;        /* checksum list info the frames carried, as set */
    ULONG Stragglers;       /* frames of a timed-out request the miniport has not returned; sends refused while non-zero */
} TXCSUM_SEND_RESULT, *PTXCSUM_SEND_RESULT;
