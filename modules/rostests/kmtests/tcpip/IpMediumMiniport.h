/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Shared interface of the NdisMediumIP test miniport
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * The miniport is PnP loaded from its own INF, so it cannot be started the
 * way KmtLoadAndOpenDriver starts a test driver. It carries its own control
 * device instead and the user mode test opens that with CreateFile. Nothing
 * here depends on anything outside the WDK, so the same driver loads on
 * Windows and the same test can be run against it there.
 */

#pragma once

#define IPMEDIUM_SERVICE_NAME   L"kmtest_ipmedium"
#define IPMEDIUM_HARDWARE_ID    L"kmtest_ipmedium"
#define IPMEDIUM_DEVICE_NAME    L"\\Device\\KmtestIpMedium"
#define IPMEDIUM_SYMBOLIC_NAME  L"\\DosDevices\\KmtestIpMedium"
#define IPMEDIUM_WIN32_NAME     L"\\\\.\\KmtestIpMedium"

#define IPMEDIUM_IOCTL(i) \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800 + (i), METHOD_BUFFERED, FILE_ANY_ACCESS)

/* What MiniportInitializeEx read and what it registered. */
#define IOCTL_IPMEDIUM_GET_STATE    IPMEDIUM_IOCTL(0)
/* Every OID the miniport was asked for, set or query, in order. */
#define IOCTL_IPMEDIUM_GET_OIDS     IPMEDIUM_IOCTL(1)
/* Every frame the protocol handed down, in order. */
#define IOCTL_IPMEDIUM_GET_SENDS    IPMEDIUM_IOCTL(2)
/* Hand a frame up as though it had arrived on the link. */
#define IOCTL_IPMEDIUM_INJECT       IPMEDIUM_IOCTL(3)
/* Forget the recorded OIDs and frames, so a case starts from nothing. */
#define IOCTL_IPMEDIUM_RESET        IPMEDIUM_IOCTL(4)

#define IPMEDIUM_MAX_OID_RECORDS    64
#define IPMEDIUM_MAX_SEND_RECORDS   32
#define IPMEDIUM_SEND_SNAPSHOT      64
#define IPMEDIUM_MAX_INJECT         1514

/* The INF defaults, which are the ordinary case: an MTU a tunnel would
   plausibly use, and a miniport that reports the frame type on receive the
   way a well behaved one does. A case that needs anything else writes the
   value into the adapter's own key and restarts the device, because these
   are read in MiniportInitializeEx and nowhere else. */
#define IPMEDIUM_DEFAULT_MTU            1500
#define IPMEDIUM_DEFAULT_REPORT_TYPE    1
#define IPMEDIUM_DEFAULT_FAIL_LOOKAHEAD 0
/* Transmit checksum offload, declared through the miniport's offload
   attributes. On by default: the cases are about a protocol that has been
   told the NIC will do the work, and every other adapter in the system is
   already the control for the case where it has not. A case that wants it
   off installs the adapter with TestTxChecksum 0. */
#define IPMEDIUM_DEFAULT_TX_CHECKSUM    1

/* NDIS_REQUEST_TYPE as plain values: NDIS_REQUEST_TYPE is kernel only, and
   the user mode half of the test has to read these records too. The driver
   asserts at compile time that these still match the enum. */
#define IPMEDIUM_REQUEST_QUERY      0
#define IPMEDIUM_REQUEST_SET        1
#define IPMEDIUM_REQUEST_STATISTICS 2

typedef struct _IPMEDIUM_OID_RECORD
{
    ULONG Oid;
    ULONG RequestType;      /* NDIS_REQUEST_TYPE as a plain value */
    ULONG Value;            /* first ULONG of the buffer, 0 if it is shorter */
    ULONG Length;
    ULONG Status;           /* what the miniport answered */
} IPMEDIUM_OID_RECORD, *PIPMEDIUM_OID_RECORD;

typedef struct _IPMEDIUM_SEND_RECORD
{
    ULONG FrameType;        /* NetBufferListFrameType, network order */
    ULONG DataLength;       /* the whole frame as the protocol framed it */
    ULONG SnapshotLength;
    /* The out of band information the protocol attached to the list. Only
       the low 32 bits of either slot carry fields today; both are recorded
       whole so that a value out of range shows up instead of being cut. */
    ULONG64 ChecksumInfo;   /* TcpIpChecksumNetBufferListInfo */
    ULONG64 LsoInfo;        /* TcpLargeSendNetBufferListInfo */
    /* The transmit half of the checksum information, taken apart by the
       driver: the bit layout lives in ndis.h, which the user mode half of
       the test cannot include, and a second copy of it here would be a copy
       to keep in step. The raw value above is kept beside these so that a
       field nobody decoded is still visible. */
    ULONG CsumIsIPv4;
    ULONG CsumIsIPv6;
    ULONG CsumTcp;
    ULONG CsumUdp;
    ULONG CsumIpHeader;
    ULONG CsumTcpHeaderOffset;
    UCHAR Snapshot[IPMEDIUM_SEND_SNAPSHOT];
} IPMEDIUM_SEND_RECORD, *PIPMEDIUM_SEND_RECORD;

/* Read back rather than assumed: a case that silently ran on the previous
   configuration would otherwise pass. */
typedef struct _IPMEDIUM_STATE
{
    ULONG InitializeCount;
    ULONG HaltCount;
    ULONG PauseCount;
    ULONG RestartCount;

    /* read from the adapter key */
    ULONG ConfiguredMtu;
    ULONG ConfiguredReportFrameType;
    ULONG ConfiguredFailLookahead;
    ULONG ConfiguredTxChecksum;

    /* registered with NdisMSetMiniportAttributes */
    ULONG RegisteredMediaType;
    ULONG RegisteredPhysicalMediumType;
    ULONG RegisteredMtuSize;
    ULONG RegisteredMacAddressLength;
    ULONG RegisteredLookaheadSize;
    ULONG RegisteredIfType;
    ULONG RegisteredAccessType;
    ULONG RegisteredDirectionType;
    ULONG RegisteredConnectionType;
    ULONG RegisteredMediaConnectState;
    ULONG RegisteredAttributesStatus;
    /* What NdisMSetMiniportAttributes answered for the offload declaration,
       read back because a refused declaration and an ignored one look the
       same from above. NDIS_STATUS_SUCCESS is 0, so a case that never made
       the call has to be told apart by RegisteredTxChecksumDeclared. */
    ULONG RegisteredOffloadStatus;
    ULONG RegisteredTxChecksumDeclared;

    ULONG OidRecordCount;
    ULONG SendRecordCount;
    ULONG IndicatedCount;
    ULONG SendsInFlightAtHalt;
} IPMEDIUM_STATE, *PIPMEDIUM_STATE;

typedef struct _IPMEDIUM_INJECT
{
    ULONG FrameType;        /* what to report beside the frame; 0 reports none */
    ULONG DataLength;
    UCHAR Data[IPMEDIUM_MAX_INJECT];
} IPMEDIUM_INJECT, *PIPMEDIUM_INJECT;
