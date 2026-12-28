/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS TCP/IP protocol driver
 * FILE:        datalink/lanmedia.c
 * PURPOSE:     Link layer decisions that depend only on the medium
 *
 * These functions read no adapter state and keep none of their own, so the
 * kernel mode tests can call them directly.
 */

#include <ndis.h>

#include "lanmedia.h"

NDIS_STATUS
LanGetFrameType(
    _In_ NDIS_MEDIUM Media,
    _In_reads_bytes_(FrameDataSize) const VOID *FrameData,
    _In_ ULONG FrameDataSize,
    _In_ ULONG NdisFrameType,
    _Out_ PULONG FrameType)
{
    const ETH_HEADER *EthHeader = FrameData;

    switch (Media)
    {
        case NdisMedium802_3:
            /* An Ethernet frame carries its own type, so what the miniport
               reported alongside it adds nothing. */

            /* Ethernet and IEEE 802.3 frames can be distinguished by
               looking at the IEEE 802.3 length field. This field is
               less than or equal to 1500 for a valid IEEE 802.3 frame
               and larger than 1500 is it's a valid EtherType value.
               See RFC 1122, section 2.3.3 for more information */
            if (FrameDataSize < sizeof(ETH_HEADER))
                return NDIS_STATUS_NOT_ACCEPTED;

            *FrameType = EthHeader->EType;
            return NDIS_STATUS_SUCCESS;

        case NdisMediumIP:
            /* There is no header here to read a type out of, so NDIS carries
               the type beside the frame for any miniport that sets one. */
            switch (NdisFrameType)
            {
                case ETYPE_IPv4:
                case ETYPE_IPv6:
                    *FrameType = NdisFrameType;
                    return NDIS_STATUS_SUCCESS;

                case 0:
                    /* The miniport reported none. Read the frame instead. */
                    break;

                default:
                    /* A medium with no addresses has nothing to resolve, so
                       ARP never belongs here, and neither does anything else
                       this layer would have to find a header to make sense
                       of. */
                    return NDIS_STATUS_NOT_ACCEPTED;
            }

            /* The version is the only thing a frame with no header carries
               that says what the frame is. */
            if (FrameDataSize < sizeof(UCHAR))
                return NDIS_STATUS_NOT_ACCEPTED;

            switch (*(const UCHAR *)FrameData >> 4)
            {
                case 4:
                    *FrameType = ETYPE_IPv4;
                    return NDIS_STATUS_SUCCESS;

                case 6:
                    *FrameType = ETYPE_IPv6;
                    return NDIS_STATUS_SUCCESS;

                default:
                    return NDIS_STATUS_NOT_ACCEPTED;
            }

        default:
            /* FIXME: Support other medias */
            return NDIS_STATUS_NOT_ACCEPTED;
    }
}

ULONG
LanGetIpMtu(
    _In_ NDIS_MEDIUM Media,
    _In_ ULONG MtuSize)
{
    if (Media == NdisMediumIP && MtuSize > LAN_MAX_IP_MTU)
    {
        /* A miniport that frames nothing is free to report an MTU of its own
           choosing, and a tunnel does: the WireGuard adapter on Windows 11
           26100 reports 2147483552. The IP layer cannot carry a datagram it
           cannot describe, so take what it can. */
        return LAN_MAX_IP_MTU;
    }

    /* The MTU the miniport reports is used as the IP MTU as it stands. */
    return MtuSize;
}

BOOLEAN
LanIsOidFailureFatal(
    _In_ NDIS_MEDIUM Media,
    _In_ NDIS_OID Oid)
{
    if (Media == NdisMediumIP && Oid == OID_GEN_CURRENT_LOOKAHEAD)
    {
        /* A miniport with no link layer header has no header for this layer
           to look ahead into, so a miniport that refuses the request is
           answering it correctly. Windows 11 leaves such an interface up and
           addressed, so the bind carries on without it. */
        return FALSE;
    }

    /* Every other request the bind makes is one the adapter must answer. */
    return TRUE;
}
