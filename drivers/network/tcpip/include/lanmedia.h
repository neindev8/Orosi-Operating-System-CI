/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS TCP/IP protocol driver
 * FILE:        include/lanmedia.h
 * PURPOSE:     Link layer decisions that depend only on the medium
 *
 * The declarations here deliberately depend on nothing but <ndis.h>, so that
 * a test driver can exercise the decisions without a bound adapter.
 */

#pragma once

#define IEEE_802_ADDR_LENGTH 6

/* Ethernet header layout */
typedef struct ETH_HEADER {
    UCHAR DstAddr[IEEE_802_ADDR_LENGTH]; /* Destination MAC address */
    UCHAR SrcAddr[IEEE_802_ADDR_LENGTH]; /* Source MAC address */
    USHORT EType;                        /* Ethernet protocol type */
} ETH_HEADER, *PETH_HEADER;

#define MAX_MEDIA_ETH sizeof(ETH_HEADER)

/* Broadcast masks */
#define BCAST_ETH_MASK 0x01

/* Broadcast values to check against */
#define BCAST_ETH_CHECK 0x01

/* Offset of broadcast address */
#define BCAST_ETH_OFFSET 0x00

/* A broadcast test for a medium that carries no header to test. The mask takes
   no bits, so the masked byte is always zero and never equals the check: the
   test can never match, which is the answer for a medium where nothing is
   addressed to a group. */
#define BCAST_NONE_MASK   0x00
#define BCAST_NONE_CHECK  0x01
#define BCAST_NONE_OFFSET 0x00

/* Host to network order for the constants below. Spelled out here so that this
   header stands alone; tcpip.h calls the same conversion WH2N. */
#define LAN_H2N16(w) ((((w) & 0xFF00) >> 8) | (((w) & 0x00FF) << 8))

/* Ethernet types. We swap constants so we can compare values at runtime
   without swapping them there */
#define ETYPE_IPv4 LAN_H2N16(0x0800)
#define ETYPE_IPv6 LAN_H2N16(0x86DD)
#define ETYPE_ARP  LAN_H2N16(0x0806)

/* No IP datagram can be larger than its header can describe, whatever MTU a
   miniport reports. The MTU an interface actually uses is normally set well
   below this from user mode; this is only the ceiling. */
#define LAN_MAX_IP_MTU 65535

/* Derive the frame type of a received frame. A medium that carries the type
   in a frame header is read from FrameData; on a medium that carries no
   header, NdisFrameType is what the miniport reported alongside the frame,
   in network order, and is zero when the miniport reported none. */
NDIS_STATUS
LanGetFrameType(
    _In_ NDIS_MEDIUM Media,
    _In_reads_bytes_(FrameDataSize) const VOID *FrameData,
    _In_ ULONG FrameDataSize,
    _In_ ULONG NdisFrameType,
    _Out_ PULONG FrameType);

/* Largest IP datagram the link will carry, from the MTU the miniport reports.
   An MTU too large for the IP layer to describe is brought down to the largest
   it can describe; any other MTU is passed on as the miniport reports it. */
ULONG
LanGetIpMtu(
    _In_ NDIS_MEDIUM Media,
    _In_ ULONG MtuSize);

/* Whether a failed OID request must abort the bind. */
BOOLEAN
LanIsOidFailureFatal(
    _In_ NDIS_MEDIUM Media,
    _In_ NDIS_OID Oid);

/* The interface type the medium implies, as reported in MIB_IF_ROW2.Type.
   A medium this layer has no answer for is reported as "other" rather than
   guessed at. */
ULONG
LanGetIfType(
    _In_ NDIS_MEDIUM Media);
