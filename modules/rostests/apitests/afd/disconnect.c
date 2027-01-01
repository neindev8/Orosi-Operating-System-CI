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

/* The same ioctl an abort uses, with the caller naming the directions instead.
   Kept apart from AbortTheConnection so a reader can see at a glance which of
   these tests asks for an abort and which asks for a shutdown. */
static NTSTATUS
ShutdownTheConnection(SOCKET Socket, ULONG DisconnectType)
{
    IO_STATUS_BLOCK IoStatus;
    AFD_DISCONNECT_INFO Disconnect;

    Disconnect.DisconnectType = DisconnectType;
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

/* A receive that cannot outlive the test.

   The red for this series leaves the peer, and sometimes this end, on a stream
   that is healthy and empty, where a blocking recv never returns. The first red
   leg proved how bad that is: the suite stopped at the first failing assertion
   and printed no result line at all, so the case after it never ran and the
   harness reported neither a pass nor a failure. A test that hangs on its own
   red reports nothing, not even the defect it was written to catch.

   select() decides first, so a stream that says nothing is an answer rather than
   a stall. RECV_TIMED_OUT is deliberately not a value any assertion accepts. */
#define RECV_TIMED_OUT (-3)

/* An assertion about an ERROR must not be gated on select. Measured on Windows
   11 26100 (j138): after a receive-direction shutdown over an empty buffer the
   socket is NOT readable - select with a 2 s timeout returns 0, three times out
   of three, and WSAPoll reports revents 0x10, write-normal alone, exactly what
   it reported before the shutdown. So a select-bounded receive times out and
   never reaches the error it exists to ask about. A non-blocking receive is
   bounded by construction and answers directly: the refusal if there is one,
   WSAEWOULDBLOCK if the call would have waited, the count if data is there.
   The controls in that measurement are what make it specific rather than a
   quiet socket - a send-direction shutdown gives WSAEWOULDBLOCK, and a peer FIN
   does make the socket readable, 0x12, with a receive of zero. */
static int
RecvNonBlocking(SOCKET Socket, char *Buffer, int Length, int *Error)
{
    ULONG NonBlocking = 1;
    int Result;

    if (ioctlsocket(Socket, FIONBIO, &NonBlocking) == SOCKET_ERROR)
    {
        *Error = WSAGetLastError();
        trace("could not make the socket non-blocking, error %d\n", *Error);
        return SOCKET_ERROR;
    }

    SetLastError(0xdeadbeef);
    Result = recv(Socket, Buffer, Length, 0);
    *Error = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;

    /* Restore it before anything else looks at the socket. The result is
       already captured, so a failure to restore cannot change the answer. */
    NonBlocking = 0;
    ioctlsocket(Socket, FIONBIO, &NonBlocking);

    return Result;
}

static int
RecvWithin(SOCKET Socket, char *Buffer, int Length, ULONG Milliseconds, int *Error)
{
    struct timeval Timeout;
    fd_set Readable;
    int Ready, Result;

    FD_ZERO(&Readable);
    FD_SET(Socket, &Readable);
    Timeout.tv_sec = Milliseconds / 1000;
    Timeout.tv_usec = (Milliseconds % 1000) * 1000;

    Ready = select(0, &Readable, NULL, NULL, &Timeout);
    if (Ready == 0)
    {
        trace("nothing became readable within %lu ms\n", Milliseconds);
        *Error = 0;
        return RECV_TIMED_OUT;
    }
    if (Ready == SOCKET_ERROR)
    {
        *Error = WSAGetLastError();
        trace("select failed, error %d\n", *Error);
        return SOCKET_ERROR;
    }

    SetLastError(0xdeadbeef);
    Result = recv(Socket, Buffer, Length, 0);
    *Error = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;
    return Result;
}

static void
TestShutdownReceiveOverUnreadData(void)
{
    SOCKET Client, Peer;
    CHAR Buffer[128];
    NTSTATUS Status;
    int Result, Error, PeerResult, PeerError;
    ULONG Readable;

    Client = MakePair(&Peer);
    if (Client == INVALID_SOCKET)
    {
        skip("no connected pair, so nothing to shut down\n");
        return;
    }

    /* Data the application never reads. That is the whole difference between
       this case and a shutdown over an empty receive buffer, which is left
       alone on purpose. */
    if (send(Peer, "0123456789", 10, 0) != 10)
    {
        skip("could not leave data unread on the socket\n");
        goto Exit;
    }
    Sleep(200);

    Readable = 0;
    if (ioctlsocket(Client, FIONREAD, &Readable) == 0)
        trace("%lu byte(s) sat unread before the shutdown\n", Readable);

    Status = ShutdownTheConnection(Client, AFD_DISCONNECT_RECV);
    trace("the receive-direction shutdown was answered 0x%08lx\n", Status);
    ok(Status == STATUS_SUCCESS || Status == STATUS_PENDING,
       "the receive-direction shutdown was answered 0x%08lx\n", Status);

    Result = RecvWithin(Client, Buffer, sizeof(Buffer), 2000, &Error);
    trace("a receive after the shutdown returned %d, error %d\n", Result, Error);

    /* Measured on Windows 11 26100.1742 (j125): shutting down the receive
       direction over unread data RESETS the connection. The data is discarded
       and every later call names WSAECONNABORTED, so this is neither an end of
       stream nor WSAESHUTDOWN. */
    ok(Result == SOCKET_ERROR && Error == WSAECONNABORTED,
       "a receive after the shutdown returned %d error %d, expected WSAECONNABORTED\n",
       Result, Error);

    /* The other half of a reset is what the peer is told. A shutdown that only
       stops this end reading would leave the peer on a healthy stream; an abort
       reaches it. Asking here is what keeps the first assertion honest. */
    PeerResult = RecvWithin(Peer, Buffer, sizeof(Buffer), 2000, &PeerError);
    trace("the peer's receive returned %d, error %d\n", PeerResult, PeerError);
    ok(PeerResult == SOCKET_ERROR && PeerError == WSAECONNRESET,
       "the peer's receive returned %d error %d, expected WSAECONNRESET\n",
       PeerResult, PeerError);

Exit:
    closesocket(Client);
    if (Peer != INVALID_SOCKET)
        closesocket(Peer);
}

static void
TestShutdownBothLeavesParkedReceive(void)
{
    SOCKET Client, Peer;
    HANDLE Parked;
    CHAR Buffer[128];
    NTSTATUS Status;
    DWORD Waited;
    int Result, Error, PeerResult, PeerError;

    ParkedResult = -2;
    ParkedError = -2;

    Client = MakePair(&Peer);
    if (Client == INVALID_SOCKET)
    {
        skip("no connected pair, so nothing to park a receive on\n");
        return;
    }

    Parked = CreateThread(NULL, 0, ReceiveForever, (LPVOID)(ULONG_PTR)Client, 0, NULL);
    if (Parked == NULL)
    {
        skip("could not park a receive\n");
        goto Exit;
    }
    Sleep(300);

    /* Both directions, gracefully, with NOTHING unread - the case j125 measured
       and the one this card is about. */
    Status = ShutdownTheConnection(Client, AFD_DISCONNECT_RECV | AFD_DISCONNECT_SEND);
    trace("the graceful shutdown of both directions was answered 0x%08lx\n", Status);
    ok(Status == STATUS_SUCCESS || Status == STATUS_PENDING,
       "the graceful shutdown of both directions was answered 0x%08lx\n", Status);

    /* Measured on 26100: the parked receive is NOT completed by the shutdown.
       It is still pending afterwards. A receive that comes back here has been
       answered with an end of stream the platform does not give. */
    Waited = WaitForSingleObject(Parked, 2000);
    ok(Waited == WAIT_TIMEOUT,
       "the shutdown completed the parked receive (wait %lu, result %ld error %ld); "
       "on 26100 it stays pending\n",
       Waited, (long)ParkedResult, (long)ParkedError);

    /* And it is still a live receive: data the peer sends AFTERWARDS satisfies
       it, with the receive direction already shut down. This is the half that
       a fix returning an end of stream early cannot imitate. */
    if (send(Peer, "0123456789", 10, 0) == 10)
    {
        Waited = WaitForSingleObject(Parked, 10000);
        trace("after 10 later bytes the parked receive returned %ld, error %ld\n",
              (long)ParkedResult, (long)ParkedError);
        ok(Waited == WAIT_OBJECT_0,
           "the parked receive never took the data sent after the shutdown\n");
        ok(ParkedResult == 10,
           "the parked receive returned %ld, expected the 10 bytes sent after the shutdown\n",
           (long)ParkedResult);
    }
    else
    {
        skip("could not send after the shutdown, so the later-data half is untested\n");
    }

    /* A receive ISSUED after the shutdown is refused, and named as a shutdown
       rather than an abort. That distinction is the point: the same socket owes
       one answer to a call that was already waiting and a different one to a
       call that arrives later. */
    Result = RecvNonBlocking(Client, Buffer, sizeof(Buffer), &Error);
    trace("a receive issued after the shutdown returned %d, error %d\n", Result, Error);
    ok(Result == SOCKET_ERROR && Error == WSAESHUTDOWN,
       "a receive issued after the shutdown returned %d error %d, expected WSAESHUTDOWN\n",
       Result, Error);

    /* The peer was told the stream ended, not that it was reset. If this says
       10054 then the graceful path has turned abortive and the fix for the
       other card in this series has reached a case it was not meant to. */
    PeerResult = RecvWithin(Peer, Buffer, sizeof(Buffer), 2000, &PeerError);
    trace("the peer's receive returned %d, error %d\n", PeerResult, PeerError);
    ok(PeerResult == 0,
       "the peer's receive returned %d, expected a graceful end of stream\n",
       PeerResult);

    CloseHandle(Parked);

Exit:
    closesocket(Client);
    if (Peer != INVALID_SOCKET)
        closesocket(Peer);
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

    TestShutdownReceiveOverUnreadData();
    TestShutdownBothLeavesParkedReceive();

    WSACleanup();
}
