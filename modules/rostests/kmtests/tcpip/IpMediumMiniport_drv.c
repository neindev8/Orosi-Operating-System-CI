/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test miniport on NdisMediumIP: records what the protocol asks
 *              and sends, and hands frames up on demand
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * A miniport that carries IP with no link layer header of its own, declaring
 * what a real tunnel adapter declares. It exists so that the datalink layer
 * can be tested against such an adapter without either VPN driver, and so
 * that the same test can be run on Windows, where the answers come from the
 * real stack rather than from inference.
 *
 * It records rather than pretends: every OID it is asked for, with the value
 * and the status it answered, and every frame handed down, with the frame
 * type the protocol set and the leading bytes. An OID it does not implement
 * is answered NDIS_STATUS_NOT_SUPPORTED and recorded as such, never with a
 * made up value, because a made up value can make two systems agree for the
 * wrong reason.
 */

#define NDIS_MINIPORT_DRIVER 1
#define NDIS60_MINIPORT 1
#include <ntddk.h>
#include <ndis.h>
#include "IpMediumMiniport.h"

#define IPMEDIUM_TAG 'MpIK'

/* The user mode half compares against the plain values in the shared header,
   which it must, having no NDIS_REQUEST_TYPE. Keep them honest here. */
C_ASSERT(IPMEDIUM_REQUEST_QUERY == NdisRequestQueryInformation);
C_ASSERT(IPMEDIUM_REQUEST_SET == NdisRequestSetInformation);
C_ASSERT(IPMEDIUM_REQUEST_STATISTICS == NdisRequestQueryStatistics);

typedef struct _IPMEDIUM_ADAPTER
{
    NDIS_HANDLE MiniportHandle;
    NDIS_HANDLE NblPool;
    NDIS_SPIN_LOCK Lock;
    volatile LONG SendsInFlight;

    /* Declared once in MiniportInitializeEx and kept, so that the pointers
       handed to NDIS stay valid however NDIS chooses to hold them. */
    NDIS_OFFLOAD Offload;

    IPMEDIUM_STATE State;
    IPMEDIUM_OID_RECORD Oids[IPMEDIUM_MAX_OID_RECORDS];
    IPMEDIUM_SEND_RECORD Sends[IPMEDIUM_MAX_SEND_RECORDS];
} IPMEDIUM_ADAPTER, *PIPMEDIUM_ADAPTER;

static NDIS_HANDLE IpMediumDriverHandle;
static NDIS_HANDLE IpMediumDeviceHandle;
static PDEVICE_OBJECT IpMediumDeviceObject;
static PIPMEDIUM_ADAPTER IpMediumAdapter;

/* The OIDs this miniport answers. Anything outside the list is recorded and
   refused rather than answered with something invented. */
static NDIS_OID IpMediumSupportedOids[] =
{
    OID_GEN_SUPPORTED_LIST,
    OID_GEN_HARDWARE_STATUS,
    OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE,
    OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_DRIVER_VERSION,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_MAXIMUM_SEND_PACKETS,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_MAXIMUM_LOOKAHEAD,
    OID_GEN_INTERRUPT_MODERATION,
    OID_GEN_STATISTICS,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
};

static
VOID
IpMediumRecordOid(
    _In_ PIPMEDIUM_ADAPTER Adapter,
    _In_ ULONG Oid,
    _In_ ULONG RequestType,
    _In_reads_bytes_opt_(Length) const VOID *Buffer,
    _In_ ULONG Length,
    _In_ NDIS_STATUS Status)
{
    PIPMEDIUM_OID_RECORD Record;

    NdisAcquireSpinLock(&Adapter->Lock);
    if (Adapter->State.OidRecordCount < IPMEDIUM_MAX_OID_RECORDS)
    {
        Record = &Adapter->Oids[Adapter->State.OidRecordCount++];
        Record->Oid = Oid;
        Record->RequestType = RequestType;
        Record->Length = Length;
        Record->Status = Status;
        Record->Value = (Buffer && Length >= sizeof(ULONG)) ? *(const ULONG *)Buffer : 0;
    }
    NdisReleaseSpinLock(&Adapter->Lock);
}

static
ULONG
IpMediumReadParameter(
    _In_ NDIS_HANDLE Configuration,
    _In_ PCWSTR Name,
    _In_ ULONG Default)
{
    PNDIS_CONFIGURATION_PARAMETER Parameter = NULL;
    NDIS_STATUS Status;
    NDIS_STRING Key;

    NdisInitUnicodeString(&Key, Name);
    NdisReadConfiguration(&Status, &Parameter, Configuration, &Key, NdisParameterInteger);
    if (Status != NDIS_STATUS_SUCCESS || !Parameter)
        return Default;

    return Parameter->ParameterData.IntegerData;
}

static
NDIS_STATUS
NTAPI
IpMediumInitialize(
    _In_ NDIS_HANDLE MiniportAdapterHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS InitParameters)
{
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES Registration;
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES General;
    NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES OffloadAttributes;
    NET_BUFFER_LIST_POOL_PARAMETERS PoolParameters;
    NDIS_CONFIGURATION_OBJECT ConfigurationObject;
    NDIS_HANDLE Configuration = NULL;
    NDIS_STATUS_INDICATION Indication;
    NDIS_LINK_STATE LinkState;
    PIPMEDIUM_ADAPTER Adapter;
    NDIS_STATUS Status;

    UNREFERENCED_PARAMETER(MiniportDriverContext);
    UNREFERENCED_PARAMETER(InitParameters);

    Adapter = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Adapter), IPMEDIUM_TAG);
    if (!Adapter)
        return NDIS_STATUS_RESOURCES;

    RtlZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->MiniportHandle = MiniportAdapterHandle;
    NdisAllocateSpinLock(&Adapter->Lock);
    Adapter->State.InitializeCount = 1;

    RtlZeroMemory(&Registration, sizeof(Registration));
    Registration.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    Registration.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    Registration.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    Registration.MiniportAdapterContext = Adapter;
    Registration.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_NO_HALT_ON_SUSPEND;
    Registration.InterfaceType = NdisInterfaceInternal;
    Status = NdisMSetMiniportAttributes(MiniportAdapterHandle,
                                        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&Registration);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failed;

    /* The three knobs, read here and nowhere else, so that a case which
       needs a different value has to restart the device to get it. */
    RtlZeroMemory(&ConfigurationObject, sizeof(ConfigurationObject));
    ConfigurationObject.Header.Type = NDIS_OBJECT_TYPE_CONFIGURATION_OBJECT;
    ConfigurationObject.Header.Revision = NDIS_CONFIGURATION_OBJECT_REVISION_1;
    ConfigurationObject.Header.Size = NDIS_SIZEOF_CONFIGURATION_OBJECT_REVISION_1;
    ConfigurationObject.NdisHandle = MiniportAdapterHandle;

    Adapter->State.ConfiguredMtu = IPMEDIUM_DEFAULT_MTU;
    Adapter->State.ConfiguredReportFrameType = IPMEDIUM_DEFAULT_REPORT_TYPE;
    Adapter->State.ConfiguredFailLookahead = IPMEDIUM_DEFAULT_FAIL_LOOKAHEAD;
    Adapter->State.ConfiguredTxChecksum = IPMEDIUM_DEFAULT_TX_CHECKSUM;
    if (NdisOpenConfigurationEx(&ConfigurationObject, &Configuration) == NDIS_STATUS_SUCCESS)
    {
        Adapter->State.ConfiguredMtu =
            IpMediumReadParameter(Configuration, L"TestMtuSize", IPMEDIUM_DEFAULT_MTU);
        Adapter->State.ConfiguredReportFrameType =
            IpMediumReadParameter(Configuration, L"TestReportFrameType", IPMEDIUM_DEFAULT_REPORT_TYPE);
        Adapter->State.ConfiguredFailLookahead =
            IpMediumReadParameter(Configuration, L"TestFailLookahead", IPMEDIUM_DEFAULT_FAIL_LOOKAHEAD);
        Adapter->State.ConfiguredTxChecksum =
            IpMediumReadParameter(Configuration, L"TestTxChecksum", IPMEDIUM_DEFAULT_TX_CHECKSUM);
        NdisCloseConfiguration(Configuration);
    }

    /* What a tunnel adapter declares. These matter more than the OID
       answers: a protocol that does not like them never asks anything. */
    RtlZeroMemory(&General, sizeof(General));
    General.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    General.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_1;
    General.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_1;
    General.MediaType = NdisMediumIP;
    General.PhysicalMediumType = NdisPhysicalMediumUnspecified;
    General.MtuSize = Adapter->State.ConfiguredMtu;
    General.MaxXmitLinkSpeed = 100000000000ULL;
    General.XmitLinkSpeed = 100000000000ULL;
    General.MaxRcvLinkSpeed = 100000000000ULL;
    General.RcvLinkSpeed = 100000000000ULL;
    General.MediaConnectState = MediaConnectStateConnected;
    General.MediaDuplexState = MediaDuplexStateFull;
    /* Nothing to look ahead into: there is no header in front of the IP
       datagram on this medium. */
    General.LookaheadSize = 0;
    General.MacOptions = NDIS_MAC_OPTION_NO_LOOPBACK;
    General.SupportedPacketFilters = NDIS_PACKET_TYPE_DIRECTED |
                                     NDIS_PACKET_TYPE_ALL_LOCAL;
    General.MaxMulticastListSize = 0;
    /* A medium with no link layer has no address, and none is invented. */
    General.MacAddressLength = 0;
    General.AccessType = NET_IF_ACCESS_POINT_TO_POINT;
    General.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    General.ConnectionType = NET_IF_CONNECTION_PASSIVE;
    General.IfType = IF_TYPE_PROP_VIRTUAL;
    General.IfConnectorPresent = FALSE;
    General.SupportedOidList = IpMediumSupportedOids;
    General.SupportedOidListLength = sizeof(IpMediumSupportedOids);

    Status = NdisMSetMiniportAttributes(MiniportAdapterHandle,
                                        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&General);
    Adapter->State.RegisteredAttributesStatus = Status;
    Adapter->State.RegisteredMediaType = General.MediaType;
    Adapter->State.RegisteredPhysicalMediumType = General.PhysicalMediumType;
    Adapter->State.RegisteredMtuSize = General.MtuSize;
    Adapter->State.RegisteredMacAddressLength = General.MacAddressLength;
    Adapter->State.RegisteredLookaheadSize = General.LookaheadSize;
    Adapter->State.RegisteredIfType = General.IfType;
    Adapter->State.RegisteredAccessType = General.AccessType;
    Adapter->State.RegisteredDirectionType = General.DirectionType;
    Adapter->State.RegisteredConnectionType = General.ConnectionType;
    Adapter->State.RegisteredMediaConnectState = General.MediaConnectState;
    if (Status != NDIS_STATUS_SUCCESS)
        goto Failed;

    /* What this NIC says it will compute for the protocol above it. The
       default configuration and the hardware capability are the same object
       here: nothing turns an item off at run time, so the two can never
       disagree and a case cannot pass by reading the wrong one.
       TCP and UDP are offered; the IP header checksum deliberately is not.
       An implementation that hands the whole frame to the NIC the moment any
       item is offered would then leave the IP header unchecksummed, and this
       is the declaration that catches it. */
    if (Adapter->State.ConfiguredTxChecksum)
    {
        Adapter->Offload.Header.Type = NDIS_OBJECT_TYPE_OFFLOAD;
        Adapter->Offload.Header.Revision = NDIS_OFFLOAD_REVISION_1;
        Adapter->Offload.Header.Size = NDIS_SIZEOF_NDIS_OFFLOAD_REVISION_1;
        /* No link layer in front of the datagram, so no encapsulation. */
        Adapter->Offload.Checksum.IPv4Transmit.Encapsulation = NDIS_ENCAPSULATION_NULL;
        Adapter->Offload.Checksum.IPv4Transmit.IpOptionsSupported = NDIS_OFFLOAD_SUPPORTED;
        Adapter->Offload.Checksum.IPv4Transmit.TcpOptionsSupported = NDIS_OFFLOAD_SUPPORTED;
        Adapter->Offload.Checksum.IPv4Transmit.TcpChecksum = NDIS_OFFLOAD_SUPPORTED;
        Adapter->Offload.Checksum.IPv4Transmit.UdpChecksum = NDIS_OFFLOAD_SUPPORTED;
        Adapter->Offload.Checksum.IPv4Transmit.IpChecksum = NDIS_OFFLOAD_NOT_SUPPORTED;

        RtlZeroMemory(&OffloadAttributes, sizeof(OffloadAttributes));
        OffloadAttributes.Header.Type =
            NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES;
        OffloadAttributes.Header.Revision =
            NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES_REVISION_1;
        OffloadAttributes.Header.Size =
            NDIS_SIZEOF_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES_REVISION_1;
        OffloadAttributes.DefaultOffloadConfiguration = &Adapter->Offload;
        OffloadAttributes.HardwareOffloadCapabilities = &Adapter->Offload;

        Adapter->State.RegisteredOffloadStatus =
            NdisMSetMiniportAttributes(MiniportAdapterHandle,
                (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&OffloadAttributes);
        Adapter->State.RegisteredTxChecksumDeclared = 1;
        /* A miniport that cannot declare its offload is still a working
           miniport, so this does not fail initialization: the test reads
           the status and says what happened. */
    }

    RtlZeroMemory(&PoolParameters, sizeof(PoolParameters));
    PoolParameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    PoolParameters.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParameters.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParameters.PoolTag = IPMEDIUM_TAG;
    PoolParameters.fAllocateNetBuffer = TRUE;
    Adapter->NblPool = NdisAllocateNetBufferListPool(MiniportAdapterHandle, &PoolParameters);
    if (!Adapter->NblPool)
    {
        Status = NDIS_STATUS_RESOURCES;
        goto Failed;
    }

    IpMediumAdapter = Adapter;

    /* Say the link is up, the way a tunnel does once it is ready, so that
       the protocol is not waiting on a connect that never comes. */
    RtlZeroMemory(&LinkState, sizeof(LinkState));
    LinkState.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    LinkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    LinkState.Header.Size = NDIS_SIZEOF_LINK_STATE_REVISION_1;
    LinkState.MediaConnectState = MediaConnectStateConnected;
    LinkState.MediaDuplexState = MediaDuplexStateFull;
    LinkState.XmitLinkSpeed = 100000000000ULL;
    LinkState.RcvLinkSpeed = 100000000000ULL;

    RtlZeroMemory(&Indication, sizeof(Indication));
    Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    Indication.Header.Size = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
    Indication.SourceHandle = MiniportAdapterHandle;
    Indication.StatusCode = NDIS_STATUS_LINK_STATE;
    Indication.StatusBuffer = &LinkState;
    Indication.StatusBufferSize = sizeof(LinkState);
    NdisMIndicateStatusEx(MiniportAdapterHandle, &Indication);

    return NDIS_STATUS_SUCCESS;

Failed:
    if (Adapter->NblPool)
        NdisFreeNetBufferListPool(Adapter->NblPool);
    NdisFreeSpinLock(&Adapter->Lock);
    ExFreePoolWithTag(Adapter, IPMEDIUM_TAG);
    return Status;
}

static
VOID
NTAPI
IpMediumHalt(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_HALT_ACTION HaltAction)
{
    PIPMEDIUM_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(HaltAction);

    /* Recorded so that halting while bound can be told apart from halting
       with sends outstanding, which is where an unexpected medium tends to
       come apart. */
    Adapter->State.SendsInFlightAtHalt = (ULONG)Adapter->SendsInFlight;
    Adapter->State.HaltCount++;

    IpMediumAdapter = NULL;
    if (Adapter->NblPool)
        NdisFreeNetBufferListPool(Adapter->NblPool);
    NdisFreeSpinLock(&Adapter->Lock);
    ExFreePoolWithTag(Adapter, IPMEDIUM_TAG);
}

static
NDIS_STATUS
NTAPI
IpMediumPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    PIPMEDIUM_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(PauseParameters);

    Adapter->State.PauseCount++;
    return NDIS_STATUS_SUCCESS;
}

static
NDIS_STATUS
NTAPI
IpMediumRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    PIPMEDIUM_ADAPTER Adapter = MiniportAdapterContext;

    UNREFERENCED_PARAMETER(RestartParameters);

    Adapter->State.RestartCount++;
    return NDIS_STATUS_SUCCESS;
}

static
NDIS_STATUS
NTAPI
IpMediumOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_OID_REQUEST OidRequest)
{
    PIPMEDIUM_ADAPTER Adapter = MiniportAdapterContext;
    NDIS_STATUS Status = NDIS_STATUS_NOT_SUPPORTED;
    ULONG Value = 0;
    PVOID Buffer;
    ULONG Length;
    NDIS_OID Oid;

    switch (OidRequest->RequestType)
    {
        case NdisRequestSetInformation:
            Oid = OidRequest->DATA.SET_INFORMATION.Oid;
            Buffer = OidRequest->DATA.SET_INFORMATION.InformationBuffer;
            Length = OidRequest->DATA.SET_INFORMATION.InformationBufferLength;

            if (Oid == OID_GEN_CURRENT_LOOKAHEAD)
            {
                /* There is no header to look ahead into. The knob lets the
                   test choose between answering and refusing, because what
                   the protocol does with a refusal is the thing under test. */
                Status = Adapter->State.ConfiguredFailLookahead
                             ? NDIS_STATUS_NOT_SUPPORTED
                             : NDIS_STATUS_SUCCESS;
            }
            else if (Oid == OID_GEN_CURRENT_PACKET_FILTER ||
                     Oid == OID_GEN_INTERRUPT_MODERATION)
            {
                Status = NDIS_STATUS_SUCCESS;
            }

            if (Status == NDIS_STATUS_SUCCESS)
                OidRequest->DATA.SET_INFORMATION.BytesRead = Length;
            IpMediumRecordOid(Adapter, Oid, OidRequest->RequestType, Buffer, Length, Status);
            return Status;

        case NdisRequestQueryInformation:
        case NdisRequestQueryStatistics:
            Oid = OidRequest->DATA.QUERY_INFORMATION.Oid;
            Buffer = OidRequest->DATA.QUERY_INFORMATION.InformationBuffer;
            Length = OidRequest->DATA.QUERY_INFORMATION.InformationBufferLength;

            switch (Oid)
            {
                case OID_GEN_MAXIMUM_FRAME_SIZE:
                case OID_GEN_TRANSMIT_BLOCK_SIZE:
                case OID_GEN_RECEIVE_BLOCK_SIZE:
                    Value = Adapter->State.ConfiguredMtu;
                    break;
                case OID_GEN_MAXIMUM_TOTAL_SIZE:
                    Value = Adapter->State.ConfiguredMtu;
                    break;
                case OID_GEN_MAC_OPTIONS:
                    Value = NDIS_MAC_OPTION_NO_LOOPBACK;
                    break;
                case OID_GEN_MEDIA_CONNECT_STATUS:
                    Value = NdisMediaStateConnected;
                    break;
                case OID_GEN_MAXIMUM_SEND_PACKETS:
                    Value = 1;
                    break;
                case OID_GEN_CURRENT_LOOKAHEAD:
                case OID_GEN_MAXIMUM_LOOKAHEAD:
                    Value = 0;
                    break;
                case OID_GEN_VENDOR_ID:
                    Value = 0x00FFFFFF;
                    break;
                case OID_GEN_VENDOR_DRIVER_VERSION:
                case OID_GEN_DRIVER_VERSION:
                    Value = 0x00060000;
                    break;
                case OID_GEN_XMIT_OK:
                case OID_GEN_RCV_OK:
                case OID_GEN_XMIT_ERROR:
                case OID_GEN_RCV_ERROR:
                case OID_GEN_RCV_NO_BUFFER:
                    Value = 0;
                    break;
                case OID_GEN_STATISTICS:
                {
                    /* Mandatory for an NDIS 6 miniport, and a struct rather
                       than a counter, so it cannot go through the path
                       below. Refusing it is what stopped Windows 11 binding
                       IP to this adapter: measured on 26100, the protocol
                       asked three times, was refused each time, then set no
                       packet filter and created no IP interface. Every
                       counter reads zero and SupportedStatistics says so,
                       which is honest for an adapter that carries only what
                       a test puts through it and whose frames the test
                       counts for itself. */
                    NDIS_STATISTICS_INFO Statistics;

                    if (Length < NDIS_SIZEOF_STATISTICS_INFO_REVISION_1)
                    {
                        OidRequest->DATA.QUERY_INFORMATION.BytesNeeded =
                            NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
                        IpMediumRecordOid(Adapter, Oid, OidRequest->RequestType, NULL,
                                          Length, NDIS_STATUS_BUFFER_TOO_SHORT);
                        return NDIS_STATUS_BUFFER_TOO_SHORT;
                    }

                    NdisZeroMemory(&Statistics, sizeof(Statistics));
                    Statistics.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
                    Statistics.Header.Revision = NDIS_STATISTICS_INFO_REVISION_1;
                    Statistics.Header.Size = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
                    Statistics.SupportedStatistics =
                        NDIS_STATISTICS_FLAGS_VALID_DIRECTED_FRAMES_RCV |
                        NDIS_STATISTICS_FLAGS_VALID_BYTES_RCV |
                        NDIS_STATISTICS_FLAGS_VALID_RCV_DISCARDS |
                        NDIS_STATISTICS_FLAGS_VALID_RCV_ERROR |
                        NDIS_STATISTICS_FLAGS_VALID_DIRECTED_FRAMES_XMIT |
                        NDIS_STATISTICS_FLAGS_VALID_BYTES_XMIT |
                        NDIS_STATISTICS_FLAGS_VALID_XMIT_ERROR |
                        NDIS_STATISTICS_FLAGS_VALID_XMIT_DISCARDS;

                    NdisMoveMemory(Buffer, &Statistics,
                                   NDIS_SIZEOF_STATISTICS_INFO_REVISION_1);
                    OidRequest->DATA.QUERY_INFORMATION.BytesWritten =
                        NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
                    IpMediumRecordOid(Adapter, Oid, OidRequest->RequestType, NULL,
                                      Length, NDIS_STATUS_SUCCESS);
                    return NDIS_STATUS_SUCCESS;
                }
                default:
                    /* Recorded and refused. Inventing a value here could
                       make Orosi and Windows agree for the wrong reason. */
                    IpMediumRecordOid(Adapter, Oid, OidRequest->RequestType,
                                      NULL, Length, NDIS_STATUS_NOT_SUPPORTED);
                    return NDIS_STATUS_NOT_SUPPORTED;
            }

            if (Length < sizeof(ULONG))
            {
                OidRequest->DATA.QUERY_INFORMATION.BytesNeeded = sizeof(ULONG);
                IpMediumRecordOid(Adapter, Oid, OidRequest->RequestType, NULL, Length,
                                  NDIS_STATUS_BUFFER_TOO_SHORT);
                return NDIS_STATUS_BUFFER_TOO_SHORT;
            }

            *(PULONG)Buffer = Value;
            OidRequest->DATA.QUERY_INFORMATION.BytesWritten = sizeof(ULONG);
            IpMediumRecordOid(Adapter, Oid, OidRequest->RequestType, &Value, Length,
                              NDIS_STATUS_SUCCESS);
            return NDIS_STATUS_SUCCESS;

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

static
VOID
NTAPI
IpMediumCancelOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID RequestId)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(RequestId);
}

static
VOID
NTAPI
IpMediumSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PIPMEDIUM_ADAPTER Adapter = MiniportAdapterContext;
    NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO ChecksumInfo;
    PIPMEDIUM_SEND_RECORD Record;
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER NetBuffer;
    ULONG FrameType;
    ULONG Copy;
    PUCHAR Data;

    UNREFERENCED_PARAMETER(PortNumber);

    for (Nbl = NetBufferLists; Nbl; Nbl = NET_BUFFER_LIST_NEXT_NBL(Nbl))
    {
        FrameType = (ULONG)(ULONG_PTR)NET_BUFFER_LIST_INFO(Nbl, NetBufferListFrameType);

        for (NetBuffer = NET_BUFFER_LIST_FIRST_NB(Nbl);
             NetBuffer;
             NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
        {
            NdisAcquireSpinLock(&Adapter->Lock);
            if (Adapter->State.SendRecordCount < IPMEDIUM_MAX_SEND_RECORDS)
            {
                Record = &Adapter->Sends[Adapter->State.SendRecordCount++];
                RtlZeroMemory(Record, sizeof(*Record));
                Record->FrameType = FrameType;
                Record->DataLength = NET_BUFFER_DATA_LENGTH(NetBuffer);
                Record->ChecksumInfo = (ULONG64)(ULONG_PTR)
                    NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo);
                Record->LsoInfo = (ULONG64)(ULONG_PTR)
                    NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo);
                ChecksumInfo.Value =
                    NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo);
                Record->CsumIsIPv4 = ChecksumInfo.Transmit.IsIPv4;
                Record->CsumIsIPv6 = ChecksumInfo.Transmit.IsIPv6;
                Record->CsumTcp = ChecksumInfo.Transmit.TcpChecksum;
                Record->CsumUdp = ChecksumInfo.Transmit.UdpChecksum;
                Record->CsumIpHeader = ChecksumInfo.Transmit.IpHeaderChecksum;
                Record->CsumTcpHeaderOffset = ChecksumInfo.Transmit.TcpHeaderOffset;

                Copy = min(Record->DataLength, IPMEDIUM_SEND_SNAPSHOT);
                Data = NdisGetDataBuffer(NetBuffer, Copy, Record->Snapshot, 1, 0);
                if (Data)
                {
                    if (Data != Record->Snapshot)
                        RtlCopyMemory(Record->Snapshot, Data, Copy);
                    Record->SnapshotLength = Copy;
                }
            }
            NdisReleaseSpinLock(&Adapter->Lock);
        }

        NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS;
    }

    /* Completed here rather than queued, so a halt never has sends in
       flight and the halt case tests what it means to. */
    NdisMSendNetBufferListsComplete(Adapter->MiniportHandle, NetBufferLists,
                                    (SendFlags & NDIS_SEND_FLAGS_DISPATCH_LEVEL)
                                        ? NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
}

static
VOID
NTAPI
IpMediumReturn(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReturnFlags)
{
    PIPMEDIUM_ADAPTER Adapter = MiniportAdapterContext;
    PNET_BUFFER_LIST Nbl, Next;
    PMDL Mdl;

    UNREFERENCED_PARAMETER(ReturnFlags);

    for (Nbl = NetBufferLists; Nbl; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        Mdl = NET_BUFFER_FIRST_MDL(NET_BUFFER_LIST_FIRST_NB(Nbl));
        NdisFreeNetBufferList(Nbl);
        if (Mdl)
        {
            PVOID Buffer = MmGetMdlVirtualAddress(Mdl);

            NdisFreeMdl(Mdl);
            ExFreePoolWithTag(Buffer, IPMEDIUM_TAG);
        }
        InterlockedDecrement(&Adapter->SendsInFlight);
    }
}

static
VOID
NTAPI
IpMediumCancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(CancelId);
}

static
VOID
NTAPI
IpMediumPnpEvent(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(NetDevicePnPEvent);
}

static
VOID
NTAPI
IpMediumShutdown(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_SHUTDOWN_ACTION ShutdownAction)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(ShutdownAction);
}

static
BOOLEAN
NTAPI
IpMediumCheckForHang(
    _In_ NDIS_HANDLE MiniportAdapterContext)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    return FALSE;
}

static
NDIS_STATUS
NTAPI
IpMediumReset(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _Out_ PBOOLEAN AddressingReset)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    *AddressingReset = FALSE;
    return NDIS_STATUS_SUCCESS;
}

/* Hand a frame up as though the link had delivered it. The frame type is
   reported or left unset as the caller asks, because whether the protocol
   can do without it is one of the things under test. */
static
NTSTATUS
IpMediumInject(
    _In_ PIPMEDIUM_ADAPTER Adapter,
    _In_ const IPMEDIUM_INJECT *Request,
    _In_ ULONG RequestLength)
{
    PNET_BUFFER_LIST Nbl;
    PUCHAR Buffer;
    PMDL Mdl;

    if (RequestLength < FIELD_OFFSET(IPMEDIUM_INJECT, Data) ||
        Request->DataLength == 0 ||
        Request->DataLength > IPMEDIUM_MAX_INJECT ||
        RequestLength - FIELD_OFFSET(IPMEDIUM_INJECT, Data) < Request->DataLength)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Buffer = ExAllocatePoolWithTag(NonPagedPool, Request->DataLength, IPMEDIUM_TAG);
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlCopyMemory(Buffer, Request->Data, Request->DataLength);

    Mdl = NdisAllocateMdl(Adapter->MiniportHandle, Buffer, Request->DataLength);
    if (!Mdl)
    {
        ExFreePoolWithTag(Buffer, IPMEDIUM_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Nbl = NdisAllocateNetBufferAndNetBufferList(Adapter->NblPool, 0, 0, Mdl, 0,
                                               Request->DataLength);
    if (!Nbl)
    {
        NdisFreeMdl(Mdl);
        ExFreePoolWithTag(Buffer, IPMEDIUM_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    NET_BUFFER_LIST_INFO(Nbl, NetBufferListFrameType) =
        (PVOID)(ULONG_PTR)Request->FrameType;
    Nbl->SourceHandle = Adapter->MiniportHandle;

    InterlockedIncrement(&Adapter->SendsInFlight);
    Adapter->State.IndicatedCount++;
    NdisMIndicateReceiveNetBufferLists(Adapter->MiniportHandle, Nbl,
                                       NDIS_DEFAULT_PORT_NUMBER, 1, 0);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
IpMediumDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PIPMEDIUM_ADAPTER Adapter = IpMediumAdapter;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Written = 0;
    ULONG OutLength;
    ULONG Length;

    UNREFERENCED_PARAMETER(DeviceObject);

    switch (Stack->MajorFunction)
    {
        case IRP_MJ_CREATE:
        case IRP_MJ_CLOSE:
            break;

        case IRP_MJ_DEVICE_CONTROL:
            OutLength = Stack->Parameters.DeviceIoControl.OutputBufferLength;
            if (!Adapter)
            {
                Status = STATUS_DEVICE_NOT_READY;
                break;
            }

            switch (Stack->Parameters.DeviceIoControl.IoControlCode)
            {
                case IOCTL_IPMEDIUM_GET_STATE:
                    if (OutLength < sizeof(IPMEDIUM_STATE))
                    {
                        Status = STATUS_BUFFER_TOO_SMALL;
                        break;
                    }
                    NdisAcquireSpinLock(&Adapter->Lock);
                    RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, &Adapter->State,
                                  sizeof(IPMEDIUM_STATE));
                    NdisReleaseSpinLock(&Adapter->Lock);
                    Written = sizeof(IPMEDIUM_STATE);
                    break;

                case IOCTL_IPMEDIUM_GET_OIDS:
                    NdisAcquireSpinLock(&Adapter->Lock);
                    Length = Adapter->State.OidRecordCount * sizeof(IPMEDIUM_OID_RECORD);
                    if (OutLength < Length)
                    {
                        NdisReleaseSpinLock(&Adapter->Lock);
                        Status = STATUS_BUFFER_TOO_SMALL;
                        break;
                    }
                    RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, Adapter->Oids, Length);
                    NdisReleaseSpinLock(&Adapter->Lock);
                    Written = Length;
                    break;

                case IOCTL_IPMEDIUM_GET_SENDS:
                    NdisAcquireSpinLock(&Adapter->Lock);
                    Length = Adapter->State.SendRecordCount * sizeof(IPMEDIUM_SEND_RECORD);
                    if (OutLength < Length)
                    {
                        NdisReleaseSpinLock(&Adapter->Lock);
                        Status = STATUS_BUFFER_TOO_SMALL;
                        break;
                    }
                    RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, Adapter->Sends, Length);
                    NdisReleaseSpinLock(&Adapter->Lock);
                    Written = Length;
                    break;

                case IOCTL_IPMEDIUM_INJECT:
                    Status = IpMediumInject(Adapter, Irp->AssociatedIrp.SystemBuffer,
                                            Stack->Parameters.DeviceIoControl.InputBufferLength);
                    break;

                case IOCTL_IPMEDIUM_RESET:
                    NdisAcquireSpinLock(&Adapter->Lock);
                    Adapter->State.OidRecordCount = 0;
                    Adapter->State.SendRecordCount = 0;
                    NdisReleaseSpinLock(&Adapter->Lock);
                    break;

                default:
                    Status = STATUS_INVALID_DEVICE_REQUEST;
                    break;
            }
            break;

        default:
            Status = STATUS_INVALID_DEVICE_REQUEST;
            break;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Written;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
VOID
NTAPI
IpMediumUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);

    if (IpMediumDeviceHandle)
        NdisDeregisterDeviceEx(IpMediumDeviceHandle);
    NdisMDeregisterMiniportDriver(IpMediumDriverHandle);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS Characteristics;
    NDIS_DEVICE_OBJECT_ATTRIBUTES DeviceAttributes;
    PDRIVER_DISPATCH Dispatch[IRP_MJ_MAXIMUM_FUNCTION + 1];
    NDIS_STRING DeviceName, SymbolicName;
    NDIS_STATUS Status;

    RtlZeroMemory(&Characteristics, sizeof(Characteristics));
    Characteristics.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    Characteristics.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics.Header.Size = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_1;
    Characteristics.MajorNdisVersion = 6;
    Characteristics.MinorNdisVersion = 0;
    Characteristics.MajorDriverVersion = 1;
    Characteristics.InitializeHandlerEx = IpMediumInitialize;
    Characteristics.HaltHandlerEx = IpMediumHalt;
    Characteristics.UnloadHandler = IpMediumUnload;
    Characteristics.PauseHandler = IpMediumPause;
    Characteristics.RestartHandler = IpMediumRestart;
    Characteristics.OidRequestHandler = IpMediumOidRequest;
    Characteristics.CancelOidRequestHandler = IpMediumCancelOidRequest;
    Characteristics.SendNetBufferListsHandler = IpMediumSend;
    Characteristics.ReturnNetBufferListsHandler = IpMediumReturn;
    Characteristics.CancelSendHandler = IpMediumCancelSend;
    Characteristics.DevicePnPEventNotifyHandler = IpMediumPnpEvent;
    Characteristics.ShutdownHandlerEx = IpMediumShutdown;
    Characteristics.CheckForHangHandlerEx = IpMediumCheckForHang;
    Characteristics.ResetHandlerEx = IpMediumReset;

    Status = NdisMRegisterMiniportDriver(DriverObject, RegistryPath, NULL,
                                         &Characteristics, &IpMediumDriverHandle);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    RtlZeroMemory(Dispatch, sizeof(Dispatch));
    Dispatch[IRP_MJ_CREATE] = IpMediumDispatch;
    Dispatch[IRP_MJ_CLOSE] = IpMediumDispatch;
    Dispatch[IRP_MJ_DEVICE_CONTROL] = IpMediumDispatch;

    NdisInitUnicodeString(&DeviceName, IPMEDIUM_DEVICE_NAME);
    NdisInitUnicodeString(&SymbolicName, IPMEDIUM_SYMBOLIC_NAME);

    RtlZeroMemory(&DeviceAttributes, sizeof(DeviceAttributes));
    DeviceAttributes.Header.Type = NDIS_OBJECT_TYPE_DEVICE_OBJECT_ATTRIBUTES;
    DeviceAttributes.Header.Revision = NDIS_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
    DeviceAttributes.Header.Size = NDIS_SIZEOF_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
    DeviceAttributes.DeviceName = &DeviceName;
    DeviceAttributes.SymbolicName = &SymbolicName;
    DeviceAttributes.MajorFunctions = Dispatch;

    Status = NdisRegisterDeviceEx(IpMediumDriverHandle, &DeviceAttributes,
                                  &IpMediumDeviceObject, &IpMediumDeviceHandle);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        NdisMDeregisterMiniportDriver(IpMediumDriverHandle);
        return Status;
    }

    return STATUS_SUCCESS;
}
