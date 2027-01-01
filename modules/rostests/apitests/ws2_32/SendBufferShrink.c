/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests that shrinking the send buffer keeps data the sender was told was accepted
 * COPYRIGHT:   Copyright 2027 Leeway Open Software
 */

#include "ws2_32.h"

#define CHUNK 65536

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

    if (bind(Listener, (PSOCKADDR)&Address, sizeof(Address)) != 0 ||
        listen(Listener, 1) != 0 ||
        getsockname(Listener, (PSOCKADDR)&Address, &Length) != 0)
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

    if (connect(Client, (PSOCKADDR)&Address, sizeof(Address)) != 0)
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

/* The socket the parked send below is blocked on. One test, one thread, so a file-scope handle is
 * simpler than a parameter block and there is nothing to race with. */
static SOCKET ParkedSendSocket = INVALID_SOCKET;

static DWORD WINAPI
SendUntilItIsStopped(LPVOID Unused)
{
    static CHAR Bytes[CHUNK];

    UNREFERENCED_PARAMETER(Unused);

    /* The window is already full, so this blocks. Whatever it is eventually told, its bytes were
     * never accepted, so they are deliberately not counted anywhere. */
    send(ParkedSendSocket, Bytes, CHUNK, 0);
    return 0;
}

/* AFD says of its own send window, at write.c:218-220: "Nonblocking sends and cancelled IRPs may
 * have data in the window without a queued IRP." That state is what this reaches for - bytes still
 * in the window with nothing in flight - because it is the only way past the guard at info.c:238
 * that does not also drain the window. Filling the window and waiting leaves nothing to lose;
 * filling it and cancelling a send should leave the bytes exactly where the clamp can reach them. */
static VOID
ACancelledSendLeavesItsBytesInTheWindow(VOID)
{
    SOCKET Client, Peer;
    HANDLE Parked;
    PCHAR Bytes;
    ULONG Accepted = 0, Received = 0, Kept = 0, Extra = 0;
    BOOLEAN PrefixEnded = FALSE, KeptAfterExtra = FALSE, Reached = FALSE;
    int Index;
    int Result, Told, Smaller = 4096;
    u_long Mode = 1;

    Client = MakePair(&Peer);
    if (Client == INVALID_SOCKET)
    {
        skip("no connected pair for the cancelled-send case\n");
        return;
    }

    Bytes = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CHUNK);
    if (!Bytes)
    {
        closesocket(Client);
        closesocket(Peer);
        return;
    }

    /* The accepted bytes are marked so they can be told apart from the cancelled send's, which
     * are zeros. Counting alone cannot tell them apart: if the clamp drops N accepted bytes and
     * N bytes of the cancelled send arrive in their place, the totals agree and the loss the
     * case was written to catch passes unseen. */
    FillMemory(Bytes, CHUNK, 'x');

    /* Fill the window with bytes the sender WAS told were accepted. These are the ones the resize
     * may not lose; the cancelled send's bytes below are not among them. */
    ioctlsocket(Client, FIONBIO, &Mode);
    for (;;)
    {
        Result = send(Client, Bytes, CHUNK, 0);
        if (Result == SOCKET_ERROR || Result == 0)
            break;

        Accepted += (ULONG)Result;
        if (Accepted > 8 * 1024 * 1024)
            break;
    }
    trace("the sender was told %lu byte(s) were accepted before the window filled\n", Accepted);

    if (Accepted == 0)
    {
        skip("nothing was accepted, so there is no promise to hold the resize to\n");
        goto Done;
    }

    /* Park a blocking send on the full window, then cancel it where it waits. No sleep before the
     * resize this time: the cancel is what is meant to clear the queued IRP, and a wait would
     * empty the window instead - which is how the first version of this test talked itself out of
     * the very state it was trying to reach. */
    Mode = 0;
    ioctlsocket(Client, FIONBIO, &Mode);
    ParkedSendSocket = Client;
    Parked = CreateThread(NULL, 0, SendUntilItIsStopped, NULL, 0, NULL);
    if (!Parked)
    {
        skip("no thread to park a send on\n");
        goto Done;
    }
    Sleep(500);

    if (!CancelIoEx((HANDLE)Client, NULL))
        trace("the parked send could not be cancelled, error %lu\n", GetLastError());

    if (WaitForSingleObject(Parked, 5000) == WAIT_OBJECT_0)
        Reached = TRUE;
    else
        trace("the parked send never came back from its cancel\n");
    CloseHandle(Parked);

    trace("asking for a smaller send buffer with a cancelled send behind it\n");
    Result = setsockopt(Client, SOL_SOCKET, SO_SNDBUF, (PCSTR)&Smaller, sizeof(Smaller));
    if (Result != 0)
        trace("the smaller send buffer was refused with error %d, which keeps the data safe\n",
              WSAGetLastError());
    else
        trace("the smaller send buffer was accepted\n");

    /* Whether the state this case exists to reach was reached at all. Without saying so, a
     * vacuous run - nothing queued, or a send still in flight - reads exactly like a pass. */
    if (Result == 0 && Accepted > 0 && Reached)
        trace("the clamp was asked with %lu byte(s) in the window, no send pending\n", Accepted);
    else
        trace("the clamp state was not reached, so nothing here is evidence either way\n");

    Told = 5000;
    setsockopt(Peer, SOL_SOCKET, SO_RCVTIMEO, (PCSTR)&Told, sizeof(Told));
    for (;;)
    {
        Result = recv(Peer, Bytes, CHUNK, 0);
        if (Result == SOCKET_ERROR)
        {
            Told = WSAGetLastError();
            if (Told == WSAETIMEDOUT)
                trace("the peer went quiet with nothing more to give\n");
            else
                trace("the peer's receive failed with error %d\n", Told);
            break;
        }
        if (Result == 0)
            break;

        /* Drained past Accepted on purpose: stopping there would never see a surplus, and a
         * surplus is exactly how bytes of the cancelled send let a loss add up to the right
         * total. The peer's receive timeout ends this loop. */
        for (Index = 0; Index < Result; Index++)
        {
            if (Bytes[Index] == 'x')
            {
                if (PrefixEnded)
                    KeptAfterExtra = TRUE;
                else
                    Kept++;
            }
            else
            {
                PrefixEnded = TRUE;
                Extra++;
            }
        }

        Received += (ULONG)Result;
    }

    trace("the peer was given %lu byte(s): %lu accepted, then %lu never accepted\n",
          Received, Kept, Extra);
    if (Extra != 0)
        trace("%lu byte(s) of the cancelled send arrived, which is allowed\n", Extra);

    ok(Kept == Accepted,
       "%lu of the %lu byte(s) the sender was told were accepted never arrived\n",
       Accepted > Kept ? Accepted - Kept : 0, Accepted);
    ok(!KeptAfterExtra,
       "an accepted byte arrived after a byte that was never accepted\n");

Done:
    HeapFree(GetProcessHeap(), 0, Bytes);
    ParkedSendSocket = INVALID_SOCKET;
    closesocket(Client);
    closesocket(Peer);
}

START_TEST(SendBufferShrink)
{
    WSADATA Data;
    SOCKET Client, Peer;
    PCHAR Bytes;
    ULONG Accepted = 0, Received = 0;
    ULONG Smaller = 4096;
    int Mode = 1, Result, Told;

    if (WSAStartup(MAKEWORD(2, 2), &Data) != 0)
    {
        skip("Winsock did not start\n");
        return;
    }

    Client = MakePair(&Peer);
    if (Client == INVALID_SOCKET)
    {
        skip("no connected pair\n");
        WSACleanup();
        return;
    }

    Bytes = HeapAlloc(GetProcessHeap(), 0, CHUNK);
    if (Bytes == NULL)
    {
        skip("no buffer\n");
        goto Done;
    }
    FillMemory(Bytes, CHUNK, 'x');

    /* The peer never reads, so the connection fills and the sender is eventually refused. Every
     * byte counted here is a byte the sender was TOLD was accepted, which is the promise the
     * rest of this test holds the stack to. */
    ioctlsocket(Client, FIONBIO, (u_long *)&Mode);
    for (;;)
    {
        Result = send(Client, Bytes, CHUNK, 0);
        if (Result == SOCKET_ERROR)
        {
            Told = WSAGetLastError();
            if (Told != WSAEWOULDBLOCK)
                trace("the send stopped with error %d rather than a full buffer\n", Told);
            break;
        }
        if (Result == 0)
            break;

        Accepted += (ULONG)Result;
        if (Accepted > 8 * 1024 * 1024)
            break;      /* enough; this stack should refuse long before here */
    }
    trace("the sender was told %lu byte(s) were accepted\n", Accepted);

    /* With nothing accepted there is nothing for the resize to lose, and the counts below would
     * agree trivially. That is a setup that did not happen, not a stack that behaved. */
    if (Accepted == 0)
    {
        skip("nothing was accepted, so there is no promise to hold the resize to\n");
        HeapFree(GetProcessHeap(), 0, Bytes);
        goto Done;
    }

    /* Let any send that is on the wire finish, so what is left sits in the buffer with nothing
     * in flight - the state in which the resize below is not refused. */
    Sleep(500);
    trace("asking for a smaller send buffer\n");

    /* Now ask for a smaller send buffer. Whatever the stack does with the request, it may not
     * throw away bytes it has already accepted. */
    Result = setsockopt(Client, SOL_SOCKET, SO_SNDBUF, (PCSTR)&Smaller, sizeof(Smaller));
    if (Result != 0)
    {
        trace("the smaller send buffer was refused with error %d, which keeps the data safe\n",
              WSAGetLastError());
    }
    else
    {
        trace("the smaller send buffer was accepted\n");
    }

    /* Drain the peer with a deadline, and do NOT end the stream first. An earlier version called
     * shutdown here and deadlocked: with the buffer full and this thread the only reader, a
     * graceful shutdown cannot drain and never returns. Reading until the peer goes quiet needs
     * no cooperation from the sender and ends on its own.
     *
     * A stack that dropped the tail simply hands over less before going quiet, which is what this
     * counts. */
    Told = 5000;
    setsockopt(Peer, SOL_SOCKET, SO_RCVTIMEO, (PCSTR)&Told, sizeof(Told));

    for (;;)
    {
        Result = recv(Peer, Bytes, CHUNK, 0);
        if (Result == SOCKET_ERROR)
        {
            Told = WSAGetLastError();
            if (Told == WSAETIMEDOUT)
                trace("the peer went quiet with nothing more to give\n");
            else
                trace("the peer's receive failed with error %d\n", Told);
            break;
        }
        if (Result == 0)
            break;

        Received += (ULONG)Result;
        if (Received >= Accepted)
            break;      /* everything promised has arrived; no need to wait out the deadline */
    }

    trace("the peer was given %lu of the %lu byte(s) accepted\n", Received, Accepted);
    ok(Received == Accepted,
       "%lu byte(s) the sender was told were accepted never arrived\n",
       Accepted > Received ? Accepted - Received : 0);

    HeapFree(GetProcessHeap(), 0, Bytes);

Done:
    closesocket(Client);
    closesocket(Peer);

    ACancelledSendLeavesItsBytesInTheWindow();

    WSACleanup();
}
