/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform stream callout test, user-mode part
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <kmt_test.h>
#include <winsock2.h>

#include "wfp_tcp.h"

static
BOOL
Readable(
    _In_ SOCKET Socket,
    _In_ LONG Milliseconds)
{
    struct timeval Timeout;
    fd_set Set;

    FD_ZERO(&Set);
    FD_SET(Socket, &Set);
    Timeout.tv_sec = Milliseconds / 1000;
    Timeout.tv_usec = (Milliseconds % 1000) * 1000;
    return select(0, &Set, NULL, NULL, &Timeout) == 1;
}

typedef struct _DRAIN_CONTEXT
{
    SOCKET Socket;
    int Wanted;
    int Got;
} DRAIN_CONTEXT;

/* Reads until it has the bytes it was told to expect, so a send larger than the send buffer can
   complete. It never asserts: it runs on its own thread, and the winetest macros are not safe to
   call from one. The main thread checks what it drained. */
static
DWORD
WINAPI
DrainThread(
    _In_ LPVOID Parameter)
{
    DRAIN_CONTEXT *Context = Parameter;
    static char Sink[64 * 1024];

    while (Context->Got < Context->Wanted)
    {
        int Got;

        /* Bounded, so a peer that stops sending cannot leave this thread parked in recv: the wait
           in the caller would then time out on every run and the case would report nothing. */
        if (!Readable(Context->Socket, 10000))
        {
            break;
        }

        Got = recv(Context->Socket, Sink, (int)sizeof(Sink), 0);
        if (Got <= 0)
        {
            break;
        }
        Context->Got += Got;
    }
    return 0;
}

static
VOID
Send(
    _In_ SOCKET Socket,
    _In_ PCSTR Text)
{
    int Length = (int)strlen(Text);
    int Sent = send(Socket, Text, Length, 0);

    ok(Sent == Length, "send returned %d, error %d\n", Sent, WSAGetLastError());
}

static
VOID
Receive(
    _In_ SOCKET Socket,
    _In_ PCSTR Expected)
{
    int Length = (int)strlen(Expected), Total = 0, Received;
    char Buffer[64];

    while (Total < Length && Readable(Socket, 3000))
    {
        Received = recv(Socket, Buffer + Total, Length - Total, 0);
        if (Received <= 0)
        {
            break;
        }
        Total += Received;
    }
    ok(Total == Length && !memcmp(Buffer, Expected, Length), "Received %d bytes, expected \"%s\"\n", Total, Expected);
}

/* The endpoint whose flow was aborted: its receive fails with a reset */
static
VOID
ReceiveReset(
    _In_ SOCKET Socket)
{
    char Buffer[16];
    int Received = 0, Error = 0;

    if (Readable(Socket, 3000))
    {
        Received = recv(Socket, Buffer, sizeof(Buffer), 0);
        Error = WSAGetLastError();
    }
    ok(Received == SOCKET_ERROR && Error == WSAECONNRESET, "recv returned %d, error %d\n", Received, Error);
}

/* The peer of an aborted flow: the abort sends no reset, and the data the abort caught never arrives */
static
VOID
ReceiveNothing(
    _In_ SOCKET Socket)
{
    BOOL Ready = Readable(Socket, 3000);

    ok(!Ready, "the peer of an aborted flow became readable\n");
}

static
VOID
ReceiveEnd(
    _In_ SOCKET Socket)
{
    char Buffer[8];
    int Received = -1;

    if (Readable(Socket, 3000))
    {
        Received = recv(Socket, Buffer, sizeof(Buffer), 0);
    }
    ok(Received == 0, "recv returned %d, error %d\n", Received, WSAGetLastError());
}

START_TEST(WfpTcp)
{
    SOCKET Listener, Client, Server = INVALID_SOCKET, Server2 = INVALID_SOCKET;
    struct sockaddr_in Address;
    WSADATA WsaData;
    DWORD Error;

    Error = WSAStartup(MAKEWORD(2, 2), &WsaData);
    ok_eq_int(Error, 0);
    if (Error)
    {
        return;
    }

    Error = KmtLoadAndOpenDriver(L"WfpTcp", TRUE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
    {
        WSACleanup();
        return;
    }

    Error = KmtSendToDriver(IOCTL_WFPTCP_SETUP);
    ok_eq_int(Error, ERROR_SUCCESS);

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Address.sin_port = htons(WFPTCP_SERVER_PORT);

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Listener != INVALID_SOCKET && Client != INVALID_SOCKET, "socket failed: %d\n", WSAGetLastError());
    ok(bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) == 0, "bind failed: %d\n", WSAGetLastError());
    ok(listen(Listener, 1) == 0, "listen failed: %d\n", WSAGetLastError());
    ok(connect(Client, (struct sockaddr *)&Address, sizeof(Address)) == 0, "connect failed: %d\n", WSAGetLastError());
    if (Readable(Listener, 3000))
    {
        Server = accept(Listener, NULL, NULL);
    }
    ok(Server != INVALID_SOCKET, "accept failed: %d\n", WSAGetLastError());

    Error = KmtSendToDriver(IOCTL_WFPTCP_CONNECTED);
    ok_eq_int(Error, ERROR_SUCCESS);

    if (Server != INVALID_SOCKET)
    {
        Send(Client, "HELLO001");
        Receive(Server, "HELLO001");
        Send(Server, "REPLY001-and-more");
        Receive(Client, "REPLY001-and-more");
        Send(Client, "HELLO002");
        Receive(Server, "HELLO002");
    }

    Error = KmtSendToDriver(IOCTL_WFPTCP_EXCHANGED);
    ok_eq_int(Error, ERROR_SUCCESS);

    /* One send far larger than a segment. The rest of this suite sends eight or seventeen bytes,
     * which always fit in one segment, so none of it can tell "classified once per send" from
     * "classified once per segment" - and that is the difference this card is about. */
    if (Server != INVALID_SOCKET)
    {
        static char Big[WFPTCP_BIG_64K];
        int Off, Got;

        Error = KmtSendToDriver(IOCTL_WFPTCP_BIG_ARM);
        ok_eq_int(Error, ERROR_SUCCESS);
        memset(Big, 'B', sizeof(Big));
        ok(send(Client, Big, sizeof(Big), 0) == (int)sizeof(Big),
           "big send failed: %d\n", WSAGetLastError());
        for (Off = 0; Off < (int)sizeof(Big); Off += Got)
        {
            Got = recv(Server, Big, (int)sizeof(Big), 0);
            if (Got <= 0)
            {
                ok(0, "big recv stopped after %d of %d bytes: %d\n",
                   Off, (int)sizeof(Big), WSAGetLastError());
                break;
            }
        }
        Error = KmtSendToDriver(IOCTL_WFPTCP_BIG_64K);
        ok_eq_int(Error, ERROR_SUCCESS);
    }

    /* And one send larger than the send buffer. This is the case that can actually tell the two
     * behaviours apart: 64 KB fits in the 512 KB buffer, so a stack that classified whatever it
     * had buffered would still say "once" there and only differ here. Windows says once for this
     * too, with all 1048576 bytes, even when the send buffer is shrunk to 8 KB.
     *
     * The peer has to be drained while the send is in flight: a megabyte cannot sit in a 512 KB
     * buffer, so a send() that nobody is reading would block for ever against a receiver that only
     * reads once the send has returned. Hence the thread. */
    if (Server != INVALID_SOCKET)
    {
        static char Huge[WFPTCP_BIG_1M];
        /* Static, like Huge and Sink. If the wait below ever times out, the drain thread is still
           running and still writing Context->Got; an automatic here would be a dead stack frame by
           then and the write would corrupt whatever case ran next. */
        static DRAIN_CONTEXT Drain;
        HANDLE Thread;

        Error = KmtSendToDriver(IOCTL_WFPTCP_BIG_ARM);
        ok_eq_int(Error, ERROR_SUCCESS);
        memset(Huge, 'H', sizeof(Huge));
        Drain.Socket = Server;
        Drain.Wanted = sizeof(Huge);
        Drain.Got = 0;
        Thread = CreateThread(NULL, 0, DrainThread, &Drain, 0, NULL);
        ok(Thread != NULL, "could not start the drain thread: %lu\n", GetLastError());
        if (Thread != NULL)
        {
            ok(send(Client, Huge, sizeof(Huge), 0) == (int)sizeof(Huge),
               "1 MB send failed: %d\n", WSAGetLastError());
            if (WaitForSingleObject(Thread, 60000) == WAIT_OBJECT_0)
            {
                ok(Drain.Got == (int)sizeof(Huge),
                   "drained %d of %d bytes\n", Drain.Got, (int)sizeof(Huge));
                Error = KmtSendToDriver(IOCTL_WFPTCP_BIG_1M);
                ok_eq_int(Error, ERROR_SUCCESS);
            }
            else
            {
                /* Drain.Got is not read here: the thread is still writing it. The driver is not
                   asked for its counts either, because they would describe a transfer that never
                   finished and the mismatch would be reported as the wrong fault. */
                ok(0, "the drain thread did not finish\n");
            }
            CloseHandle(Thread);
        }
    }

    /* the driver takes these out of the stream and injects them back: they must still arrive */
    Error = KmtSendToDriver(IOCTL_WFPTCP_ARM_INJECT);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Server != INVALID_SOCKET)
    {
        Send(Client, "TAKEN001");
        Receive(Server, "TAKEN001");
        Send(Server, "GIVEN001");
        Receive(Client, "GIVEN001");
    }
    Error = KmtSendToDriver(IOCTL_WFPTCP_INJECTED);
    ok_eq_int(Error, ERROR_SUCCESS);

    /* the driver answers this one with a megabyte injected towards the server: it must be refused,
       and the eight bytes themselves must still arrive */
    Error = KmtSendToDriver(IOCTL_WFPTCP_ARM_BIG);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Server != INVALID_SOCKET)
    {
        Send(Client, "BOUND001");
        Receive(Server, "BOUND001");
    }
    Error = KmtSendToDriver(IOCTL_WFPTCP_BIG_DONE);
    ok_eq_int(Error, ERROR_SUCCESS);

    /* The state of a connection must not be taken away under it. This connection says nothing for
       longer than the life of a connectionless state plus a sweep, and then speaks again: no flow
       delete may have run while it was quiet, and the stream callout must still be given the data,
       at the same flow and with the context it associated. */
    Error = KmtSendToDriver(IOCTL_WFPTCP_ARM_IDLE);
    ok_eq_int(Error, ERROR_SUCCESS);
    Sleep(WFPTCP_IDLE_MS);
    if (Server != INVALID_SOCKET)
    {
        Send(Client, "QUIET001");
        Receive(Server, "QUIET001");
    }
    Error = KmtSendToDriver(IOCTL_WFPTCP_IDLE_DONE);
    ok_eq_int(Error, ERROR_SUCCESS);

    if (Server != INVALID_SOCKET)
    {
        ok(shutdown(Client, SD_SEND) == 0, "shutdown failed: %d\n", WSAGetLastError());
        ReceiveEnd(Server);
        ok(shutdown(Server, SD_SEND) == 0, "shutdown failed: %d\n", WSAGetLastError());
        ReceiveEnd(Client);
    }

    Error = KmtSendToDriver(IOCTL_WFPTCP_SHUTDOWN);
    ok_eq_int(Error, ERROR_SUCCESS);

    closesocket(Client);
    if (Server != INVALID_SOCKET)
    {
        closesocket(Server);
    }

    Error = KmtSendToDriver(IOCTL_WFPTCP_CLOSED);
    ok_eq_int(Error, ERROR_SUCCESS);

    /* a second connection, aborted by the driver from its stream callout when the client sends */
    Error = KmtSendToDriver(IOCTL_WFPTCP_ARM_ABORT);
    ok_eq_int(Error, ERROR_SUCCESS);
    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(connect(Client, (struct sockaddr *)&Address, sizeof(Address)) == 0, "connect failed: %d\n", WSAGetLastError());
    if (Readable(Listener, 3000))
    {
        Server2 = accept(Listener, NULL, NULL);
    }
    ok(Server2 != INVALID_SOCKET, "accept failed: %d\n", WSAGetLastError());
    if (Server2 != INVALID_SOCKET)
    {
        Send(Client, "ABORT001");
        ReceiveNothing(Server2);
        ReceiveReset(Client);
        closesocket(Server2);
    }
    closesocket(Client);
    closesocket(Listener);
    Error = KmtSendToDriver(IOCTL_WFPTCP_ABORTED);
    ok_eq_int(Error, ERROR_SUCCESS);
    Error = KmtSendToDriver(IOCTL_WFPTCP_TEARDOWN);
    ok_eq_int(Error, ERROR_SUCCESS);

    KmtCloseDriver();
    KmtUnloadDriver();
    WSACleanup();
}
