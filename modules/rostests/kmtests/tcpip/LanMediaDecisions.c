/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     The TCP/IP datalink decisions that follow from the medium
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * lanmedia.c holds the three decisions the datalink layer makes from the
 * medium a miniport reports, and keeps no state, so the tests here call it
 * directly rather than through a bound adapter. The expectations for a
 * medium that carries no link layer header are what Windows 11 does with a
 * tunnel miniport: it reports a frame type beside the frame, carries an IP
 * MTU far below the one the miniport advertises, and keeps the interface up
 * when the adapter refuses a lookahead request.
 */

#define NDIS60 1
#include <kmt_test.h>
#include <ndis.h>

#include "lanmedia.h"

/* An Ethernet frame whose type field says EtherType, with a payload byte. */
static
VOID
MakeEthFrame(
    _Out_writes_bytes_(sizeof(ETH_HEADER) + 1) PUCHAR Frame,
    _In_ USHORT EtherType,
    _In_ UCHAR FirstPayloadByte)
{
    ETH_HEADER Header;

    RtlFillMemory(Header.DstAddr, IEEE_802_ADDR_LENGTH, 0xAA);
    RtlFillMemory(Header.SrcAddr, IEEE_802_ADDR_LENGTH, 0xBB);
    Header.EType = EtherType;

    RtlCopyMemory(Frame, &Header, sizeof(Header));
    Frame[sizeof(Header)] = FirstPayloadByte;
}

static
VOID
TestFrameTypeOnEthernet(VOID)
{
    UCHAR Frame[sizeof(ETH_HEADER) + 1];
    NDIS_STATUS Status;
    ULONG FrameType;

    /* The type comes out of the frame header. */
    MakeEthFrame(Frame, ETYPE_IPv4, 0x45);
    FrameType = 0;
    Status = LanGetFrameType(NdisMedium802_3, Frame, sizeof(ETH_HEADER), 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_IPv4);

    MakeEthFrame(Frame, ETYPE_IPv6, 0x60);
    FrameType = 0;
    Status = LanGetFrameType(NdisMedium802_3, Frame, sizeof(ETH_HEADER), 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_IPv6);

    /* ARP is carried over Ethernet and has to keep arriving. */
    MakeEthFrame(Frame, ETYPE_ARP, 0x00);
    FrameType = 0;
    Status = LanGetFrameType(NdisMedium802_3, Frame, sizeof(ETH_HEADER), 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_ARP);

    /* A frame too short to hold a header is not accepted. */
    MakeEthFrame(Frame, ETYPE_IPv4, 0x45);
    Status = LanGetFrameType(NdisMedium802_3, Frame, sizeof(ETH_HEADER) - 1, 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_NOT_ACCEPTED);

    /* An unknown type is reported as it stands; the caller drops it. */
    MakeEthFrame(Frame, 0x3412, 0x00);
    FrameType = 0;
    Status = LanGetFrameType(NdisMedium802_3, Frame, sizeof(ETH_HEADER), 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, 0x3412UL);

    /* The header wins over anything the miniport reported beside the frame. */
    MakeEthFrame(Frame, ETYPE_IPv4, 0x45);
    FrameType = 0;
    Status = LanGetFrameType(NdisMedium802_3, Frame, sizeof(ETH_HEADER),
                             ETYPE_IPv6, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_IPv4);
}

static
VOID
TestFrameTypeOnIpMedium(VOID)
{
    UCHAR Ipv4[] = { 0x45, 0x00, 0x00, 0x1C };
    UCHAR Ipv6[] = { 0x60, 0x00, 0x00, 0x00 };
    UCHAR Bogus[] = { 0x50, 0x00, 0x00, 0x00 };
    NDIS_STATUS Status;
    ULONG FrameType;

    /* The frame type the miniport reported is taken when it is set. */
    FrameType = 0;
    Status = LanGetFrameType(NdisMediumIP, Ipv4, sizeof(Ipv4), ETYPE_IPv4, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_IPv4);

    FrameType = 0;
    Status = LanGetFrameType(NdisMediumIP, Ipv6, sizeof(Ipv6), ETYPE_IPv6, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_IPv6);

    /* A miniport that reports no frame type is read from the version nibble,
     * which is the only thing a frame with no header carries. */
    FrameType = 0;
    Status = LanGetFrameType(NdisMediumIP, Ipv4, sizeof(Ipv4), 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_IPv4);

    FrameType = 0;
    Status = LanGetFrameType(NdisMediumIP, Ipv6, sizeof(Ipv6), 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_IPv6);

    /* A reported type is authoritative even where the nibble disagrees. */
    FrameType = 0;
    Status = LanGetFrameType(NdisMediumIP, Ipv6, sizeof(Ipv6), ETYPE_IPv4, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok_eq_hex(FrameType, (ULONG)ETYPE_IPv4);

    /* A version that is neither 4 nor 6 is dropped. */
    Status = LanGetFrameType(NdisMediumIP, Bogus, sizeof(Bogus), 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_NOT_ACCEPTED);

    /* There is no address resolution on a medium with no addresses, so a
     * frame claiming to be ARP is refused rather than handed to ARPReceive. */
    Status = LanGetFrameType(NdisMediumIP, Ipv4, sizeof(Ipv4), ETYPE_ARP, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_NOT_ACCEPTED);

    /* Nothing to read and nothing reported. */
    Status = LanGetFrameType(NdisMediumIP, Ipv4, 0, 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_NOT_ACCEPTED);

    /* A medium we do not carry IP over is still refused, reported type or not. */
    Status = LanGetFrameType(NdisMedium802_5, Ipv4, sizeof(Ipv4), 0, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_NOT_ACCEPTED);
    Status = LanGetFrameType(NdisMedium802_5, Ipv4, sizeof(Ipv4), ETYPE_IPv4, &FrameType);
    ok_eq_hex(Status, NDIS_STATUS_NOT_ACCEPTED);
}

static
VOID
TestIpMtu(VOID)
{
    /* An Ethernet miniport reports an MTU the IP layer can use as it stands. */
    ok_eq_ulong(LanGetIpMtu(NdisMedium802_3, 1500), 1500UL);
    ok_eq_ulong(LanGetIpMtu(NdisMedium802_3, 9000UL), 9000UL);

    /* Zero means the adapter gave nothing usable, on any medium. */
    ok_eq_ulong(LanGetIpMtu(NdisMedium802_3, 0), 0UL);
    ok_eq_ulong(LanGetIpMtu(NdisMediumIP, 0), 0UL);

    /* An ordinary value passes through on a medium with no header too. */
    ok_eq_ulong(LanGetIpMtu(NdisMediumIP, 1420UL), 1420UL);

    /* A tunnel miniport reports an MTU of its own choosing - the WireGuard
     * adapter on Windows 11 26100 reports 2147483552 - and no IP datagram
     * can be larger than the 65535 its length field can describe. The
     * expected values are spelled out rather than taken from the header the
     * code under test uses, so that a wrong constant there is caught. */
    ok_eq_ulong(LanGetIpMtu(NdisMediumIP, 2147483552UL), 65535UL);
    ok_eq_ulong(LanGetIpMtu(NdisMediumIP, 65535UL), 65535UL);
    ok_eq_ulong(LanGetIpMtu(NdisMediumIP, 65536UL), 65535UL);
}

static
VOID
TestOidFailureFatality(VOID)
{
    /* An Ethernet adapter has to answer everything the bind asks of it. */
    ok_eq_bool(LanIsOidFailureFatal(NdisMedium802_3, OID_GEN_CURRENT_LOOKAHEAD), TRUE);
    ok_eq_bool(LanIsOidFailureFatal(NdisMedium802_3, OID_GEN_CURRENT_PACKET_FILTER), TRUE);

    /* A miniport with no link layer header has no lookahead to set, and
     * Windows 11 keeps such an interface up, so refusing the request must
     * not take the binding down with it. */
    ok_eq_bool(LanIsOidFailureFatal(NdisMediumIP, OID_GEN_CURRENT_LOOKAHEAD), FALSE);

    /* Only that one request is excused. */
    ok_eq_bool(LanIsOidFailureFatal(NdisMediumIP, OID_GEN_CURRENT_PACKET_FILTER), TRUE);
}

START_TEST(LanMediaDecisions)
{
    TestFrameTypeOnEthernet();
    TestFrameTypeOnIpMedium();
    TestIpMtu();
    TestOidFailureFatality();
}
