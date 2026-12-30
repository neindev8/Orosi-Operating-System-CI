/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Closing a socket that still holds data the peer has not read
 * COPYRIGHT:   Leeway Open Software
 */

#include "ws2_32.h"

#define CHUNK       8192
#define PUSH_CAP    (32 * 1024 * 1024)
#define CLOSE_WAIT  5000        /* a close that has not returned by now is hung */
#define DRAIN_WAIT  10000

/* closesocket is called on its own thread so that a close which never returns
 * fails this case instead of stopping the run. The thread is left behind when
 * that happens: it is holding the very transport state under test, and there
 * is no way to take it back. */
typedef struct _CLOSE_CALL
{
    SOCKET Socket;
    int Result;
    int Error;
    DWORD Elapsed;
} CLOSE_CALL;

static DWORD WINAPI
CloseThread(LPVOID Parameter)
{
    CLOSE_CALL *Call = Parameter;
    DWORD Start = GetTickCount();

    Call->Result = closesocket(Call->Socket);
    Call->Error = (Call->Result == 0) ? 0 : WSAGetLastError();
    Call->Elapsed = GetTickCount() - Start;
    return 0;
}

/* Set when a closesocket was left running on a thread nobody can reclaim.
 * Winsock cannot be shut down after that: the abandoned thread is still
 * inside it. */
static BOOLEAN CloseAbandoned = FALSE;

/* TRUE when the close returned at all; Call then holds what it returned. */
static BOOLEAN
CloseWithin(SOCKET Socket, DWORD Limit, CLOSE_CALL *Call)
{
    HANDLE Thread;
    DWORD Waited;

    Call->Socket = Socket;
    Call->Result = 0;
    Call->Error = 0;
    Call->Elapsed = 0;

    Thread = CreateThread(NULL, 0, CloseThread, Call, 0, NULL);
    if (Thread == NULL)
        return FALSE;

    Waited = WaitForSingleObject(Thread, Limit);
    CloseHandle(Thread);
    if (Waited != WAIT_OBJECT_0)
        CloseAbandoned = TRUE;
    return (Waited == WAIT_OBJECT_0);
}

static SOCKET
MakeListener(USHORT *PortOut)
{
    SOCKET Listener;
    struct sockaddr_in Address;
    int Length = sizeof(Address);

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Listener == INVALID_SOCKET)
        return INVALID_SOCKET;

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) ||
        listen(Listener, 4) ||
        getsockname(Listener, (struct sockaddr *)&Address, &Length))
    {
        closesocket(Listener);
        return INVALID_SOCKET;
    }
    *PortOut = Address.sin_port;
    return Listener;
}

static BOOLEAN
MakePair(SOCKET *ClientOut, SOCKET *ServerOut)
{
    SOCKET Listener, Client, Server;
    struct sockaddr_in Address;
    USHORT Port = 0;

    Listener = MakeListener(&Port);
    if (Listener == INVALID_SOCKET)
        return FALSE;

    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Client == INVALID_SOCKET)
    {
        closesocket(Listener);
        return FALSE;
    }

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = inet_addr("127.0.0.1");
    Address.sin_port = Port;

    if (connect(Client, (struct sockaddr *)&Address, sizeof(Address)))
    {
        closesocket(Client);
        closesocket(Listener);
        return FALSE;
    }

    Server = accept(Listener, NULL, NULL);
    closesocket(Listener);
    if (Server == INVALID_SOCKET)
    {
        closesocket(Client);
        return FALSE;
    }

    *ClientOut = Client;
    *ServerOut = Server;
    return TRUE;
}

/* Fills the path until the sender is refused, reading nothing at the far end.
   Returns the number of bytes the sender was allowed to hand over. */
static ULONG
StuffSender(SOCKET Client)
{
    char *Buffer;
    ULONG Pushed = 0;
    ULONG NonBlocking = 1;
    int Sent;

    Buffer = HeapAlloc(GetProcessHeap(), 0, CHUNK);
    if (Buffer == NULL)
        return 0;
    FillMemory(Buffer, CHUNK, 'x');

    ioctlsocket(Client, FIONBIO, &NonBlocking);
    while (Pushed < PUSH_CAP)
    {
        Sent = send(Client, Buffer, CHUNK, 0);
        if (Sent == SOCKET_ERROR || Sent == 0)
            break;
        Pushed += Sent;
    }

    HeapFree(GetProcessHeap(), 0, Buffer);
    return Pushed;
}

/* Reads until the peer says there is no more. Reports the byte count, and the
   error or zero that ended it. */
static ULONG
DrainReceiver(SOCKET Server, int *EndError)
{
    char *Buffer;
    ULONG Got = 0;
    ULONG NonBlocking = 1;
    DWORD Start = GetTickCount();
    int Read;

    *EndError = -1;
    Buffer = HeapAlloc(GetProcessHeap(), 0, CHUNK);
    if (Buffer == NULL)
        return 0;

    ioctlsocket(Server, FIONBIO, &NonBlocking);
    while (GetTickCount() - Start < DRAIN_WAIT)
    {
        Read = recv(Server, Buffer, CHUNK, 0);
        if (Read > 0)
        {
            Got += Read;
            continue;
        }
        if (Read == 0)
        {
            *EndError = 0;          /* orderly end of stream */
            break;
        }
        if (WSAGetLastError() != WSAEWOULDBLOCK)
        {
            *EndError = WSAGetLastError();
            break;
        }
        Sleep(1);
    }

    HeapFree(GetProcessHeap(), 0, Buffer);
    return Got;
}

static void
SetLinger(SOCKET Socket, int OnOff, int Seconds)
{
    struct linger Linger;

    Linger.l_onoff = (u_short)OnOff;
    Linger.l_linger = (u_short)Seconds;
    ok(setsockopt(Socket, SOL_SOCKET, SO_LINGER, (char *)&Linger, sizeof(Linger)) == 0,
       "SO_LINGER %d,%d could not be set: %d\n", OnOff, Seconds, WSAGetLastError());
}

/* Linger on with a zero timeout: the connection is reset, and what the peer
   had not read is thrown away. Measured on Windows 11 26100. */
static void test_abortive_close_discards(void)
{
    SOCKET Client = INVALID_SOCKET, Server = INVALID_SOCKET;
    CLOSE_CALL Call;
    ULONG Pushed, Got;
    int EndError;

    if (!MakePair(&Client, &Server))
    {
        skip("no loopback pair\n");
        return;
    }

    SetLinger(Client, 1, 0);
    Pushed = StuffSender(Client);
    trace("abortive: the sender handed over %lu bytes\n", Pushed);

    if (!CloseWithin(Client, CLOSE_WAIT, &Call))
    {
        ok(0, "an abortive closesocket had not returned after %u ms\n", CLOSE_WAIT);
        closesocket(Server);
        return;
    }
    ok(Call.Result == 0, "an abortive closesocket returned %d, error %d\n",
       Call.Result, Call.Error);

    Got = DrainReceiver(Server, &EndError);
    ok(Got == 0, "an abortive close left %lu of %lu bytes readable, expected none\n",
       Got, Pushed);
    ok(EndError == WSAECONNRESET,
       "after an abortive close the receiver ended with %d, expected %d\n",
       EndError, (int)WSAECONNRESET);

    closesocket(Server);
}

/* Linger on with a timeout, on a non-blocking socket: the close does not
   happen, it is refused, and the handle is still open. */
static void test_linger_nonblocking_refuses(void)
{
    SOCKET Client = INVALID_SOCKET, Server = INVALID_SOCKET;
    CLOSE_CALL Call;
    ULONG Pushed, NonBlocking = 1;

    if (!MakePair(&Client, &Server))
    {
        skip("no loopback pair\n");
        return;
    }

    SetLinger(Client, 1, 5);
    Pushed = StuffSender(Client);
    ioctlsocket(Client, FIONBIO, &NonBlocking);
    trace("linger non-blocking: the sender handed over %lu bytes\n", Pushed);

    if (!CloseWithin(Client, CLOSE_WAIT, &Call))
    {
        ok(0, "closesocket on a non-blocking lingering socket had not returned "
              "after %u ms, when it should refuse at once\n", CLOSE_WAIT);
        closesocket(Server);
        return;
    }

    ok(Call.Result == SOCKET_ERROR && Call.Error == WSAEWOULDBLOCK,
       "closesocket on a non-blocking lingering socket returned %d error %d, "
       "expected -1 and %d\n", Call.Result, Call.Error, (int)WSAEWOULDBLOCK);

    closesocket(Server);
}

/* Linger on with a timeout, on a blocking socket: the close waits for the
   timeout, and then resets, losing what was queued. */
static void test_linger_blocking_waits_then_resets(void)
{
    SOCKET Client = INVALID_SOCKET, Server = INVALID_SOCKET;
    CLOSE_CALL Call;
    ULONG Pushed, Got;
    int EndError;

    if (!MakePair(&Client, &Server))
    {
        skip("no loopback pair\n");
        return;
    }

    SetLinger(Client, 1, 2);
    Pushed = StuffSender(Client);
    trace("linger blocking: the sender handed over %lu bytes\n", Pushed);

    /* The socket was made non-blocking to fill it; the linger wait is a
       property of a blocking close, so hand it back first. */
    {
        ULONG Blocking = 0;
        ioctlsocket(Client, FIONBIO, &Blocking);
    }

    if (!CloseWithin(Client, 2 * 2000 + CLOSE_WAIT, &Call))
    {
        ok(0, "a lingering closesocket had not returned well after its own "
              "2 second timeout\n");
        closesocket(Server);
        return;
    }
    ok(Call.Result == 0, "a lingering closesocket returned %d, error %d\n",
       Call.Result, Call.Error);
    ok(Call.Elapsed >= 1500,
       "a lingering closesocket returned after %lu ms, expected it to wait "
       "about its 2 second timeout\n", Call.Elapsed);

    Got = DrainReceiver(Server, &EndError);
    ok(Got == 0, "an expired linger left %lu of %lu bytes readable, expected none\n",
       Got, Pushed);
    ok(EndError == WSAECONNRESET,
       "after an expired linger the receiver ended with %d, expected %d\n",
       EndError, (int)WSAECONNRESET);

    closesocket(Server);
}

/* The default, and the case that matters: no SO_LINGER at all. The close
   returns at once, the connection outlives the handle, every byte already
   accepted is still delivered, and the stream then ends in order.
   Measured on Windows 11 26100: the close took 0.091 ms and the receiver
   afterwards read every one of the bytes that had been handed over.
   This case is last because a close that never returns leaves a thread
   holding transport state, which would cost the other cases their run. */
static void test_default_close_returns_and_still_delivers(void)
{
    SOCKET Client = INVALID_SOCKET, Server = INVALID_SOCKET;
    CLOSE_CALL Call;
    ULONG Pushed, Got;
    int EndError;

    if (!MakePair(&Client, &Server))
    {
        skip("no loopback pair\n");
        return;
    }

    Pushed = StuffSender(Client);
    trace("default: the sender handed over %lu bytes, none of them read\n", Pushed);

    if (!CloseWithin(Client, CLOSE_WAIT, &Call))
    {
        ok(0, "closesocket did not return within %u ms on a socket holding %lu "
              "bytes the peer had not read; with no SO_LINGER set it has to "
              "return at once and finish the close behind the handle\n",
           CLOSE_WAIT, Pushed);
        closesocket(Server);
        return;
    }

    ok(Call.Result == 0, "closesocket returned %d, error %d\n", Call.Result, Call.Error);
    ok(Call.Elapsed < 1000,
       "closesocket took %lu ms with no SO_LINGER set, expected it to return "
       "at once\n", Call.Elapsed);

    Got = DrainReceiver(Server, &EndError);
    ok(Got == Pushed,
       "after the sender closed, the receiver got %lu of the %lu bytes the "
       "sender had handed over; a default close must still deliver them\n",
       Got, Pushed);
    ok(EndError == 0,
       "after a default close the receiver ended with %d, expected an orderly "
       "end of stream\n", EndError);

    closesocket(Server);
}

START_TEST(CloseUnread)
{
    WSADATA Data;
    int Error = WSAStartup(MAKEWORD(2, 2), &Data);

    ok_int(Error, 0);
    if (Error)
        return;

    test_abortive_close_discards();
    test_linger_nonblocking_refuses();
    test_linger_blocking_waits_then_resets();
    test_default_close_returns_and_still_delivers();

    /* Shutting Winsock down while a thread is still blocked inside
       closesocket costs this run its result line, which is how a failing
       case ends up looking like a case that never ran. When every close
       has returned, as it must once this passes, the cleanup happens
       normally. */
    if (!CloseAbandoned)
        WSACleanup();
}
