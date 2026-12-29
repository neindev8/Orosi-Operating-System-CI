/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     LGPL-2.1+ (https://spdx.org/licenses/LGPL-2.1+)
 * PURPOSE:     Test for IOCTL_AFD_SEND/IOCTL_AFD_SEND_DATAGRAM
 * COPYRIGHT:   Copyright 2015 Thomas Faber (thomas.faber@reactos.org)
 */

#include "precomp.h"

static
void
TestSend(void)
{
    NTSTATUS Status;
    HANDLE SocketHandle;
    CHAR Buffer[32];
    struct sockaddr_in addr;

    RtlZeroMemory(Buffer, sizeof(Buffer));

    Status = AfdCreateSocket(&SocketHandle, AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Status == STATUS_SUCCESS, "AfdCreateSocket failed with %lx\n", Status);

    Status = AfdSend(SocketHandle, NULL, 0);
    ok(Status == STATUS_INVALID_CONNECTION, "AfdSend failed with %lx\n", Status);

    Status = AfdSend(SocketHandle, Buffer, sizeof(Buffer));
    ok(Status == STATUS_INVALID_CONNECTION, "AfdSend failed with %lx\n", Status);

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("0.0.0.0");
    addr.sin_port = htons(0);

    Status = AfdBind(SocketHandle, (const struct sockaddr *)&addr, sizeof(addr));
    ok(Status == STATUS_SUCCESS, "AfdBind failed with %lx\n", Status);

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("8.8.8.8");
    addr.sin_port = htons(53);

    Status = AfdConnect(SocketHandle, (const struct sockaddr *)&addr, sizeof(addr));
    ok(Status == STATUS_SUCCESS, "AfdConnect failed with %lx\n", Status);

    Status = AfdSend(SocketHandle, NULL, 0);
    ok(Status == STATUS_SUCCESS, "AfdSend failed with %lx\n", Status);

    Status = AfdSend(SocketHandle, Buffer, sizeof(Buffer));
    ok(Status == STATUS_SUCCESS, "AfdSend failed with %lx\n", Status);

    NtClose(SocketHandle);
}

static
void
TestSendTo(void)
{
    NTSTATUS Status;
    HANDLE SocketHandle;
    CHAR Buffer[32];
    struct sockaddr_in addr;

    RtlZeroMemory(Buffer, sizeof(Buffer));

    Status = AfdCreateSocket(&SocketHandle, AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Status == STATUS_SUCCESS, "AfdCreateSocket failed with %lx\n", Status);

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("0.0.0.0");
    addr.sin_port = htons(0);

    Status = AfdBind(SocketHandle, (const struct sockaddr *)&addr, sizeof(addr));
    ok(Status == STATUS_SUCCESS, "AfdBind failed with %lx\n", Status);

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("8.8.8.8");
    addr.sin_port = htons(53);

    Status = AfdSendTo(SocketHandle, NULL, 0, (const struct sockaddr *)&addr, sizeof(addr));
    ok(Status == STATUS_SUCCESS, "AfdSendTo failed with %lx\n", Status);

    Status = AfdSendTo(SocketHandle, Buffer, sizeof(Buffer), (const struct sockaddr *)&addr, sizeof(addr));
    ok(Status == STATUS_SUCCESS, "AfdSendTo failed with %lx\n", Status);

    NtClose(SocketHandle);
}

static
NTSTATUS
SendToShape(
    _In_ HANDLE SocketHandle,
    _In_ const SOCKADDR_IN *Peer,
    _In_ USHORT AddressLength,
    _In_ ULONG TotalLength,
    _In_ BOOLEAN PlainSockaddr)
{
    NTSTATUS Status;
    IO_STATUS_BLOCK IoStatus;
    AFD_SEND_INFO_UDP SendInfo;
    HANDLE Event;
    AFD_WSABUF AfdBuffer;
    UCHAR Block[64];
    PTRANSPORT_ADDRESS Ta = (PTRANSPORT_ADDRESS)Block;
    static const char Data[5] = "shape";

    RtlZeroMemory(Block, sizeof(Block));
    if (PlainSockaddr)
    {
        RtlCopyMemory(Block, Peer, sizeof(*Peer));
    }
    else
    {
        Ta->TAAddressCount = 1;
        Ta->Address[0].AddressType = TDI_ADDRESS_TYPE_IP;
        Ta->Address[0].AddressLength = AddressLength;
        RtlCopyMemory(&Block[8], &Peer->sin_port, sizeof(Peer->sin_port));
        RtlCopyMemory(&Block[10], &Peer->sin_addr, sizeof(Peer->sin_addr));
    }

    AfdBuffer.buf = (PVOID)Data;
    AfdBuffer.len = sizeof(Data);
    RtlZeroMemory(&SendInfo, sizeof(SendInfo));
    SendInfo.BufferArray = &AfdBuffer;
    SendInfo.BufferCount = 1;
    SendInfo.AfdFlags = 0;
    SendInfo.TdiConnection.RemoteAddress = Block;
    SendInfo.TdiConnection.RemoteAddressLength = TotalLength;

    Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtDeviceIoControlFile(SocketHandle, Event, NULL, NULL, &IoStatus,
                                   IOCTL_AFD_SEND_DATAGRAM, &SendInfo, sizeof(SendInfo), NULL, 0);
    if (Status == STATUS_PENDING)
    {
        NtWaitForSingleObject(Event, FALSE, NULL);
        Status = IoStatus.Status;
    }
    NtClose(Event);
    return Status;
}

static
void
TestSendToAddressShape(void)
{
    SOCKADDR_IN Address;
    SOCKET Sender = INVALID_SOCKET, Peer = INVALID_SOCKET;
    int Length = sizeof(Address);
    DWORD Timeout = 5000;
    char Received[8];
    NTSTATUS Status;
    WSADATA WsaData;

    /* the sockets that carry the datagrams are set up through Winsock, as mswsock does it */
    if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0)
    {
        skip("no Winsock, error %d\n", WSAGetLastError());
        return;
    }

    Sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    Peer = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Sender != INVALID_SOCKET && Peer != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Sender == INVALID_SOCKET || Peer == INVALID_SOCKET)
        goto cleanup;

    RtlZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(Sender, (SOCKADDR *)&Address, sizeof(Address)) != 0 ||
        bind(Peer, (SOCKADDR *)&Address, sizeof(Address)) != 0 ||
        getsockname(Peer, (SOCKADDR *)&Address, &Length) != 0)
    {
        skip("no UDP pair, error %d\n", WSAGetLastError());
        goto cleanup;
    }
    setsockopt(Peer, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));

    /* A TDI transport address is refused in every length, whatever the address block says and
     * whatever length the request gives for it. */
    Status = SendToShape((HANDLE)Sender, &Address, 16, 24, FALSE);
    ok_hex(Status, STATUS_INVALID_ADDRESS);
    Status = SendToShape((HANDLE)Sender, &Address, 14, 22, FALSE);
    ok_hex(Status, STATUS_INVALID_ADDRESS);
    Status = SendToShape((HANDLE)Sender, &Address, 16, 22, FALSE);
    ok_hex(Status, STATUS_INVALID_ADDRESS);
    Status = SendToShape((HANDLE)Sender, &Address, 14, 24, FALSE);
    ok_hex(Status, STATUS_INVALID_ADDRESS);
    Status = SendToShape((HANDLE)Sender, &Address, 16, 32, FALSE);
    ok_hex(Status, STATUS_INVALID_ADDRESS);

    /* A plain sockaddr is what the request takes, and a length longer than it is accepted. */
    Status = SendToShape((HANDLE)Sender, &Address, 16, sizeof(SOCKADDR_IN), TRUE);
    ok_hex(Status, STATUS_SUCCESS);
    if (Status == STATUS_SUCCESS)
        ok(recv(Peer, Received, sizeof(Received), 0) == 5, "recv failed with %d\n", WSAGetLastError());
    Status = SendToShape((HANDLE)Sender, &Address, 16, 24, TRUE);
    ok_hex(Status, STATUS_SUCCESS);
    if (Status == STATUS_SUCCESS)
        ok(recv(Peer, Received, sizeof(Received), 0) == 5, "recv failed with %d\n", WSAGetLastError());

cleanup:
    if (Sender != INVALID_SOCKET)
        closesocket(Sender);
    if (Peer != INVALID_SOCKET)
        closesocket(Peer);
    WSACleanup();
}

START_TEST(send)
{
    TestSend();
    TestSendTo();
    TestSendToAddressShape();
}
