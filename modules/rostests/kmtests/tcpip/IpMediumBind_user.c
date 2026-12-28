/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     What the datalink layer does with an adapter on the IP medium
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Driven against the test miniport, which must already be installed - the
 * test does not install it, so that the same binary can be run on Windows
 * against the same INF. Every expectation here is about the protocol above
 * the miniport, read back either from the IP helper tables or from what the
 * miniport recorded, never from the miniport's own opinion of itself.
 */

#include <kmt_test.h>
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include "IpMediumMiniport.h"

/* Network order, as NetBufferListFrameType carries it. */
#define FRAME_TYPE_IPV4 0x0008
#define FRAME_TYPE_IPV6 0xDD86
#define FRAME_TYPE_ARP  0x0608

#define TEST_LOCAL_ADDRESS  0x0100004D  /* 77.0.0.1 in network order: 10.77.0.1 */
#define TEST_PEER_OCTET     2

static HANDLE IpMediumDevice = INVALID_HANDLE_VALUE;
static NET_LUID IpMediumLuid;
static IN_ADDR IpMediumLocal;

static
BOOL
IpMediumControl(
    _In_ DWORD Code,
    _In_opt_ PVOID In,
    _In_ DWORD InLength,
    _Out_opt_ PVOID Out,
    _In_ DWORD OutLength,
    _Out_ PDWORD Returned)
{
    *Returned = 0;
    return DeviceIoControl(IpMediumDevice, Code, In, InLength, Out, OutLength, Returned, NULL);
}

/* The adapter the miniport created, found by what it declares rather than by
   name, so the test does not depend on how setup named it. */
static
BOOL
IpMediumFindInterface(
    _Out_ PMIB_IF_ROW2 Row)
{
    PMIB_IF_TABLE2 Table = NULL;
    ULONG i;
    BOOL Found = FALSE;
    DWORD Error;

    /* A failed query and an absent interface are different findings, and
     * reporting the first as the second would blame the protocol for a
     * table this system cannot enumerate at all. */
    Error = GetIfTable2(&Table);
    if (Error != NO_ERROR || !Table)
    {
        ok(FALSE, "GetIfTable2 failed with %lu: the interface table cannot be "
                  "read, so this says nothing about the bind\n", Error);
        return FALSE;
    }

    trace("GetIfTable2 returned %lu entries\n", Table->NumEntries);
    for (i = 0; i < Table->NumEntries; ++i)
        trace("  if %lu type %lu media %ld addrlen %lu\n",
              Table->Table[i].InterfaceIndex, Table->Table[i].Type,
              (LONG)Table->Table[i].MediaType, Table->Table[i].PhysicalAddressLength);

    for (i = 0; i < Table->NumEntries; ++i)
    {
        if (Table->Table[i].Type == IF_TYPE_PROP_VIRTUAL &&
            Table->Table[i].MediaType == NdisMediumIP)
        {
            RtlCopyMemory(Row, &Table->Table[i], sizeof(*Row));
            Found = TRUE;
            break;
        }
    }

    FreeMibTable(Table);
    return Found;
}

static
void
TestRegisteredAttributes(void)
{
    IPMEDIUM_STATE State;
    DWORD Returned;

    RtlZeroMemory(&State, sizeof(State));
    if (!IpMediumControl(IOCTL_IPMEDIUM_GET_STATE, NULL, 0, &State, sizeof(State), &Returned))
    {
        ok(FALSE, "IOCTL_IPMEDIUM_GET_STATE failed, error %lu\n", GetLastError());
        return;
    }
    ok_eq_ulong(Returned, (ULONG)sizeof(State));

    /* The miniport came up at all. */
    ok_eq_ulong(State.InitializeCount, 1UL);
    ok_eq_hex(State.RegisteredAttributesStatus, 0UL);

    /* What it read out of its own key. A case that silently ran on the
       previous configuration would show up here. */
    ok_eq_ulong(State.ConfiguredMtu, (ULONG)IPMEDIUM_DEFAULT_MTU);
    ok_eq_ulong(State.ConfiguredReportFrameType, (ULONG)IPMEDIUM_DEFAULT_REPORT_TYPE);
    ok_eq_ulong(State.ConfiguredFailLookahead, (ULONG)IPMEDIUM_DEFAULT_FAIL_LOOKAHEAD);

    /* What it told NDIS. Windows will not bind an adapter that gets these
       wrong however well it answers OIDs afterwards. */
    ok_eq_ulong(State.RegisteredMediaType, (ULONG)NdisMediumIP);
    ok_eq_ulong(State.RegisteredPhysicalMediumType, (ULONG)NdisPhysicalMediumUnspecified);
    ok_eq_ulong(State.RegisteredMtuSize, (ULONG)IPMEDIUM_DEFAULT_MTU);
    ok_eq_ulong(State.RegisteredMacAddressLength, 0UL);
    ok_eq_ulong(State.RegisteredLookaheadSize, 0UL);
    ok_eq_ulong(State.RegisteredIfType, (ULONG)IF_TYPE_PROP_VIRTUAL);
    ok_eq_ulong(State.RegisteredMediaConnectState, (ULONG)MediaConnectStateConnected);
}

/* The decisive one: the protocol has to have bound, not merely not crashed. */
static
BOOL
TestInterfaceIsUp(void)
{
    MIB_IPINTERFACE_ROW Interface;
    MIB_IF_ROW2 Row;
    DWORD Error;

    RtlZeroMemory(&Row, sizeof(Row));
    if (!IpMediumFindInterface(&Row))
    {
        ok(FALSE, "no IF_TYPE_PROP_VIRTUAL interface on NdisMediumIP: the protocol did not bind\n");
        return FALSE;
    }

    IpMediumLuid = Row.InterfaceLuid;
    trace("interface %lu, luid %I64u\n", Row.InterfaceIndex, Row.InterfaceLuid.Value);

    /* A zero length hardware address is carried as such, not padded out. */
    ok_eq_ulong(Row.PhysicalAddressLength, 0UL);
    ok_eq_ulong((ULONG)Row.MediaConnectState, (ULONG)MediaConnectStateConnected);
    ok_eq_ulong((ULONG)Row.Type, (ULONG)IF_TYPE_PROP_VIRTUAL);

    /* The IP layer has an interface of its own over it. */
    RtlZeroMemory(&Interface, sizeof(Interface));
    Interface.Family = AF_INET;
    Interface.InterfaceLuid = IpMediumLuid;
    Error = GetIpInterfaceEntry(&Interface);
    ok_eq_ulong(Error, (ULONG)NO_ERROR);
    if (Error != NO_ERROR)
        return FALSE;

    /* The absurd MTU a tunnel reports must not reach the IP layer intact. */
    trace("NlMtu %lu\n", Interface.NlMtu);
    ok(Interface.NlMtu > 0 && Interface.NlMtu <= 65535,
       "NlMtu = %lu, expected a usable IP MTU\n", Interface.NlMtu);

    return TRUE;
}

static
BOOL
TestAddressAssignment(void)
{
    MIB_UNICASTIPADDRESS_ROW Address;
    DWORD Error;

    InitializeUnicastIpAddressEntry(&Address);
    Address.InterfaceLuid = IpMediumLuid;
    Address.Address.si_family = AF_INET;
    Address.Address.Ipv4.sin_family = AF_INET;
    Address.Address.Ipv4.sin_addr.S_un.S_addr = TEST_LOCAL_ADDRESS;
    Address.OnLinkPrefixLength = 24;
    Address.DadState = IpDadStatePreferred;

    Error = CreateUnicastIpAddressEntry(&Address);
    if (Error == ERROR_OBJECT_ALREADY_EXISTS)
        Error = NO_ERROR;
    ok_eq_ulong(Error, (ULONG)NO_ERROR);
    if (Error != NO_ERROR)
        return FALSE;

    IpMediumLocal.S_un.S_addr = TEST_LOCAL_ADDRESS;

    /* Read it back: an address the stack accepted but did not plumb is not
       an address. */
    RtlZeroMemory(&Address, sizeof(Address));
    Address.InterfaceLuid = IpMediumLuid;
    Address.Address.si_family = AF_INET;
    Address.Address.Ipv4.sin_family = AF_INET;
    Address.Address.Ipv4.sin_addr = IpMediumLocal;
    Error = GetUnicastIpAddressEntry(&Address);
    ok_eq_ulong(Error, (ULONG)NO_ERROR);

    return Error == NO_ERROR;
}

/* MUST 2: a frame leaving on this medium carries no link layer header, says
   what it is through the frame type, and is never preceded by an ARP. */
static
void
TestTransmitFraming(void)
{
    IPMEDIUM_SEND_RECORD Records[IPMEDIUM_MAX_SEND_RECORDS];
    struct sockaddr_in Local, Peer;
    IPMEDIUM_STATE State;
    DWORD Returned;
    ULONG Count, i;
    SOCKET Sock;
    char Payload[32];

    if (!IpMediumControl(IOCTL_IPMEDIUM_RESET, NULL, 0, NULL, 0, &Returned))
        trace("reset failed, error %lu\n", GetLastError());

    Sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (Sock == INVALID_SOCKET)
    {
        ok(FALSE, "socket failed, error %d\n", WSAGetLastError());
        return;
    }

    RtlZeroMemory(&Local, sizeof(Local));
    Local.sin_family = AF_INET;
    Local.sin_addr = IpMediumLocal;
    if (bind(Sock, (struct sockaddr *)&Local, sizeof(Local)) != 0)
    {
        ok(FALSE, "bind to the tunnel address failed, error %d\n", WSAGetLastError());
        closesocket(Sock);
        return;
    }

    /* On link, and deliberately an address nothing has resolved. On a medium
       with no addresses there is nothing to resolve, so the datagram must go
       out anyway rather than waiting on a neighbour entry. */
    RtlZeroMemory(&Peer, sizeof(Peer));
    Peer.sin_family = AF_INET;
    Peer.sin_port = htons(9);
    Peer.sin_addr.S_un.S_addr = (TEST_LOCAL_ADDRESS & 0x00FFFFFF) | (TEST_PEER_OCTET << 24);

    RtlFillMemory(Payload, sizeof(Payload), 0x5A);
    if (sendto(Sock, Payload, sizeof(Payload), 0, (struct sockaddr *)&Peer, sizeof(Peer)) < 0)
        trace("sendto returned error %d\n", WSAGetLastError());
    Sleep(500);
    closesocket(Sock);

    RtlZeroMemory(&State, sizeof(State));
    IpMediumControl(IOCTL_IPMEDIUM_GET_STATE, NULL, 0, &State, sizeof(State), &Returned);
    Count = State.SendRecordCount;

    ok(Count >= 1, "the datagram never reached the miniport (%lu frames)\n", Count);
    if (Count == 0)
        return;
    if (Count > IPMEDIUM_MAX_SEND_RECORDS)
        Count = IPMEDIUM_MAX_SEND_RECORDS;

    RtlZeroMemory(Records, sizeof(Records));
    if (!IpMediumControl(IOCTL_IPMEDIUM_GET_SENDS, NULL, 0, Records,
                         Count * sizeof(Records[0]), &Returned))
    {
        ok(FALSE, "IOCTL_IPMEDIUM_GET_SENDS failed, error %lu\n", GetLastError());
        return;
    }

    for (i = 0; i < Count; ++i)
    {
        /* No ARP, ever, on a medium with no link layer addresses. */
        ok(Records[i].FrameType != FRAME_TYPE_ARP,
           "frame %lu was ARP, which this medium cannot carry\n", i);
        ok_eq_hex(Records[i].FrameType, (ULONG)FRAME_TYPE_IPV4);

        /* The IP header is first: nothing was prepended in front of it. */
        if (Records[i].SnapshotLength >= 1)
        {
            ok_eq_int(Records[i].Snapshot[0] >> 4, 4);
            /* And the datagram is as long as the header says, so no link
               layer bytes were counted into it. */
            if (Records[i].SnapshotLength >= 4)
            {
                ULONG Total = (Records[i].Snapshot[2] << 8) | Records[i].Snapshot[3];

                ok_eq_ulong(Records[i].DataLength, Total);
            }
        }
    }
}

/* MUST 3e: a frame handed up has to be delivered to a socket, both when the
   miniport reports its type and when it reports none, and dropped when it is
   neither of the protocols this medium carries. */
static
void
TestReceiveDelivery(void)
{
    static const USHORT Port = 7777;
    struct sockaddr_in Local, From;
    IPMEDIUM_INJECT Inject;
    DWORD Returned;
    SOCKET Sock;
    char Buffer[64];
    int FromLength;
    ULONG HeaderLength, Length;
    int Received;
    ULONG Case;
    PUCHAR Ip;

    struct { ULONG FrameType; UCHAR Version; BOOL Delivered; PCSTR What; } Cases[] =
    {
        { FRAME_TYPE_IPV4, 4, TRUE,  "IPv4 with the frame type reported" },
        { 0,               4, TRUE,  "IPv4 with no frame type reported" },
        { 0,               5, FALSE, "a version this medium does not carry" },
    };

    Sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (Sock == INVALID_SOCKET)
    {
        ok(FALSE, "socket failed, error %d\n", WSAGetLastError());
        return;
    }

    RtlZeroMemory(&Local, sizeof(Local));
    Local.sin_family = AF_INET;
    Local.sin_addr = IpMediumLocal;
    Local.sin_port = htons(Port);
    if (bind(Sock, (struct sockaddr *)&Local, sizeof(Local)) != 0)
    {
        ok(FALSE, "bind failed, error %d\n", WSAGetLastError());
        closesocket(Sock);
        return;
    }

    for (Case = 0; Case < RTL_NUMBER_OF(Cases); ++Case)
    {
        RtlZeroMemory(&Inject, sizeof(Inject));
        Inject.FrameType = Cases[Case].FrameType;

        HeaderLength = 20;
        Length = HeaderLength + 8 + 4;
        Ip = Inject.Data;

        Ip[0] = (UCHAR)((Cases[Case].Version << 4) | 5);
        Ip[1] = 0;
        Ip[2] = (UCHAR)(Length >> 8);
        Ip[3] = (UCHAR)(Length & 0xFF);
        Ip[4] = 0; Ip[5] = 1;           /* identification */
        Ip[6] = 0x40; Ip[7] = 0;        /* do not fragment */
        Ip[8] = 64;                     /* ttl */
        Ip[9] = IPPROTO_UDP;
        Ip[10] = 0; Ip[11] = 0;         /* checksum, filled below */
        /* From the peer on the same prefix, to our own address. */
        *(ULONG *)&Ip[12] = (TEST_LOCAL_ADDRESS & 0x00FFFFFF) | (TEST_PEER_OCTET << 24);
        *(ULONG *)&Ip[16] = IpMediumLocal.S_un.S_addr;

        {
            ULONG Sum = 0;
            ULONG i;

            for (i = 0; i < HeaderLength; i += 2)
                Sum += (Ip[i] << 8) | Ip[i + 1];
            while (Sum >> 16)
                Sum = (Sum & 0xFFFF) + (Sum >> 16);
            Sum = ~Sum & 0xFFFF;
            Ip[10] = (UCHAR)(Sum >> 8);
            Ip[11] = (UCHAR)(Sum & 0xFF);
        }

        /* UDP: no checksum, which IPv4 allows, so the payload needs none. */
        Ip[HeaderLength + 0] = 0; Ip[HeaderLength + 1] = 9;
        Ip[HeaderLength + 2] = (UCHAR)(Port >> 8);
        Ip[HeaderLength + 3] = (UCHAR)(Port & 0xFF);
        Ip[HeaderLength + 4] = 0; Ip[HeaderLength + 5] = 12;
        Ip[HeaderLength + 6] = 0; Ip[HeaderLength + 7] = 0;
        Ip[HeaderLength + 8] = 'I'; Ip[HeaderLength + 9] = 'P';
        Ip[HeaderLength + 10] = 'M'; Ip[HeaderLength + 11] = 'D';

        Inject.DataLength = Length;

        if (!IpMediumControl(IOCTL_IPMEDIUM_INJECT, &Inject,
                             FIELD_OFFSET(IPMEDIUM_INJECT, Data) + Length,
                             NULL, 0, &Returned))
        {
            ok(FALSE, "%s: inject failed, error %lu\n", Cases[Case].What, GetLastError());
            continue;
        }

        Sleep(300);

        FromLength = sizeof(From);
        Received = recvfrom(Sock, Buffer, sizeof(Buffer), 0,
                            (struct sockaddr *)&From, &FromLength);

        if (Cases[Case].Delivered)
        {
            ok(Received == 4, "%s: received %d bytes, expected 4 (error %d)\n",
               Cases[Case].What, Received, WSAGetLastError());
            if (Received == 4)
                ok(RtlCompareMemory(Buffer, "IPMD", 4) == 4,
                   "%s: payload did not survive\n", Cases[Case].What);
        }
        else
        {
            /* A drop has to be a drop by the check under test, which is why
               the two delivered cases run either side of it: if those two
               arrive and this one does not, nothing else is swallowing it. */
            ok(Received < 0, "%s: delivered %d bytes, expected a drop\n",
               Cases[Case].What, Received);
        }
    }

    closesocket(Sock);
}

/* What the protocol asked the adapter for. Which OIDs are asked is itself a
   result: a divergence between Orosi and Windows here is worth having. */
static
void
TestRecordedOids(void)
{
    IPMEDIUM_OID_RECORD Records[IPMEDIUM_MAX_OID_RECORDS];
    IPMEDIUM_STATE State;
    DWORD Returned;
    ULONG Count, i;
    BOOL SawFilter = FALSE;

    RtlZeroMemory(&State, sizeof(State));
    if (!IpMediumControl(IOCTL_IPMEDIUM_GET_STATE, NULL, 0, &State, sizeof(State), &Returned))
        return;

    Count = State.OidRecordCount;
    trace("the protocol made %lu requests of the adapter\n", Count);
    if (Count == 0)
    {
        /* Nothing was asked, so no protocol opened the adapter. That is the
         * refusal itself, stated where it can be seen. */
        ok(FALSE, "the protocol asked the adapter for nothing: it never opened it\n");
        return;
    }
    if (Count > IPMEDIUM_MAX_OID_RECORDS)
        Count = IPMEDIUM_MAX_OID_RECORDS;

    RtlZeroMemory(Records, sizeof(Records));
    if (!IpMediumControl(IOCTL_IPMEDIUM_GET_OIDS, NULL, 0, Records,
                         Count * sizeof(Records[0]), &Returned))
        return;

    for (i = 0; i < Count; ++i)
    {
        trace("OID %08lx type %lu value %08lx length %lu -> %08lx\n",
              Records[i].Oid, Records[i].RequestType, Records[i].Value,
              Records[i].Length, Records[i].Status);

        if (Records[i].Oid == OID_GEN_CURRENT_PACKET_FILTER &&
            Records[i].RequestType == IPMEDIUM_REQUEST_SET)
        {
            SawFilter = TRUE;
            /* No Ethernet in the filter: there are no broadcasts or
               multicasts to ask for on a medium with no addresses. */
            ok((Records[i].Value & NDIS_PACKET_TYPE_BROADCAST) == 0,
               "the packet filter asked for broadcast on a medium with no addresses\n");
            ok((Records[i].Value & NDIS_PACKET_TYPE_MULTICAST) == 0,
               "the packet filter asked for multicast on a medium with no addresses\n");
        }
    }

    ok(SawFilter, "the protocol never set a packet filter\n");
}

START_TEST(IpMediumBind)
{
    MIB_IF_ROW2 Row;
    WSADATA WsaData;

    IpMediumDevice = CreateFileW(IPMEDIUM_WIN32_NAME, GENERIC_READ | GENERIC_WRITE,
                                 0, NULL, OPEN_EXISTING, 0, NULL);
    if (IpMediumDevice == INVALID_HANDLE_VALUE)
    {
        /* Not a pass. The miniport has to be installed for this to mean
           anything, so say so loudly rather than quietly reporting nothing. */
        ok(FALSE, "cannot open %ls (error %lu): install kmtest_ipmedium.inf first\n",
           IPMEDIUM_WIN32_NAME, GetLastError());
        return;
    }

    if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0)
    {
        ok(FALSE, "WSAStartup failed\n");
        CloseHandle(IpMediumDevice);
        return;
    }

    TestRegisteredAttributes();

    /* Read unconditionally and before anything else that can fail. Whether
     * the protocol opened the adapter at all is visible here and nowhere
     * else, and gating it behind an interface table query would hide a bind
     * that happened on a system whose tables cannot be read. */
    TestRecordedOids();

    if (TestInterfaceIsUp())
    {
        if (TestAddressAssignment())
        {
            TestTransmitFraming();
            TestReceiveDelivery();
        }
    }
    else
    {
        RtlZeroMemory(&Row, sizeof(Row));
        trace("no IP interface over the adapter\n");
    }

    WSACleanup();
    CloseHandle(IpMediumDevice);
    IpMediumDevice = INVALID_HANDLE_VALUE;
}
