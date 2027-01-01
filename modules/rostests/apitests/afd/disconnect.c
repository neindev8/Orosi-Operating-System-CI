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

typedef struct
{
    SOCKET Socket;
    volatile LONG Result;
    volatile LONG Error;
} TwoParked;

static DWORD WINAPI
ReceiveForeverInto(LPVOID Context)
{
    TwoParked *Parked = (TwoParked *)Context;
    CHAR Buffer[64];
    int Result;

    Result = recv(Parked->Socket, Buffer, sizeof(Buffer), 0);
    Parked->Error = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;
    Parked->Result = Result;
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

    trace("the parked receive returned %ld, error %ld\n",
          (long)ParkedResult, (long)ParkedError);

    /* Measured on Windows 11 26100: the call fails and names WSAECONNABORTED. The abort was
     * this side's own doing, so it is not a reset - a reset is something the peer did. */
    ok(ParkedResult == SOCKET_ERROR,
       "the parked receive returned %ld, expected it to fail\n", (long)ParkedResult);
    ok(ParkedError == WSAECONNABORTED,
       "the parked receive failed with %ld, expected WSAECONNABORTED\n", (long)ParkedError);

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
    int Result, Error, Selected;
    fd_set Readable;
    struct timeval Timeout;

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

    ok(Result == SOCKET_ERROR && Error == WSAECONNABORTED,
       "a receive after the abort returned %d error %d, expected WSAECONNABORTED\n",
       Result, Error);

    /* An aborted socket is readable, in the sense that a caller must not be left waiting on
     * it: select has to return it rather than block. The error belongs to the receive that
     * follows, not to select, which is why this asks only that it comes back and says so. */
    FD_ZERO(&Readable);
    FD_SET(Peer, &Readable);
    Timeout.tv_sec = 5;
    Timeout.tv_usec = 0;
    Selected = select(0, &Readable, NULL, NULL, &Timeout);
    trace("select answered %d: readable %d\n", Selected, (int)FD_ISSET(Peer, &Readable));
    ok(Selected == 1 && FD_ISSET(Peer, &Readable),
       "select answered %d with readable %d, expected 1 and readable\n",
       Selected, (int)FD_ISSET(Peer, &Readable));

    closesocket(Peer);
    closesocket(Client);
}

/* The control that keeps the one above honest. The same experiment with the abort coming from
 * the other end: a peer reset really is a reset, and has to keep saying so. If a repair to the
 * local case reached this one too, it would be turning every reset into a local disconnect and
 * this is where that shows up. */
/* Two receives waiting, because one cannot tell a drain from a single answer. A repair that
 * completes the first waiting receive and stops looks identical to a correct one while only
 * ever one call is waiting, and leaves the second thread hanging exactly as before. */
static void
TestAbortUnderTwoParkedReceives(void)
{
    SOCKET Client, Peer;
    HANDLE Threads[2];
    TwoParked Parked[2];
    NTSTATUS Status;
    int i;

    Client = MakePair(&Peer);
    if (Client == INVALID_SOCKET)
    {
        skip("a connected pair could not be made, error %d\n", WSAGetLastError());
        return;
    }

    for (i = 0; i < 2; i++)
    {
        Parked[i].Socket = Peer;
        Parked[i].Result = -2;
        Parked[i].Error = -2;
        Threads[i] = CreateThread(NULL, 0, ReceiveForeverInto, &Parked[i], 0, NULL);
        if (!Threads[i])
        {
            skip("a receive could not be parked, error %lu\n", GetLastError());
            while (i-- > 0) CloseHandle(Threads[i]);
            closesocket(Peer);
            closesocket(Client);
            return;
        }
    }

    /* Long enough for both to be inside the driver rather than on their way there */
    Sleep(500);

    Status = AbortTheConnection(Peer);
    trace("the abort under two parked receives was answered 0x%08lx\n", Status);

    ok(WaitForMultipleObjects(2, Threads, TRUE, 10000) == WAIT_OBJECT_0,
       "not both parked receives came back\n");

    for (i = 0; i < 2; i++)
    {
        trace("parked receive %d returned %ld, error %ld\n",
              i, (long)Parked[i].Result, (long)Parked[i].Error);
        ok(Parked[i].Result == SOCKET_ERROR && Parked[i].Error == WSAECONNABORTED,
           "parked receive %d returned %ld error %ld, expected WSAECONNABORTED\n",
           i, (long)Parked[i].Result, (long)Parked[i].Error);
        CloseHandle(Threads[i]);
    }

    closesocket(Peer);
    closesocket(Client);
}

static void
TestPeerResetControl(void)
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

    Status = AbortTheConnection(Client);
    trace("the peer's abort was answered 0x%08lx\n", Status);

    Result = recv(Peer, Buffer, sizeof(Buffer), 0);
    Error = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;
    trace("a receive after the peer's abort returned %d, error %d\n", Result, Error);

    ok(Result == SOCKET_ERROR && Error == WSAECONNRESET,
       "a receive after the peer's abort returned %d error %d, expected WSAECONNRESET\n",
       Result, Error);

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
    TestAbortUnderTwoParkedReceives();
    TestAbortWithNothingWaiting();
    TestPeerResetControl();

    WSACleanup();
}
