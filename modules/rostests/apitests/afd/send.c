/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     LGPL-2.1+ (https://spdx.org/licenses/LGPL-2.1+)
 * PURPOSE:     Test for IOCTL_AFD_SEND/IOCTL_AFD_SEND_DATAGRAM
 * COPYRIGHT:   Copyright 2015 Thomas Faber (thomas.faber@reactos.org)
 */

#include "precomp.h"

/* A peer on this machine for the connect and the datagrams below, set up through Winsock, so that what is measured is this
 * stack and not whether the machine can reach anything beyond it. Setting it up checks nothing:
 * the counts of what the tests check stay what they were, and a peer that could not be set up
 * shows up as the connect or send that needed it failing. */
typedef struct _LOCAL_PEER
{
    SOCKET Socket;
    struct sockaddr_in Address;
    HANDLE Thread;
} LOCAL_PEER;

static DWORD WINAPI LocalAcceptThread(PVOID Parameter)
{
    LOCAL_PEER *Peer = Parameter;
    SOCKET Accepted;
    char Buffer[64];

    Accepted = accept(Peer->Socket, NULL, NULL);
    if (Accepted == INVALID_SOCKET)
        return 0;

    while (recv(Accepted, Buffer, sizeof(Buffer), 0) > 0)
        ;
    closesocket(Accepted);
    return 0;
}

static BOOL StartLocalPeer(LOCAL_PEER *Peer, int Type)
{
    int Length = sizeof(Peer->Address);

    ZeroMemory(Peer, sizeof(*Peer));
    Peer->Socket = socket(AF_INET, Type, Type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP);
    if (Peer->Socket == INVALID_SOCKET)
    {
        trace("local peer: socket failed with %d\n", WSAGetLastError());
        return FALSE;
    }

    Peer->Address.sin_family = AF_INET;
    Peer->Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Peer->Address.sin_port = 0;
    if (bind(Peer->Socket, (struct sockaddr *)&Peer->Address, sizeof(Peer->Address)) != 0 ||
        getsockname(Peer->Socket, (struct sockaddr *)&Peer->Address, &Length) != 0 ||
        (Type == SOCK_STREAM && listen(Peer->Socket, 1) != 0))
    {
        trace("local peer: setup failed with %d\n", WSAGetLastError());
        closesocket(Peer->Socket);
        Peer->Socket = INVALID_SOCKET;
        return FALSE;
    }

    if (Type == SOCK_STREAM)
        Peer->Thread = CreateThread(NULL, 0, LocalAcceptThread, Peer, 0, NULL);
    return TRUE;
}

static VOID StopLocalPeer(LOCAL_PEER *Peer)
{
    if (Peer->Socket != INVALID_SOCKET)
        closesocket(Peer->Socket);
    if (Peer->Thread)
    {
        WaitForSingleObject(Peer->Thread, 10000);
        CloseHandle(Peer->Thread);
    }
}

static
void
TestSend(void)
{
    LOCAL_PEER Peer;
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

    StartLocalPeer(&Peer, SOCK_STREAM);
    addr = Peer.Address;

    Status = AfdConnect(SocketHandle, (const struct sockaddr *)&addr, sizeof(addr));
    ok(Status == STATUS_SUCCESS, "AfdConnect failed with %lx\n", Status);

    Status = AfdSend(SocketHandle, NULL, 0);
    ok(Status == STATUS_SUCCESS, "AfdSend failed with %lx\n", Status);

    Status = AfdSend(SocketHandle, Buffer, sizeof(Buffer));
    ok(Status == STATUS_SUCCESS, "AfdSend failed with %lx\n", Status);

    NtClose(SocketHandle);
    StopLocalPeer(&Peer);
}

static
void
TestSendTo(void)
{
    LOCAL_PEER Peer;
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

    StartLocalPeer(&Peer, SOCK_DGRAM);
    addr = Peer.Address;

    Status = AfdSendTo(SocketHandle, NULL, 0, (const struct sockaddr *)&addr, sizeof(addr));
    ok(Status == STATUS_SUCCESS, "AfdSendTo failed with %lx\n", Status);

    Status = AfdSendTo(SocketHandle, Buffer, sizeof(Buffer), (const struct sockaddr *)&addr, sizeof(addr));
    ok(Status == STATUS_SUCCESS, "AfdSendTo failed with %lx\n", Status);

    NtClose(SocketHandle);
    StopLocalPeer(&Peer);
}

START_TEST(send)
{
    WSADATA Data;

    /* For the local peer only; the sockets under test are opened on AFD directly */
    if (WSAStartup(MAKEWORD(2, 2), &Data) != 0)
        trace("WSAStartup failed with %d\n", WSAGetLastError());
    TestSend();
    TestSendTo();
    WSACleanup();
}
