/*
 * PROJECT:     LiberNT user-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Measurement probe for the undocumented WFP injection and option calls
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "wfp_probe.h"

#define PROBE_PORT 51515
#define PROBE_TCP_PORT 51516

static
VOID
FindInterfaces(
    _Out_ PWFPPROBE_SETUP Setup)
{
    PIP_ADAPTER_ADDRESSES Addresses = NULL;
    PIP_ADAPTER_ADDRESSES Adapter;
    ULONG Size = 32768;
    ULONG Error;

    Addresses = malloc(Size);
    if (Addresses == NULL)
    {
        return;
    }
    Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_MULTICAST,
                                 NULL, Addresses, &Size);
    if (Error != NO_ERROR)
    {
        trace("GetAdaptersAddresses failed %lu\n", Error);
        free(Addresses);
        return;
    }

    for (Adapter = Addresses; Adapter != NULL; Adapter = Adapter->Next)
    {
        if (Adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
        {
            if (Setup->LoopbackIndex == 0)
            {
                Setup->LoopbackIndex = Adapter->IfIndex;
                Setup->LoopbackLuid = Adapter->Luid.Value;
            }
        }
        else if (Setup->RealIndex == 0 && Adapter->OperStatus == IfOperStatusUp &&
                 Adapter->FirstUnicastAddress != NULL)
        {
            struct sockaddr_in *Address =
                (struct sockaddr_in *)Adapter->FirstUnicastAddress->Address.lpSockaddr;

            Setup->RealIndex = Adapter->IfIndex;
            Setup->RealLuid = Adapter->Luid.Value;
            Setup->LocalAddress = ntohl(Address->sin_addr.s_addr);
        }
    }
    free(Addresses);
}

static
SOCKET
BindUdp(
    _In_ USHORT Port)
{
    struct sockaddr_in Address;
    SOCKET Socket;
    DWORD Timeout = 2000;

    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (Socket == INVALID_SOCKET)
    {
        return INVALID_SOCKET;
    }
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_port = htons(Port);
    Address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(Socket, (struct sockaddr *)&Address, sizeof(Address)) != 0)
    {
        trace("bind of UDP %u failed %d\n", Port, WSAGetLastError());
        closesocket(Socket);
        return INVALID_SOCKET;
    }
    setsockopt(Socket, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
    return Socket;
}

/* each injected datagram carries its own eight bytes, so the log says which of the four arrived */
static
VOID
DrainReceived(
    _In_ SOCKET Socket)
{
    CHAR Data[64];
    struct sockaddr_in From;
    int FromLength;
    int Length;
    int Count = 0;

    for (;;)
    {
        FromLength = sizeof(From);
        Length = recvfrom(Socket, Data, sizeof(Data) - 1, 0, (struct sockaddr *)&From, &FromLength);
        if (Length <= 0)
        {
            trace("PROBE B: recvfrom returned %d, error %d after %d datagram(s)\n",
                  Length, WSAGetLastError(), Count);
            return;
        }
        Data[Length] = '\0';
        Count++;
        trace("PROBE B: received \"%s\" (%d bytes) from %s:%u\n", Data, Length,
              inet_ntoa(From.sin_addr), ntohs(From.sin_port));
    }
}

/* accept, but not for ever: a case that never connects must report that, not stop the run */
static
SOCKET
ProbeAcceptWithin(
    SOCKET Listener,
    int Seconds)
{
    struct timeval Wait;
    fd_set Ready;
    int Count;

    FD_ZERO(&Ready);
    FD_SET(Listener, &Ready);
    Wait.tv_sec = Seconds;
    Wait.tv_usec = 0;
    Count = select(0, &Ready, NULL, NULL, &Wait);
    if (Count <= 0)
    {
        trace("PROBE: nothing to accept after %d s (select returned %d, error %d)\n",
              Seconds, Count, WSAGetLastError());
        return INVALID_SOCKET;
    }
    return accept(Listener, NULL, NULL);
}

START_TEST(WfpProbe)
{
    /* every line is wanted even when the run is killed on a timeout, so nothing waits in a buffer */
    WFPPROBE_SETUP Setup;
    WSADATA WsaData;
    SOCKET Receiver;
    SOCKET Listener;
    SOCKET Client;
    SOCKET Accepted;
    SOCKET Sender;
    struct sockaddr_in Address;
    DWORD Length;
    DWORD Timeout;
    int Error;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0)
    {
        ok(FALSE, "no winsock: the probe cannot run\n");
        return;
    }

    ZeroMemory(&Setup, sizeof(Setup));
    FindInterfaces(&Setup);
    Setup.LocalPort = PROBE_PORT;
    Setup.RemotePort = PROBE_PORT;
    /* the gateway of the lab network, which is reachable and not this machine */
    Setup.RemoteAddress = 0x0a000202;
    trace("PROBE: loopback interface %lu, real interface %lu, local address %08lx\n",
          Setup.LoopbackIndex, Setup.RealIndex, Setup.LocalAddress);

    KmtLoadDriver(L"wfpprobe", FALSE);
    KmtOpenDriver();

    Length = sizeof(Setup);
    Error = KmtSendBufferToDriver(IOCTL_WFPPROBE_SETUP, &Setup, sizeof(Setup), &Length);
    ok_eq_int(Error, ERROR_SUCCESS);

    /* A: the send injection with a source that is not ours */
    Error = KmtSendToDriver(IOCTL_WFPPROBE_SEND_FOREIGN);
    ok_eq_int(Error, ERROR_SUCCESS);

    /* B: the four receive injections, with a socket waiting for them */
    Receiver = BindUdp(PROBE_PORT);
    if (Receiver != INVALID_SOCKET)
    {
        Error = KmtSendToDriver(IOCTL_WFPPROBE_RECV_INJECT);
        ok_eq_int(Error, ERROR_SUCCESS);
        DrainReceived(Receiver);
        closesocket(Receiver);
    }

    /* C: the classify options and the packet list security information, over one datagram and one
       connect, so all three layers are reached */
    Error = KmtSendToDriver(IOCTL_WFPPROBE_OPTIONS_ARM);
    ok_eq_int(Error, ERROR_SUCCESS);
    Sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (Sender != INVALID_SOCKET)
    {
        ZeroMemory(&Address, sizeof(Address));
        Address.sin_family = AF_INET;
        Address.sin_port = htons(PROBE_PORT);
        Address.sin_addr.s_addr = htonl(0x7f000001);
        sendto(Sender, "PROBEC01", 8, 0, (struct sockaddr *)&Address, sizeof(Address));
        closesocket(Sender);
    }
    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_port = htons(PROBE_TCP_PORT);
    Address.sin_addr.s_addr = htonl(0x7f000001);
    if (Listener != INVALID_SOCKET &&
        bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) == 0 &&
        listen(Listener, 4) == 0)
    {
        Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (Client != INVALID_SOCKET)
        {
            Error = connect(Client, (struct sockaddr *)&Address, sizeof(Address));
            trace("PROBE C: connect returned %d, error %d\n", Error, WSAGetLastError());
            /* accept it, or the backlog still holds it when case D connects and that connect is
               refused before a flow is ever established */
            Accepted = ProbeAcceptWithin(Listener, 20);
            if (Accepted != INVALID_SOCKET)
            {
                closesocket(Accepted);
            }
            closesocket(Client);
        }
    }
    Error = KmtSendToDriver(IOCTL_WFPPROBE_OPTIONS_DONE);
    ok_eq_int(Error, ERROR_SUCCESS);

    /* D: a flow aborted from the established classify while the connect is still pending */
    Error = KmtSendToDriver(IOCTL_WFPPROBE_ABORT_ARM);
    ok_eq_int(Error, ERROR_SUCCESS);
    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Client != INVALID_SOCKET && Listener != INVALID_SOCKET)
    {
        /* a listener of this test's own, so the connect reaches a flow rather than a refusal:
           on 127.0.0.1:51516, which is where the listener above sits */
        Error = connect(Client, (struct sockaddr *)&Address, sizeof(Address));
        trace("PROBE D: connect returned %d, error %d\n", Error, WSAGetLastError());
        if (Error == 0)
        {
            CHAR Data[16];
            int Received;

            /* the abort should end this connection; if it does not, nothing is ever sent on it, so
               the wait is bounded and the timeout is reported rather than hanging the run */
            Timeout = 20000;
            (VOID)setsockopt(Client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout,
                             sizeof(Timeout));
            Received = recv(Client, Data, sizeof(Data), 0);
            Error = WSAGetLastError();
            if (Received < 0 && Error == WSAETIMEDOUT)
            {
                trace("PROBE D: the connect succeeded and nothing happened to the connection in "
                      "20 s: the abort did not end it\n");
            }
            else
            {
                trace("PROBE D: the connect succeeded; recv returned %d, error %d\n",
                      Received, Error);
            }
        }
        closesocket(Client);
    }
    Error = KmtSendToDriver(IOCTL_WFPPROBE_ABORT_DONE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Listener != INVALID_SOCKET)
    {
        closesocket(Listener);
    }

    (VOID)KmtSendToDriver(IOCTL_WFPPROBE_TEARDOWN);
    KmtCloseDriver();
    KmtUnloadDriver();
    WSACleanup();
}
