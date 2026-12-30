/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     LGPL-2.1+ (https://spdx.org/licenses/LGPL-2.1+)
 * PURPOSE:     What an abortive disconnect tells a call waiting on the socket
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include "precomp.h"

static volatile LONG ParkedResult = -2;
static volatile LONG ParkedError = -2;

static DWORD WINAPI
ReceiveForever(LPVOID Context)
{
    CHAR Buffer[64];
    int Result;

    Result = recv((SOCKET)(ULONG_PTR)Context, Buffer, sizeof(Buffer), 0);
    ParkedError = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;
    ParkedResult = Result;
    return 0;
}

/* A connected pair over the loopback, so that both ends are ours to take apart */
static SOCKET
MakePair(SOCKET *Peer)
{
    SOCKET Listener, Client;
    SOCKADDR_IN Address;
    int Length = sizeof(Address);

    *Peer = INVALID_SOCKET;

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Listener == INVALID_SOCKET)
        return INVALID_SOCKET;

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(Listener, (SOCKADDR *)&Address, sizeof(Address)) != 0 ||
        listen(Listener, 1) != 0 ||
        getsockname(Listener, (SOCKADDR *)&Address, &Length) != 0)
    {
        closesocket(Listener);
        return INVALID_SOCKET;
    }

    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Client == INVALID_SOCKET)
    {
        closesocket(Listener);
        return INVALID_SOCKET;
    }

    if (connect(Client, (SOCKADDR *)&Address, sizeof(Address)) != 0)
    {
        closesocket(Client);
        closesocket(Listener);
        return INVALID_SOCKET;
    }

    *Peer = accept(Listener, NULL, NULL);
    closesocket(Listener);
    if (*Peer == INVALID_SOCKET)
    {
        closesocket(Client);
        return INVALID_SOCKET;
    }

    return Client;
}

/* Takes the connection down without closing the handle, which is the whole point: a close
 * cleans the file object up and answers the waiting call on the way, so an experiment that
 * closes measures the cleanup and never reaches the question. */
static NTSTATUS
AbortTheConnection(SOCKET Socket)
{
    IO_STATUS_BLOCK IoStatus;
    AFD_DISCONNECT_INFO Disconnect;

    Disconnect.DisconnectType = AFD_DISCONNECT_ABORT;
    Disconnect.Timeout.QuadPart = 0;

    RtlZeroMemory(&IoStatus, sizeof(IoStatus));
    return NtDeviceIoControlFile((HANDLE)Socket,
                                 NULL,
                                 NULL,
                                 NULL,
                                 &IoStatus,
                                 IOCTL_AFD_DISCONNECT,
                                 &Disconnect,
                                 sizeof(Disconnect),
                                 NULL,
                                 0);
}

static void
TestAbortUnderAParkedReceive(void)
{
    SOCKET Client, Peer;
    HANDLE Parked;
    NTSTATUS Status;

    Client = MakePair(&Peer);
    if (Client == INVALID_SOCKET)
    {
        skip("a connected pair could not be made, error %d\n", WSAGetLastError());
        return;
    }

    Parked = CreateThread(NULL, 0, ReceiveForever, (LPVOID)(ULONG_PTR)Peer, 0, NULL);
    if (!Parked)
    {
        skip("the receive could not be parked, error %lu\n", GetLastError());
        closesocket(Peer);
        closesocket(Client);
        return;
    }

    /* Long enough for the receive to be inside the driver rather than on its way there */
    Sleep(500);

    Status = AbortTheConnection(Peer);
    trace("the abort was answered 0x%08lx\n", Status);
    ok(Status == STATUS_SUCCESS || Status == STATUS_PENDING,
       "the abort was answered 0x%08lx\n", Status);

    ok(WaitForSingleObject(Parked, 10000) == WAIT_OBJECT_0,
       "the parked receive never came back\n");

    /* Printed rather than judged: what the platform says here is being measured, and this
     * number is what decides where the repair belongs. */
    trace("the parked receive returned %ld, error %ld\n",
          (long)ParkedResult, (long)ParkedError);

    CloseHandle(Parked);
    closesocket(Peer);
    closesocket(Client);
}

static void
TestAbortWithNothingWaiting(void)
{
    SOCKET Client, Peer;
    NTSTATUS Status;
    CHAR Buffer[64];
    int Result, Error;

    Client = MakePair(&Peer);
    if (Client == INVALID_SOCKET)
    {
        skip("a connected pair could not be made, error %d\n", WSAGetLastError());
        return;
    }

    /* The control for the case above: the same abort with no call waiting on it, so that a
     * receive afterwards says whether the abort reached the socket at all. Without it, a
     * parked receive that is told nothing new cannot be told apart from an abort that did
     * nothing. */
    Status = AbortTheConnection(Peer);
    trace("the abort was answered 0x%08lx\n", Status);

    Result = recv(Peer, Buffer, sizeof(Buffer), 0);
    Error = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;
    trace("a receive after the abort returned %d, error %d\n", Result, Error);

    closesocket(Peer);
    closesocket(Client);
}

START_TEST(disconnect)
{
    WSADATA Data;

    if (WSAStartup(MAKEWORD(2, 2), &Data) != 0)
    {
        skip("Winsock could not be started, error %d\n", WSAGetLastError());
        return;
    }

    TestAbortUnderAParkedReceive();
    TestAbortWithNothingWaiting();

    WSACleanup();
}
