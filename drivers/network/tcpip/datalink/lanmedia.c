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
            UNREFERENCED_PARAMETER(NdisFrameType);

            /* Ethernet and IEEE 802.3 frames can be distinguished by
               looking at the IEEE 802.3 length field. This field is
               less than or equal to 1500 for a valid IEEE 802.3 frame
               and larger than 1500 is it's a valid EtherType value.
               See RFC 1122, section 2.3.3 for more information */
            if (FrameDataSize < sizeof(ETH_HEADER))
                return NDIS_STATUS_NOT_ACCEPTED;

            *FrameType = EthHeader->EType;
            return NDIS_STATUS_SUCCESS;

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
    UNREFERENCED_PARAMETER(Media);

    /* The MTU the miniport reports is used as the IP MTU as it stands. */
    return MtuSize;
}

BOOLEAN
LanIsOidFailureFatal(
    _In_ NDIS_MEDIUM Media,
    _In_ NDIS_OID Oid)
{
    UNREFERENCED_PARAMETER(Media);
    UNREFERENCED_PARAMETER(Oid);

    /* Every request the bind makes is treated as one the adapter must answer. */
    return TRUE;
}
