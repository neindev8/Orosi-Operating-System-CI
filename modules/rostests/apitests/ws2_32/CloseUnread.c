/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Closing a socket that still holds data the peer has not read
 * COPYRIGHT:   Leeway Open Software
 */

#include "ws2_32.h"
#include <winreg.h>

#define ESCNL  "\n"
#define ESCBS  "\\"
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
    BOOLEAN SendDirectionOnly;
    int Result;
    int Error;
    DWORD Elapsed;
} CLOSE_CALL;

static DWORD WINAPI
CloseThread(LPVOID Parameter)
{
    CLOSE_CALL *Call = Parameter;
    DWORD Start = GetTickCount();

    if (Call->SendDirectionOnly)
        Call->Result = shutdown(Call->Socket, SD_SEND);
    else
        Call->Result = closesocket(Call->Socket);
    Call->Error = (Call->Result == 0) ? 0 : WSAGetLastError();
    Call->Elapsed = GetTickCount() - Start;
    return 0;
}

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

    Call.SendDirectionOnly = FALSE;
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

    Call.SendDirectionOnly = FALSE;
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

/* Shutting down the send direction takes the same route through the
   transport as a default close, and is specified to return at once. The
   peer must still receive everything already accepted and then the end of
   the stream. The handle stays open throughout, so this case sees the
   disconnect on its own, with the lifetime of the socket not involved: if
   this passes and the default close does not, what is missing is the
   teardown, not the disconnect. */
static void test_shutdown_send_returns_and_still_delivers(void)
{
    SOCKET Client = INVALID_SOCKET, Server = INVALID_SOCKET;
    CLOSE_CALL Call;
    ULONG Pushed, Got;
    int EndError;

    if (!MakePair(&Client, &Server))
    {
        skip("no loopback pair" ESCNL);
        return;
    }

    Pushed = StuffSender(Client);
    trace("shutdown: the sender handed over %lu bytes, none of them read" ESCNL,
          Pushed);

    Call.SendDirectionOnly = TRUE;
    if (!CloseWithin(Client, CLOSE_WAIT, &Call))
    {
        ok(0, "shutdown(SD_SEND) did not return within %u ms on a socket "
              "holding %lu bytes the peer had not read; it has to return at "
              "once and finish behind the call" ESCNL, CLOSE_WAIT, Pushed);
        closesocket(Server);
        return;
    }

    ok(Call.Result == 0, "shutdown(SD_SEND) returned %d, error %d" ESCNL,
       Call.Result, Call.Error);
    ok(Call.Elapsed < 1000,
       "shutdown(SD_SEND) took %lu ms, expected it to return at once" ESCNL,
       Call.Elapsed);

    Got = DrainReceiver(Server, &EndError);
    ok(Got == Pushed,
       "after the sender shut its send direction down, the receiver got %lu "
       "of the %lu bytes handed over; shutting down the send direction must "
       "still deliver them" ESCNL, Got, Pushed);
    ok(EndError == 0,
       "after shutdown(SD_SEND) the receiver ended with %d, expected an "
       "orderly end of stream" ESCNL, EndError);

    closesocket(Client);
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

    Call.SendDirectionOnly = FALSE;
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

/* How long an endpoint may outlive its handle, and how many may do so at
   once, are bounds this driver sets for itself. They have no documented
   Windows equivalent, and they are deliberately far above anything a
   normal workload reaches, which also puts them out of reach of a test:
   thousands of endpoints each holding a stalled connection, or minutes
   of waiting.

   So this case asks the driver what its bound is and runs only when it
   has been set low enough to reach. What it requires is that an endpoint
   refused the wait still ends, and ends abortively, rather than hanging
   or quietly behaving as though it had been granted it. The endpoint
   that was granted the wait is checked in the same breath, so a run
   where nothing is delivered at all cannot pass. */
static ULONG OrphanEndpointLimit(void)
{
    HKEY Key;
    DWORD Value = 0, Size = sizeof(Value), Type = 0;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM" ESCBS "CurrentControlSet" ESCBS "Services" ESCBS "Afd" ESCBS "Parameters",
                      0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
        return (ULONG)-1;

    if (RegQueryValueExW(Key, L"MaxOrphanedEndpoints", NULL, &Type,
                         (LPBYTE)&Value, &Size) != ERROR_SUCCESS ||
        Type != REG_DWORD)
    {
        RegCloseKey(Key);
        return (ULONG)-1;
    }

    RegCloseKey(Key);
    return (ULONG)Value;
}

static void test_orphan_limit_ends_abortive(void)
{
    SOCKET ClientA = INVALID_SOCKET, ServerA = INVALID_SOCKET;
    SOCKET ClientB = INVALID_SOCKET, ServerB = INVALID_SOCKET;
    CLOSE_CALL Call;
    ULONG Limit, PushedA, PushedB, GotA, GotB;
    int EndErrorA, EndErrorB;

    Limit = OrphanEndpointLimit();
    if (Limit == (ULONG)-1)
    {
        skip("the endpoint wait limit is not set, so the driver is using its "
             "own; this case needs it set to 1" ESCNL);
        return;
    }
    if (Limit != 1)
    {
        skip("the endpoint wait limit is %lu; this case needs it set to 1" ESCNL,
             Limit);
        return;
    }

    if (!MakePair(&ClientA, &ServerA))
    {
        skip("no loopback pair" ESCNL);
        return;
    }
    if (!MakePair(&ClientB, &ServerB))
    {
        skip("no second loopback pair" ESCNL);
        closesocket(ClientA);
        closesocket(ServerA);
        return;
    }

    PushedA = StuffSender(ClientA);
    PushedB = StuffSender(ClientB);
    trace("limit: the senders handed over %lu and %lu bytes, none of them read"
          ESCNL, PushedA, PushedB);

    /* The first close takes the one wait the driver is allowing. Its peer
       is not reading, so it is still holding it when the second closes. */
    Call.SendDirectionOnly = FALSE;
    if (!CloseWithin(ClientA, CLOSE_WAIT, &Call))
    {
        ok(0, "the first closesocket did not return within %u ms" ESCNL, CLOSE_WAIT);
        closesocket(ServerA);
        closesocket(ClientB);
        closesocket(ServerB);
        return;
    }

    Call.SendDirectionOnly = FALSE;
    if (!CloseWithin(ClientB, CLOSE_WAIT, &Call))
    {
        ok(0, "the closesocket refused the wait did not return within %u ms; "
              "being over the limit has to end it, not hang it" ESCNL, CLOSE_WAIT);
        closesocket(ServerA);
        closesocket(ServerB);
        return;
    }

    ok(Call.Result == 0, "the closesocket refused the wait returned %d, error %d"
       ESCNL, Call.Result, Call.Error);

    GotB = DrainReceiver(ServerB, &EndErrorB);
    GotA = DrainReceiver(ServerA, &EndErrorA);

    trace("limit: refused got %lu of %lu ending %d, granted got %lu of %lu "
          "ending %d" ESCNL, GotB, PushedB, EndErrorB, GotA, PushedA, EndErrorA);

    ok(GotB < PushedB,
       "the endpoint refused the wait delivered all %lu bytes; over the limit "
       "it has to end abortively instead" ESCNL, PushedB);
    ok(EndErrorB != 0,
       "the endpoint refused the wait ended its stream in order; over the "
       "limit the peer has to be told the connection is gone, not left to "
       "read a stream that stops short and looks complete" ESCNL);
    ok(GotA == PushedA,
       "the endpoint granted the wait got %lu of %lu bytes; the limit must "
       "only affect the one it refused" ESCNL, GotA, PushedA);

    closesocket(ServerA);
    closesocket(ServerB);
}

/* An endpoint that outlives its handle still has a transport connection
   under it, so the peer can still send to it, and nothing will ever read
   what arrives. Measured on Windows 11 26100, the peer's send is refused
   with WSAECONNRESET and the receiver loses what it had not already read.

   Either way the endpoint has to survive the attempt for the whole time it
   waits, which is what catches a receive buffer released while a receive is
   still posted against it. The damage from that is a write into freed pool,
   so the thing to watch on the run is the kernel log, not only these
   assertions: this case is worth keeping for that even where the two
   expectations below are marked. */
static void test_peer_sends_during_the_wait(void)
{
    SOCKET Client = INVALID_SOCKET, Server = INVALID_SOCKET;
    CLOSE_CALL Call;
    ULONG Pushed, Got, Sent = 0;
    char *Block;
    int EndError, i, Result;

    if (!MakePair(&Client, &Server))
    {
        skip("no loopback pair" ESCNL);
        return;
    }

    Block = malloc(CHUNK);
    if (Block == NULL)
    {
        skip("out of memory" ESCNL);
        closesocket(Client);
        closesocket(Server);
        return;
    }
    memset(Block, 'W', CHUNK);

    Pushed = StuffSender(Client);
    trace("sends-during-wait: the sender handed over %lu bytes, none read"
          ESCNL, Pushed);

    Call.SendDirectionOnly = FALSE;
    if (!CloseWithin(Client, CLOSE_WAIT, &Call))
    {
        ok(0, "closesocket did not return within %u ms" ESCNL, CLOSE_WAIT);
        free(Block);
        closesocket(Server);
        return;
    }

    /* Send into it while it is waiting. The handle is gone, so there is
       nobody to read this; it only has to be survivable. */
    for (i = 0; i < 16; i++)
    {
        Result = send(Server, Block, CHUNK, 0);
        if (Result <= 0)
            break;
        Sent += (ULONG)Result;
    }
    trace("sends-during-wait: sent %lu bytes back into the waiting endpoint, "
          "last result %d error %d" ESCNL, Sent, Result,
          Result <= 0 ? (int)WSAGetLastError() : 0);

    Got = DrainReceiver(Server, &EndError);
    /* Measured on Windows 11 26100: sending into an endpoint whose handle has
       gone is refused with WSAECONNRESET, and that reset costs the receiver
       everything it had not already read. The send above is traced rather
       than asserted because it is the reset that this case is about.

       These two expectations are what Windows does, so they hold there as
       plain checks. This platform delivers all of it and ends the stream in
       order instead, which is why they are marked here and only here, until
       the transport resets such an endpoint itself. */
    todo_ros
    {
    ok(Got == 0,
       "with the peer sending during the wait, the receiver got %lu of the "
       "%lu bytes handed over; a peer that sends to an endpoint whose handle "
       "has gone resets it, which costs the receiver the rest" ESCNL,
       Got, Pushed);
    ok(EndError == WSAECONNRESET,
       "after the wait finished the receiver ended with %d, expected %d from "
       "the reset the peer's send provoked" ESCNL,
       EndError, (int)WSAECONNRESET);
    }

    free(Block);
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
    test_orphan_limit_ends_abortive();
    test_shutdown_send_returns_and_still_delivers();
    test_default_close_returns_and_still_delivers();
    test_peer_sends_during_the_wait();

    /* Winsock is deliberately not shut down, and this is a worked-out
       decision rather than an omission.

       Shutting it down here costs the run its result line. Instrumenting
       it said why: with the output flushed first, the line printed after
       the call never appears, and the process exits with 0xC0000374,
       STATUS_HEAP_CORRUPTION. So it is neither a buffered line nor a call
       that fails to return. It was then measured again with nothing
       injected at all, on a stack carrying none of the changes this test
       was written for, and it corrupts the heap there too.

       That is a defect of its own, filed separately, and it is not what
       this test is about. Calling it here would cost every run its result
       line, and a failing case that prints no count reads exactly like a
       case that never ran. Nothing needs the call at the end of a test
       process. Put it back once the heap corruption is fixed. */
}
