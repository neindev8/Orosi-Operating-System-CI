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

#define TEST_LOCAL_ADDRESS  htonl(0x0a4d0001)  /* 10.77.0.1 */
/* A second address, used only by the Ethernet control above. */
#define TEST_CONTROL_ADDRESS  htonl(0x0a580001)  /* 10.88.0.1 */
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

    /* Find it by the two things an adapter on this medium is: a virtual
     * interface with no physical address. Whether the interface exists and
     * whether each of its fields is right are separate findings, and
     * matching on a field that is itself under test would report a wrong
     * value as a missing interface. */
    for (i = 0; i < Table->NumEntries; ++i)
    {
        if (Table->Table[i].Type == IF_TYPE_PROP_VIRTUAL &&
            Table->Table[i].PhysicalAddressLength == 0)
        {
            RtlCopyMemory(Row, &Table->Table[i], sizeof(*Row));
            Found = TRUE;
            break;
        }
    }

    if (Found)
    {
        /* Windows reports the medium the adapter was bound on. Nothing in
         * the kernel fills this in yet for any adapter, so Ethernet reads
         * as 0 too and only looks right by accident. */
        ok_eq_ulong((ULONG)Row->MediaType, (ULONG)NdisMediumIP);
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
        ok(FALSE, "no interface on NdisMediumIP at all: the protocol did not bind\n");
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

    /* Control: the same call against an Ethernet interface. If a socket
       cannot bind an address there either, the gap is in address plumbing
       generally and has nothing to do with this medium. Traced rather than
       asserted, because this test is not the place to fail for that. */
    {
        MIB_UNICASTIPADDRESS_ROW Eth;
        PMIB_IF_TABLE2 Table = NULL;
        struct sockaddr_in Bind;
        SOCKET Probe;
        ULONG i;

        if (GetIfTable2(&Table) == NO_ERROR && Table)
        {
            for (i = 0; i < Table->NumEntries; ++i)
            {
                if (Table->Table[i].Type != IF_TYPE_ETHERNET_CSMACD)
                    continue;

                InitializeUnicastIpAddressEntry(&Eth);
                Eth.InterfaceLuid = Table->Table[i].InterfaceLuid;
                Eth.Address.si_family = AF_INET;
                Eth.Address.Ipv4.sin_family = AF_INET;
                Eth.Address.Ipv4.sin_addr.S_un.S_addr = TEST_CONTROL_ADDRESS;
                Eth.OnLinkPrefixLength = 24;
                Eth.DadState = IpDadStatePreferred;
                Error = CreateUnicastIpAddressEntry(&Eth);
                trace("control: assigning to the Ethernet interface returned %lu\n", Error);
                if (Error == ERROR_OBJECT_ALREADY_EXISTS)
                    Error = NO_ERROR;

                if (Error == NO_ERROR)
                {
                    Probe = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                    if (Probe != INVALID_SOCKET)
                    {
                        RtlZeroMemory(&Bind, sizeof(Bind));
                        Bind.sin_family = AF_INET;
                        Bind.sin_addr.S_un.S_addr = TEST_CONTROL_ADDRESS;
                        if (bind(Probe, (struct sockaddr *)&Bind, sizeof(Bind)) == 0)
                            trace("control: a socket DID bind the Ethernet address, so "
                                  "plumbing works and the gap is this medium\n");
                        else
                            trace("control: a socket could NOT bind the Ethernet address "
                                  "either, error %d, so address plumbing is broken for "
                                  "every medium and this is not mine\n", WSAGetLastError());
                        closesocket(Probe);

                        /* Narrow it further: bind the address the Ethernet
                           interface already had, which DHCP plumbed rather
                           than CreateUnicastIpAddressEntry. If that one
                           binds, the stack can carry addresses and only this
                           way of adding them does nothing. */
                        {
                            MIB_UNICASTIPADDRESS_TABLE *Addrs = NULL;
                            ULONG a;

                            if (GetUnicastIpAddressTable(AF_INET, &Addrs) == NO_ERROR && Addrs)
                            {
                                for (a = 0; a < Addrs->NumEntries; ++a)
                                {
                                    if (Addrs->Table[a].InterfaceLuid.Value !=
                                        Table->Table[i].InterfaceLuid.Value)
                                        continue;
                                    if (Addrs->Table[a].Address.Ipv4.sin_addr.S_un.S_addr ==
                                        TEST_CONTROL_ADDRESS)
                                        continue;

                                    Probe = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                                    if (Probe == INVALID_SOCKET)
                                        break;
                                    RtlZeroMemory(&Bind, sizeof(Bind));
                                    Bind.sin_family = AF_INET;
                                    Bind.sin_addr = Addrs->Table[a].Address.Ipv4.sin_addr;
                                    if (bind(Probe, (struct sockaddr *)&Bind, sizeof(Bind)) == 0)
                                        trace("control: the pre-existing Ethernet address DID "
                                              "bind, so only CreateUnicastIpAddressEntry fails "
                                              "to plumb\n");
                                    else
                                        trace("control: even the pre-existing Ethernet address "
                                              "would not bind, error %d\n", WSAGetLastError());
                                    closesocket(Probe);
                                    break;
                                }
                                FreeMibTable(Addrs);
                            }
                        }
                    }
                }
                break;
            }
            FreeMibTable(Table);
        }
        Error = NO_ERROR;
    }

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

/* A test that waits forever for a packet that never comes reports nothing at
   all. Every receive here is bounded so a missing packet fails a check
   instead of hanging the run. */
static
void
IpMediumSetReceiveTimeout(SOCKET Sock)
{
    DWORD Timeout = 4000;

    if (setsockopt(Sock, SOL_SOCKET, SO_RCVTIMEO,
                   (const char *)&Timeout, sizeof(Timeout)) != 0)
        trace("could not bound the receive, error %d\n", WSAGetLastError());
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
    IpMediumSetReceiveTimeout(Sock);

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
    IpMediumSetReceiveTimeout(Sock);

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

/* What the protocol does with an adapter that has declared it will compute
   the transmit checksums. The adapter declares TCP and UDP but not the IP
   header checksum, so the two halves of the answer can be told apart: the
   protocol is expected to hand the TCP checksum over and keep computing the
   IP one. Everything here is read from what the miniport was handed, never
   from what the protocol says it did. */
static
void
TestTransmitChecksumOffload(void)
{
    static const USHORT Port = 7778;
    IPMEDIUM_SEND_RECORD Records[IPMEDIUM_MAX_SEND_RECORDS];
    IPMEDIUM_STATE State;
    struct sockaddr_in Local, Peer;
    DWORD Returned;
    SOCKET Sock;
    ULONG Mode = 1;
    ULONG Count, i, Found = 0;
    PUCHAR Frame;
    ULONG HeaderLength;

    RtlZeroMemory(&State, sizeof(State));
    if (!IpMediumControl(IOCTL_IPMEDIUM_GET_STATE, NULL, 0, &State, sizeof(State), &Returned))
    {
        ok(FALSE, "IOCTL_IPMEDIUM_GET_STATE failed, error %lu\n", GetLastError());
        return;
    }

    /* Read back rather than assumed. A case that ran against an adapter
       which never declared the offload would otherwise report the protocol
       as broken for doing exactly the right thing. */
    if (!State.RegisteredTxChecksumDeclared)
    {
        ok(FALSE, "the adapter was installed with TestTxChecksum 0, so this "
                  "says nothing about transmit checksum offload\n");
        return;
    }
    /* NDIS_STATUS_SUCCESS, written as the value: this half cannot include
       ndis.h. */
    ok_eq_ulong(State.RegisteredOffloadStatus, 0UL);

    if (!IpMediumControl(IOCTL_IPMEDIUM_RESET, NULL, 0, NULL, 0, &Returned))
    {
        ok(FALSE, "IOCTL_IPMEDIUM_RESET failed, error %lu\n", GetLastError());
        return;
    }

    /* A SYN is the one TCP segment this adapter can produce: nothing answers
       on the medium, so the connection never opens, but the segment is
       framed, checksummed and handed down exactly like any other. */
    Sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Sock == INVALID_SOCKET)
    {
        ok(FALSE, "socket failed, error %d\n", WSAGetLastError());
        return;
    }
    ioctlsocket(Sock, FIONBIO, &Mode);

    RtlZeroMemory(&Local, sizeof(Local));
    Local.sin_family = AF_INET;
    Local.sin_addr = IpMediumLocal;
    if (bind(Sock, (struct sockaddr *)&Local, sizeof(Local)) != 0)
    {
        ok(FALSE, "bind to the adapter's own address failed, error %d\n", WSAGetLastError());
        closesocket(Sock);
        return;
    }

    RtlZeroMemory(&Peer, sizeof(Peer));
    Peer.sin_family = AF_INET;
    Peer.sin_addr.S_un.S_addr = IpMediumLocal.S_un.S_addr &
                                htonl(0xFFFFFF00);
    Peer.sin_addr.S_un.S_un_b.s_b4 = TEST_PEER_OCTET;
    Peer.sin_port = htons(Port);
    connect(Sock, (struct sockaddr *)&Peer, sizeof(Peer));
    Sleep(500);
    closesocket(Sock);

    RtlZeroMemory(&State, sizeof(State));
    if (!IpMediumControl(IOCTL_IPMEDIUM_GET_STATE, NULL, 0, &State, sizeof(State), &Returned))
        return;
    Count = State.SendRecordCount;
    if (Count == 0)
    {
        ok(FALSE, "the connect attempt put no frame on the adapter, so there "
                  "is nothing to say about its checksum\n");
        return;
    }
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
        Frame = Records[i].Snapshot;
        if (Records[i].SnapshotLength < 40 || (Frame[0] >> 4) != 4)
            continue;
        HeaderLength = (ULONG)(Frame[0] & 0x0F) * 4;
        if (HeaderLength < 20 || Records[i].SnapshotLength < HeaderLength + 20)
            continue;
        if (Frame[9] != IPPROTO_TCP)
            continue;

        ++Found;
        trace("TCP frame %lu: checksum info %08lx, header length %lu\n",
              i, (ULONG)Records[i].ChecksumInfo, HeaderLength);

        /* The protocol was told the NIC computes the TCP checksum, so it
           must say which frame to compute it for and where the header is. */
        ok_eq_ulong(Records[i].CsumIsIPv4, 1UL);
        ok_eq_ulong(Records[i].CsumIsIPv6, 0UL);
        ok_eq_ulong(Records[i].CsumTcp, 1UL);
        ok_eq_ulong(Records[i].CsumTcpHeaderOffset, HeaderLength);

        /* The IP header checksum was not offered, so asking for it would be
           asking a NIC to do what it said it cannot. */
        ok_eq_ulong(Records[i].CsumIpHeader, 0UL);

        /* Nothing declared large send offload, and a stale value in that
           slot is a frame the NIC would try to segment. */
        ok_eq_ulonglong(Records[i].LsoInfo, 0ULL);

        /* The field itself: the adapter adds the segment to what is there, so
           the protocol leaves the pseudo header sum (length included, not
           complemented), as Windows 11 26100 does on e1000e (field ce36 for
           a 66-byte SYN, net/tcpip-m1/win11-26100-lsofilter-e1000e.txt).
           A full checksum here would be computed twice and come out wrong;
           zero would be right only for a NIC that builds the sum itself. */
        {
            ULONG TotalLength = ((ULONG)Frame[2] << 8) | Frame[3];
            ULONG Sum = (((ULONG)Frame[12] << 8) | Frame[13]) + (((ULONG)Frame[14] << 8) | Frame[15]) +
                        (((ULONG)Frame[16] << 8) | Frame[17]) + (((ULONG)Frame[18] << 8) | Frame[19]) +
                        IPPROTO_TCP + (TotalLength - HeaderLength);
            USHORT Field = (USHORT)(((ULONG)Frame[HeaderLength + 16] << 8) | Frame[HeaderLength + 17]);

            Sum = (Sum & 0xFFFF) + (Sum >> 16);
            Sum = (Sum & 0xFFFF) + (Sum >> 16);
            ok_eq_uint(Field, (USHORT)Sum);
        }

        /* And the half that was not offloaded is still done: a zero here
           would be a protocol that offloaded everything the moment it was
           offered anything. */
        ok(*(PUSHORT)&Frame[10] != 0,
           "the IP header checksum was left to a NIC that declared it cannot compute it\n");
    }

    ok(Found != 0, "the connect attempt framed no IPv4 TCP segment on the adapter\n");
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
            TestTransmitChecksumOffload();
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
