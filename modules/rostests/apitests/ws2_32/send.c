/*
 * PROJECT:         ReactOS api tests
 * LICENSE:         LGPLv2.1+ - See COPYING.LIB in the top level directory
 * PURPOSE:         Test for send/sendto
 * PROGRAMMER:      Thomas Faber <thomas.faber@reactos.org>
 */

#include "ws2_32.h"

static
PVOID
AllocateReadOnly(
    _In_ SIZE_T SizeRequested)
{
    NTSTATUS Status;
    SIZE_T Size = PAGE_ROUND_UP(SizeRequested);
    PVOID VirtualMemory = NULL;

    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &VirtualMemory, 0, &Size, MEM_COMMIT, PAGE_READONLY);
    if (!NT_SUCCESS(Status))
        return NULL;

    return VirtualMemory;
}

static
VOID
FreeReadOnly(
    _In_ PVOID VirtualMemory)
{
    NTSTATUS Status;
    SIZE_T Size = 0;

    Status = NtFreeVirtualMemory(NtCurrentProcess(), &VirtualMemory, &Size, MEM_RELEASE);
    ok(Status == STATUS_SUCCESS, "Status = %lx\n", Status);
}

/* A peer on this machine for the connect and the datagrams below, so that what is measured is this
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
    /* The listener comes by value, not through the caller's LOCAL_PEER: the peer usually lives
     * on the caller's stack, and if the wait in StopLocalPeer gives up, this thread outlives it. */
    SOCKET Listener = (SOCKET)Parameter;
    SOCKET Accepted;
    char Buffer[64];

    Accepted = accept(Listener, NULL, NULL);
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
        Peer->Thread = CreateThread(NULL, 0, LocalAcceptThread, (PVOID)Peer->Socket, 0, NULL);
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
VOID
test_send(void)
{
    LOCAL_PEER peer;
    SOCKET sock;
    int ret;
    int error;
    PVOID buffer;
    ULONG bufferSize;
    struct sockaddr_in addr;

    bufferSize = 32;
    buffer = AllocateReadOnly(bufferSize);
    ok(buffer != NULL, "AllocateReadOnly failed\n");
    if (!buffer)
    {
        skip("No memory\n");
        return;
    }

    ret = send(0, NULL, 0, 0);
    error = WSAGetLastError();
    ok(ret == SOCKET_ERROR, "send returned %d\n", ret);
    ok(error == WSAENOTSOCK, "error = %d\n", error);

    ret = send(0, buffer, bufferSize, 0);
    error = WSAGetLastError();
    ok(ret == SOCKET_ERROR, "send returned %d\n", ret);
    ok(error == WSAENOTSOCK, "error = %d\n", error);

    sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(sock != INVALID_SOCKET, "socket failed\n");
    if (sock == INVALID_SOCKET)
    {
        skip("No socket\n");
        FreeReadOnly(buffer);
        return;
    }

    ret = send(sock, NULL, 0, 0);
    error = WSAGetLastError();
    ok(ret == SOCKET_ERROR, "send returned %d\n", ret);
    ok(error == WSAENOTCONN, "error = %d\n", error);

    ret = send(sock, buffer, bufferSize, 0);
    error = WSAGetLastError();
    ok(ret == SOCKET_ERROR, "send returned %d\n", ret);
    ok(error == WSAENOTCONN, "error = %d\n", error);

    StartLocalPeer(&peer, SOCK_STREAM);
    addr = peer.Address;
    ret = connect(sock, (const struct sockaddr *)&addr, sizeof(addr));
    error = WSAGetLastError();
    ok(ret == 0, "connect returned %d\n", ret);
    ok(error == 0, "error = %d\n", error);

    ret = send(sock, NULL, 0, 0);
    error = WSAGetLastError();
    ok(ret == 0, "send returned %d\n", ret);
    ok(error == 0, "error = %d\n", error);

    ret = send(sock, buffer, bufferSize, 0);
    error = WSAGetLastError();
    ok(ret == bufferSize, "send returned %d\n", ret);
    ok(error == 0, "error = %d\n", error);

    closesocket(sock);
    StopLocalPeer(&peer);

    FreeReadOnly(buffer);
}

static
VOID
test_sendto(void)
{
    LOCAL_PEER peer;
    SOCKET sock;
    int ret;
    int error;
    PVOID buffer;
    ULONG bufferSize;
    struct sockaddr_in addr;

    bufferSize = 32;
    buffer = AllocateReadOnly(bufferSize);
    ok(buffer != NULL, "AllocateReadOnly failed\n");
    if (!buffer)
    {
        skip("No memory\n");
        return;
    }

    StartLocalPeer(&peer, SOCK_DGRAM);
    addr = peer.Address;

    ret = sendto(0, NULL, 0, 0, (const struct sockaddr *)&addr, sizeof(addr));
    error = WSAGetLastError();
    ok(ret == SOCKET_ERROR, "sendto returned %d\n", ret);
    ok(error == WSAENOTSOCK, "error = %d\n", error);

    ret = sendto(0, buffer, bufferSize, 0, (const struct sockaddr *)&addr, sizeof(addr));
    error = WSAGetLastError();
    ok(ret == SOCKET_ERROR, "sendto returned %d\n", ret);
    ok(error == WSAENOTSOCK, "error = %d\n", error);

    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(sock != INVALID_SOCKET, "socket failed\n");
    if (sock == INVALID_SOCKET)
    {
        skip("No socket\n");
        StopLocalPeer(&peer);
        FreeReadOnly(buffer);
        return;
    }

    ret = sendto(sock, NULL, 0, 0, (const struct sockaddr *)&addr, sizeof(addr));
    error = WSAGetLastError();
    ok(ret == 0, "sendto returned %d\n", ret);
    ok(error == 0, "error = %d\n", error);

    ret = sendto(sock, buffer, bufferSize, 0, (const struct sockaddr *)&addr, sizeof(addr));
    error = WSAGetLastError();
    ok(ret == bufferSize, "sendto returned %d\n", ret);
    ok(error == 0, "error = %d\n", error);

    closesocket(sock);
    StopLocalPeer(&peer);

    FreeReadOnly(buffer);
}

START_TEST(send)
{
    int ret;
    WSADATA wsad;

    ret = WSAStartup(MAKEWORD(2, 2), &wsad);
    ok(ret == 0, "WSAStartup failed with %d\n", ret);
    test_send();
    test_sendto();
    WSACleanup();
}
