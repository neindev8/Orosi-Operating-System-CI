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
    WSACleanup();
}
