/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests that shutting Winsock down after a close leaves the heap whole
 * COPYRIGHT:   Copyright 2026 Ostap Brehin <osbre@protonmail.com>
 */

#include "ws2_32.h"

/* Each case runs in a child of this process, because what it looks for kills the process it
 * happens in: the heap of a program that shuts Winsock down is found corrupt and the program is
 * stopped with STATUS_HEAP_CORRUPTION. A case that runs here would take the whole run with it. */

#define CASE_VARIABLE "WS2_CLEANUP_CASE"

#ifndef STATUS_HEAP_CORRUPTION
#define STATUS_HEAP_CORRUPTION ((DWORD)0xC0000374L)
#endif
#define UNREAD_BYTES  (2 * 1024 * 1024)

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

/* Hands over as much as the path will take without waiting, so the peer has data it never reads */
static ULONG
SendUnread(SOCKET Socket)
{
    static CHAR Buffer[64 * 1024];
    ULONG Total = 0;
    ULONG NonBlocking = 1;
    int Sent;

    ioctlsocket(Socket, FIONBIO, &NonBlocking);
    while (Total < UNREAD_BYTES)
    {
        Sent = send(Socket, Buffer, sizeof(Buffer), 0);
        if (Sent <= 0)
            break;
        Total += Sent;
    }

    return Total;
}

static HANDLE ReceiveThread;

/* What the parked call was answered with, for the cases that ask */
static volatile LONG ParkedResult = -2;
static volatile LONG ParkedError = -2;

/* Says what a parked call was answered with, in the one form every case prints */
static VOID
SayWhatItWasTold(PCSTR What)
{
    printf("the parked %s returned %ld, error %ld\n",
           What, (long)ParkedResult, (long)ParkedError);
}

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

/* Leaves a thread inside a call that will not answer until the socket is closed */
static VOID
ReceiveOnItsOwnThread(SOCKET Socket)
{
    ReceiveThread = CreateThread(NULL, 0, ReceiveForever, (LPVOID)(ULONG_PTR)Socket, 0, NULL);
}

static ULONG SenderDelay;

/* Gives the parked receive something to read at about the time the stop runs, so that the call
 * comes out of the provider while the process is letting its sockets go */
static DWORD WINAPI
SendAfterADelay(LPVOID Context)
{
    CHAR Byte = 'x';

    Sleep(SenderDelay);
    send((SOCKET)(ULONG_PTR)Context, &Byte, 1, 0);
    return 0;
}

/* The same wait, in the three other shapes a call can be parked in */
static DWORD WINAPI
ReceiveFromForever(LPVOID Context)
{
    CHAR Buffer[64];
    SOCKADDR_IN From;
    int Length = sizeof(From);
    int Result;

    Result = recvfrom((SOCKET)(ULONG_PTR)Context, Buffer, sizeof(Buffer), 0,
                      (SOCKADDR *)&From, &Length);
    ParkedError = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;
    ParkedResult = Result;
    return 0;
}

static DWORD WINAPI
AcceptForever(LPVOID Context)
{
    SOCKET Accepted;

    Accepted = accept((SOCKET)(ULONG_PTR)Context, NULL, NULL);
    ParkedError = (Accepted == INVALID_SOCKET) ? WSAGetLastError() : 0;
    ParkedResult = (Accepted == INVALID_SOCKET) ? SOCKET_ERROR : 0;
    if (Accepted != INVALID_SOCKET)
        closesocket(Accepted);
    return 0;
}

/* Somewhere that will not answer and will not refuse, so the connect is still on its way */
static DWORD WINAPI
ConnectForever(LPVOID Context)
{
    SOCKADDR_IN Address;
    int Result;

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = inet_addr("10.255.255.1");
    Address.sin_port = htons(9);
    Result = connect((SOCKET)(ULONG_PTR)Context, (SOCKADDR *)&Address, sizeof(Address));
    ParkedError = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;
    ParkedResult = Result;
    return 0;
}

/* Parks one call of the given shape and gives it time to settle into the provider */
static HANDLE
ParkACall(LPTHREAD_START_ROUTINE What, SOCKET Socket)
{
    HANDLE Thread = CreateThread(NULL, 0, What, (LPVOID)(ULONG_PTR)Socket, 0, NULL);

    if (Thread)
        Sleep(500);
    return Thread;
}

/* Waits for the parked call to come out; says so and fails the case when it never does */
static VOID
WaitForTheParkedCall(HANDLE Thread, PCSTR What)
{
    if (WaitForSingleObject(Thread, 10000) != WAIT_OBJECT_0)
    {
        printf("the parked %s never came back\n", What);
        ExitProcess(7);
    }
}

static DWORD WINAPI
CloseOnThread(LPVOID Context)
{
    closesocket((SOCKET)(ULONG_PTR)Context);
    return 0;
}

static VOID
CloseOnItsOwnThread(SOCKET Socket)
{
    HANDLE Thread = CreateThread(NULL, 0, CloseOnThread, (LPVOID)(ULONG_PTR)Socket, 0, NULL);

    if (!Thread)
    {
        closesocket(Socket);
        return;
    }

    WaitForSingleObject(Thread, 10000);
    CloseHandle(Thread);
}

static VOID
RunCase(ULONG Case)
{
    WSADATA Data;
    SOCKET Client, Peer;
    LINGER Linger;
    CHAR Buffer[64];
    ULONG Index;

    WSAStartup(MAKEWORD(2, 2), &Data);

    /* A case that says nothing looks exactly like a case whose answer is a silence, so each one
     * announces itself and says when it reached the end. A case that ends the process on purpose
     * never prints its end, which is how a run shows where it stopped rather than leaving a gap
     * to be read as a measurement. */
    printf("==CASE %lu START\n", Case);
    fflush(stdout);

    switch (Case)
    {
        case 0: /* nothing between the two calls */
            break;

        case 1: /* a socket that was never used */
            closesocket(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
            break;

        case 2: /* a pair that said everything it had to say */
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            send(Client, "hello", 5, 0);
            recv(Peer, Buffer, sizeof(Buffer), 0);
            closesocket(Client);
            closesocket(Peer);
            break;

        case 3: /* a close with bytes the peer never read */
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            SendUnread(Client);
            closesocket(Client);
            closesocket(Peer);
            break;

        case 4: /* the same, closed abortively */
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            SendUnread(Client);
            Linger.l_onoff = 1;
            Linger.l_linger = 0;
            setsockopt(Client, SOL_SOCKET, SO_LINGER, (PCSTR)&Linger, sizeof(Linger));
            closesocket(Client);
            closesocket(Peer);
            break;

        case 5: /* a close with unread bytes, on a thread of its own */
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            SendUnread(Client);
            CloseOnItsOwnThread(Client);
            CloseOnItsOwnThread(Peer);
            break;

        case 7: /* the same as 5, and nothing is shut down afterwards */
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            SendUnread(Client);
            CloseOnItsOwnThread(Client);
            CloseOnItsOwnThread(Peer);
            return; /* no WSACleanup: what the cases above do without it */

        case 8: /* a thread waiting inside a receive that has nothing to read */
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            ReceiveOnItsOwnThread(Peer);
            Sleep(500);
            break;

        case 9: /* the same, with the receive ended before the shutdown */
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            ReceiveOnItsOwnThread(Peer);
            Sleep(500);
            closesocket(Peer);
            WaitForSingleObject(ReceiveThread, 10000);
            closesocket(Client);
            break;

        case 10: /* the call comes back after the shutdown, and has to finish it */
        {
            SOCKET Later;
            WSADATA Again;
            int Error;

            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            ReceiveOnItsOwnThread(Peer);
            Sleep(500);

            WSACleanup();

            /* Winsock is down from here, whatever is still inside a call */
            Later = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            Error = WSAGetLastError();
            if (Later != INVALID_SOCKET || Error != WSANOTINITIALISED)
            {
                printf("a socket after the shutdown gave %p, error %d\n",
                       (void *)Later, Error);
                ExitProcess(2);
            }

            /* The thread inside the receive comes out now and finishes the teardown */
            if (WaitForSingleObject(ReceiveThread, 10000) != WAIT_OBJECT_0)
            {
                printf("the receive never came back\n");
                ExitProcess(3);
            }
            closesocket(Client);

            /* And Winsock starts again in the same program */
            if (WSAStartup(MAKEWORD(2, 2), &Again) != 0)
            {
                printf("the second start failed, error %d\n", WSAGetLastError());
                ExitProcess(4);
            }
            Later = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (Later == INVALID_SOCKET)
            {
                printf("a socket after the second start failed, error %d\n", WSAGetLastError());
                ExitProcess(5);
            }
            closesocket(Later);
            break;
        }

        case 11: /* the call coming out at the moment of the stop, over and over */
        {
            HANDLE Sender;
            ULONG Round;

            /* Each round's stop has to be the last one, so let go of the start above first */
            WSACleanup();

            for (Round = 0; Round < 50; Round++)
            {
                WSADATA RoundData;

                if (WSAStartup(MAKEWORD(2, 2), &RoundData) != 0)
                {
                    printf("round %lu could not start Winsock, error %d\n",
                           Round, WSAGetLastError());
                    ExitProcess(6);
                }

                Client = MakePair(&Peer);
                if (Client == INVALID_SOCKET)
                {
                    WSACleanup();
                    break;
                }

                ReceiveOnItsOwnThread(Peer);
                Sleep(10);

                SenderDelay = Round % 3;
                Sender = CreateThread(NULL, 0, SendAfterADelay,
                                      (LPVOID)(ULONG_PTR)Client, 0, NULL);

                WSACleanup();

                if (Sender)
                {
                    WaitForSingleObject(Sender, 10000);
                    CloseHandle(Sender);
                }
                if (ReceiveThread)
                {
                    WaitForSingleObject(ReceiveThread, 10000);
                    CloseHandle(ReceiveThread);
                    ReceiveThread = NULL;
                }
            }

            return;
        }

        case 12: /* what the parked call is answered with when Winsock is stopped under it */
        {
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;
            ReceiveOnItsOwnThread(Peer);
            Sleep(500);

            WSACleanup();

            if (WaitForSingleObject(ReceiveThread, 10000) != WAIT_OBJECT_0)
            {
                printf("the parked receive never came back\n");
                ExitProcess(7);
            }

            /* Printed whatever it says, so that a run shows the answer and not only a verdict */
            SayWhatItWasTold("receive");

            /* Windows 11 26100 answers such a call -1 with WSAECONNRESET: the connection is
             * gone with the provider that was holding it, and the caller is told so. */
            if (ParkedResult != SOCKET_ERROR || ParkedError != WSAECONNRESET)
                ExitProcess(8);

            closesocket(Client);
            break;
        }

        case 13: /* the same question of a datagram socket, which has no connection to lose */
        {
            SOCKADDR_IN Address;
            HANDLE Parked;

            Peer = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (Peer == INVALID_SOCKET)
                break;
            ZeroMemory(&Address, sizeof(Address));
            Address.sin_family = AF_INET;
            Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(Peer, (SOCKADDR *)&Address, sizeof(Address)) != 0)
                break;

            Parked = ParkACall(ReceiveFromForever, Peer);
            if (!Parked)
                break;

            WSACleanup();

            WaitForTheParkedCall(Parked, "receive-from");
            SayWhatItWasTold("receive-from");
            break;
        }

        case 14: /* and of a socket that is listening, where there is no connection yet */
        {
            SOCKADDR_IN Address;
            HANDLE Parked;

            Peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (Peer == INVALID_SOCKET)
                break;
            ZeroMemory(&Address, sizeof(Address));
            Address.sin_family = AF_INET;
            Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(Peer, (SOCKADDR *)&Address, sizeof(Address)) != 0 ||
                listen(Peer, 1) != 0)
                break;

            Parked = ParkACall(AcceptForever, Peer);
            if (!Parked)
                break;

            WSACleanup();

            WaitForTheParkedCall(Parked, "accept");
            SayWhatItWasTold("accept");
            break;
        }

        case 15: /* and of a connection that is still on its way out */
        {
            HANDLE Parked;

            Peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (Peer == INVALID_SOCKET)
                break;

            Parked = ParkACall(ConnectForever, Peer);
            if (!Parked)
                break;

            WSACleanup();

            WaitForTheParkedCall(Parked, "connect");
            SayWhatItWasTold("connect");
            break;
        }

        case 16: /* the control: the same receive, ended by a close and not by a shutdown */
        {
            HANDLE Parked;

            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;

            Parked = ParkACall(ReceiveForever, Peer);
            if (!Parked)
                break;

            /* No stop anywhere: this is what the close path answers, and it has an owner */
            closesocket(Peer);

            WaitForTheParkedCall(Parked, "receive under a close");
            SayWhatItWasTold("receive under a close");
            closesocket(Client);
            break;
        }

        case 17: /* and ended by an abortive close, which is the shape the stop could borrow */
        {
            HANDLE Parked;

            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;

            Parked = ParkACall(ReceiveForever, Peer);
            if (!Parked)
                break;

            /* Linger with no time to linger in is what makes a close abortive, and an abortive
             * close is the one thing a program can already ask for that takes the connection
             * down rather than cancelling the call waiting on it. What the parked receive is
             * told here is therefore what a stop would be able to tell it without any new
             * answer having to be invented in the driver. */
            Linger.l_onoff = 1;
            Linger.l_linger = 0;
            setsockopt(Peer, SOL_SOCKET, SO_LINGER, (PCSTR)&Linger, sizeof(Linger));
            closesocket(Peer);

            WaitForTheParkedCall(Parked, "receive under an abortive close");
            SayWhatItWasTold("receive under an abortive close");
            closesocket(Client);
            break;
        }

        /* The three other shapes, ended by a close and not by a stop. The platform's stop
         * turns out to close the process's sockets and let each call be answered by its own
         * socket going away, so what a close tells each shape is what a faithful stop would
         * have to tell it, and these three are the ones nothing has asked yet. */
        case 18: /* a datagram receive, ended by a close */
        {
            SOCKADDR_IN Address;
            HANDLE Parked;

            Peer = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (Peer == INVALID_SOCKET)
                break;
            ZeroMemory(&Address, sizeof(Address));
            Address.sin_family = AF_INET;
            Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(Peer, (SOCKADDR *)&Address, sizeof(Address)) != 0)
                break;

            Parked = ParkACall(ReceiveFromForever, Peer);
            if (!Parked)
                break;

            closesocket(Peer);

            WaitForTheParkedCall(Parked, "receive-from under a close");
            SayWhatItWasTold("receive-from under a close");
            break;
        }

        case 19: /* an accept, ended by a close of the socket it is listening on */
        {
            SOCKADDR_IN Address;
            HANDLE Parked;

            Peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (Peer == INVALID_SOCKET)
                break;
            ZeroMemory(&Address, sizeof(Address));
            Address.sin_family = AF_INET;
            Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (bind(Peer, (SOCKADDR *)&Address, sizeof(Address)) != 0 ||
                listen(Peer, 1) != 0)
                break;

            Parked = ParkACall(AcceptForever, Peer);
            if (!Parked)
                break;

            closesocket(Peer);

            WaitForTheParkedCall(Parked, "accept under a close");
            SayWhatItWasTold("accept under a close");
            break;
        }

        case 20: /* a connection on its way out, ended by a close */
        {
            HANDLE Parked;

            Peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (Peer == INVALID_SOCKET)
                break;

            Parked = ParkACall(ConnectForever, Peer);
            if (!Parked)
                break;

            closesocket(Peer);

            WaitForTheParkedCall(Parked, "connect under a close");
            SayWhatItWasTold("connect under a close");
            break;
        }

        case 21: /* a BLOCKING receive, cancelled where it waits rather than closed */
        {
            HANDLE Parked;

            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;

            Parked = ParkACall(ReceiveForever, Client);
            if (!Parked)
                break;

            /* Cancel the request without closing anything, so what comes back is the answer to a
             * cancellation and nothing else: no cleanup, no teardown, no peer going away. */
            if (!CancelIoEx((HANDLE)Client, NULL))
                printf("the cancel itself failed with %lu\n", GetLastError());

            WaitForTheParkedCall(Parked, "blocking receive, cancelled where it waits");
            SayWhatItWasTold("blocking receive, cancelled where it waits");

            /* A blocking call is told its wait was interrupted. */
            if (ParkedError != WSAEINTR)
                ExitProcess(8);

            /* And the socket survives the cancellation: cancelling a call must end the call, not
             * the connection. A send here has to be accepted or refused for space, never
             * answered with a teardown error. */
            {
                CHAR One = 'x';
                int Sent = send(Client, &One, 1, 0);
                int Told = (Sent == SOCKET_ERROR) ? WSAGetLastError() : 0;

                printf("after the cancel a send returned %d, error %d\n", Sent, Told);
                if (Sent == SOCKET_ERROR && Told != WSAEWOULDBLOCK)
                    ExitProcess(10);
            }

            closesocket(Client);
            closesocket(Peer);
            break;
        }

        case 22: /* the same cancellation, but of an OVERLAPPED receive */
        {
            WSAOVERLAPPED Overlapped;
            WSABUF Buffer;
            CHAR Bytes[16];
            DWORD Got = 0, Flags = 0;
            INT Result;

            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;

            memset(&Overlapped, 0, sizeof(Overlapped));
            Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            Buffer.buf = Bytes;
            Buffer.len = sizeof(Bytes);

            Result = WSARecv(Client, &Buffer, 1, &Got, &Flags, &Overlapped, NULL);
            if (Result == 0)
            {
                printf("the overlapped receive completed at once, nothing to cancel\n");
            }
            else if (WSAGetLastError() != WSA_IO_PENDING)
            {
                printf("the overlapped receive failed to start, error %d\n", WSAGetLastError());
            }
            else
            {
                if (!CancelIoEx((HANDLE)Client, (LPOVERLAPPED)&Overlapped))
                    printf("the cancel itself failed with %lu\n", GetLastError());

                if (WSAGetOverlappedResult(Client, &Overlapped, &Got, TRUE, &Flags))
                {
                    printf("the overlapped receive, cancelled, reported success, %lu byte(s)\n",
                           Got);
                    ExitProcess(9);
                }
                else
                {
                    int Told = WSAGetLastError();

                    printf("the overlapped receive, cancelled, returned -1, error %d\n", Told);

                    /* An overlapped request is told its operation was aborted, which is a
                     * different answer from the blocking one above and must stay different. */
                    if (Told != WSA_OPERATION_ABORTED)
                        ExitProcess(9);
                }
            }

            CloseHandle(Overlapped.hEvent);
            closesocket(Client);
            closesocket(Peer);
            break;
        }

        case 23: /* a connect still connecting, cancelled where it waits rather than closed */
        {
            HANDLE Parked;

            Peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (Peer == INVALID_SOCKET)
                break;

            Parked = ParkACall(ConnectForever, Peer);
            if (!Parked)
                break;

            /* Cancel the request without closing anything, so the answer belongs to the
             * cancellation and not to the handle going away. The two are different answers on
             * a connect: cancelled is an interrupted call, closed is a socket that is gone. */
            if (!CancelIoEx((HANDLE)Peer, NULL))
                printf("the cancel itself failed with %lu\n", GetLastError());

            WaitForTheParkedCall(Parked, "blocking connect, cancelled where it waits");
            SayWhatItWasTold("blocking connect, cancelled where it waits");

            if (ParkedError != WSAEINTR)
                ExitProcess(11);

            closesocket(Peer);
            break;
        }

        case 24: /* the same parked receive, closed EXPLICITLY, with the stop only afterwards */
        {
            HANDLE Parked;

            /* Case 12 parks a receive and lets WSACleanup close the socket under it, and is told
             * its call was interrupted. Case 16 closes the very same socket with closesocket and
             * is told the connection was reset. Same socket, same parked call - so the answer
             * turns on HOW the close was reached, not on which socket went first.
             *
             * This case closes it explicitly and only then stops Winsock, so the close that ends
             * the parked call is the ordinary one and the stop has nothing left to close. If this
             * answers like case 16, the difference lives in the cleanup path's own close. */
            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
                break;

            Parked = ParkACall(ReceiveForever, Peer);
            if (!Parked)
                break;

            closesocket(Peer);

            WaitForTheParkedCall(Parked, "receive under an explicit close before the stop");
            SayWhatItWasTold("receive under an explicit close before the stop");

            WSACleanup();

            closesocket(Client);
            break;
        }

        case 25: /* the case 12 question asked ten times, to see whether the answer is stable */
        {
            WSADATA Data;
            ULONG Reset = 0, Interrupted = 0, Other = 0;
            ULONG Round;

            /* Everything else about case 12 and case 16 is now known to be identical: the same
             * socket, the same parked call through the same helper, and the same path through
             * WSPCloseSocket - the trace shows neither early-out firing and no disconnect issued
             * in either. The one difference left is that the stop closes the peer's partner
             * microseconds after the parked socket, where an explicit close leaves it open.
             *
             * If that second close is racing the first one's answer, this will not give the same
             * reply ten times. A stable answer means something decides it, and we are looking in
             * the wrong place for a race. */
            for (Round = 0; Round < 10; Round++)
            {
                HANDLE Parked;

                /* The previous round's stop took the count to zero, so start it again */
                if (Round > 0 && WSAStartup(MAKEWORD(2, 2), &Data) != 0)
                    break;

                Client = MakePair(&Peer);
                if (Client == INVALID_SOCKET)
                    break;

                Parked = ParkACall(ReceiveForever, Peer);
                if (!Parked)
                    break;

                WSACleanup();

                if (WaitForSingleObject(Parked, 10000) != WAIT_OBJECT_0)
                {
                    printf("round %lu: the parked receive never came back\n", Round);
                    ExitProcess(7);
                }
                CloseHandle(Parked);

                printf("round %lu: the parked receive was told %ld\n", Round, ParkedError);
                if (ParkedError == WSAECONNRESET)
                    Reset++;
                else if (ParkedError == WSAEINTR)
                    Interrupted++;
                else
                    Other++;
            }

            printf("ten rounds: %lu reset, %lu interrupted, %lu something else\n",
                   Reset, Interrupted, Other);
            break;
        }

        case 26: /* whether stopping Winsock frees a socket that still has a call parked on it */
        {
            HANDLE Parked;
            PVOID Blocks[256];
            ULONG Index2, Damaged = 0;
            SIZE_T Size;

            /* msafd frees its SOCKET_INFORMATION into the PROCESS heap - `GlobalHeap =
             * GetProcessHeap()` - so a test can police it directly.
             *
             * The trace says the stop reaches that free with the socket's reference count at 1,
             * where an ordinary closesocket leaves it at 3: the wrapper holds one and the parked
             * call holds another. At 1 the closing dereference is the last one, so the structure
             * is released while a receive is still sitting inside it.
             *
             * Freed memory that nobody reuses stays readable and the fault is invisible, which is
             * why the existing cases pass. So: take the block back with a pattern of our own, and
             * see whether anything writes through it afterwards. */
            if (!HeapSetInformation(NULL, HeapEnableTerminationOnCorruption, NULL, 0))
                printf("termination on corruption could not be armed, error %lu\n",
                       GetLastError());

            Client = MakePair(&Peer);
            if (Client == INVALID_SOCKET)
            {
                printf("no connected pair, error %d\n", WSAGetLastError());
                break;
            }

            Parked = ParkACall(ReceiveForever, Peer);
            if (!Parked)
            {
                printf("no thread to park the receive on, error %lu\n", GetLastError());
                break;
            }

            printf("a receive is parked; stopping Winsock under it\n");
            WSACleanup();

            /* Reclaim whatever was just released. The structure's size is msafd's business, so
             * cover a range rather than guess it, and mark every byte. */
            ZeroMemory(Blocks, sizeof(Blocks));
            for (Index2 = 0; Index2 < 256; Index2++)
            {
                /* Two earlier runs caught nothing, and the reason was the net, not the defect:
                 * the structure is 800 bytes, and neither range contained 800 - the first stepped
                 * 192 + 64k, which goes 768 then 832, and the second was powers of two. An
                 * allocator hands a freed block back to a request of its own size first, so ask
                 * for exactly that, with its two neighbours in case the heap rounds. */
                Size = (Index2 % 4 == 1) ? 768 : ((Index2 % 4 == 2) ? 832 : 800);
                Blocks[Index2] = HeapAlloc(GetProcessHeap(), 0, Size);
                if (Blocks[Index2])
                    FillMemory(Blocks[Index2], Size, 0x5A);
            }

            /* Now let the parked receive come out, on a socket whose structure is gone. */
            if (WaitForSingleObject(Parked, 10000) != WAIT_OBJECT_0)
            {
                printf("the parked receive never came back\n");
                ExitProcess(7);
            }
            CloseHandle(Parked);
            printf("the parked receive was told %ld\n", ParkedError);

            for (Index2 = 0; Index2 < 256; Index2++)
            {
                PUCHAR Bytes = Blocks[Index2];

                if (!Bytes)
                    continue;

                for (Size = 0;
                     Size < (SIZE_T)((Index2 % 4 == 1) ? 768 : ((Index2 % 4 == 2) ? 832 : 800));
                     Size++)
                {
                    if (Bytes[Size] != 0x5A)
                    {
                        if (Damaged == 0)
                            printf("block %lu byte %Iu was changed from 5A to %02X after the "
                                   "stop\n", Index2, Size, Bytes[Size]);
                        Damaged++;
                        break;
                    }
                }
            }

            if (!HeapValidate(GetProcessHeap(), 0, NULL))
            {
                printf("the process heap no longer validates after the stop\n");
                ExitProcess(12);
            }

            printf("%lu of 256 reclaimed block(s) were written through after the stop\n", Damaged);
            if (Damaged != 0)
                ExitProcess(13);

            break;
        }

        case 6: /* four of them at once, which is what the close tests do */
            for (Index = 0; Index < 4; Index++)
            {
                Client = MakePair(&Peer);
                if (Client == INVALID_SOCKET)
                    break;
                SendUnread(Client);
                if (Index & 1)
                {
                    Linger.l_onoff = 1;
                    Linger.l_linger = 0;
                    setsockopt(Client, SOL_SOCKET, SO_LINGER, (PCSTR)&Linger, sizeof(Linger));
                }
                CloseOnItsOwnThread(Client);
                CloseOnItsOwnThread(Peer);
            }
            break;
    }

    printf("==CASE %lu END\n", Case);
    fflush(stdout);

    WSACleanup();
}

static BOOL
RunCaseInChild(ULONG Case, PDWORD ExitCode)
{
    CHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32], Value[16];
    STARTUPINFOA StartupInfo;
    PROCESS_INFORMATION Process;
    BOOL Ok;

    if (!GetModuleFileNameA(NULL, Path, sizeof(Path)))
        return FALSE;

    _snprintf(Value, sizeof(Value), "%lu", Case);
    SetEnvironmentVariableA(CASE_VARIABLE, Value);
    _snprintf(CommandLine, sizeof(CommandLine), "\"%s\" WSACleanupHeap", Path);

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    Ok = CreateProcessA(Path, CommandLine, NULL, NULL, TRUE, 0, NULL, NULL,
                        &StartupInfo, &Process);
    SetEnvironmentVariableA(CASE_VARIABLE, NULL);
    if (!Ok)
        return FALSE;

    if (WaitForSingleObject(Process.hProcess, 60000) != WAIT_OBJECT_0)
    {
        TerminateProcess(Process.hProcess, 1);
        *ExitCode = WAIT_TIMEOUT;
    }
    else if (!GetExitCodeProcess(Process.hProcess, ExitCode))
    {
        *ExitCode = (DWORD)-1;
    }

    CloseHandle(Process.hThread);
    CloseHandle(Process.hProcess);

    return TRUE;
}

static PCSTR CaseNames[] =
{
    "nothing between starting and stopping",
    "a socket that was never used",
    "a pair that read everything",
    "a close with bytes the peer never read",
    "an abortive close with bytes the peer never read",
    "a close with unread bytes on a thread of its own",
    "four such pairs closed on their own threads",
    "a close on its own thread, with nothing shut down afterwards",
    "a thread waiting inside a receive when Winsock is shut down",
    "the same, with the receive ended first",
    "a receive that comes back after the shutdown and finishes it",
    "fifty rounds of a receive coming back at the moment of the shutdown",
    "what a receive parked over the shutdown is answered with",
    "what a receive-from parked over the shutdown is answered with",
    "what an accept parked over the shutdown is answered with",
    "what a connect parked over the shutdown is answered with",
    "what a receive parked under a close is answered with",
    "what a receive parked under an abortive close is answered with",
    "what a receive-from parked under a close is answered with",
    "what an accept parked under a close is answered with",
    "what a connect parked under a close is answered with",
    "what a blocking receive cancelled where it waits is answered with",
    "what an overlapped receive cancelled the same way is answered with",
    "what a blocking connect cancelled where it waits is answered with",
    "what a receive closed explicitly, with the stop only afterwards, is answered with",
    "whether the stop answers a parked receive the same way ten times running",
    "whether the stop frees a socket that still has a call parked on it",
};

START_TEST(WSACleanupHeap)
{
    CHAR Value[16];
    DWORD ExitCode;
    ULONG Case;

    /* The child says which case it is through the environment */
    if (GetEnvironmentVariableA(CASE_VARIABLE, Value, sizeof(Value)) > 0)
    {
        RunCase((ULONG)atoi(Value));
        return;
    }

    for (Case = 0; Case < RTL_NUMBER_OF(CaseNames); Case++)
    {
        ExitCode = 0;
        if (!RunCaseInChild(Case, &ExitCode))
        {
            skip("case %lu could not be started, error %lu\n", Case, GetLastError());
            continue;
        }

        /* A case may not finish, because a close with bytes the peer has not read does not
         * always come back; that is its own test and its own card, and all this one asks is
         * that shutting Winsock down leaves the program standing. */
        if (ExitCode == WAIT_TIMEOUT)
        {
            trace("case %lu, %s: did not finish; a call it makes did not come back\n",
                  Case, CaseNames[Case]);
            continue;
        }

        ok(ExitCode != STATUS_HEAP_CORRUPTION,
           "case %lu, %s: the heap was found corrupt\n", Case, CaseNames[Case]);
        ok(ExitCode == 0, "case %lu, %s: the program ended with 0x%08lx\n",
           Case, CaseNames[Case], ExitCode);
    }
}
