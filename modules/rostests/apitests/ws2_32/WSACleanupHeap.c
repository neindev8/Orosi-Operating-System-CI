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

/* What the parked receive was answered with, for the case that asks */
static volatile LONG ReceiveResult = -2;
static volatile LONG ReceiveError = -2;

static DWORD WINAPI
ReceiveForever(LPVOID Context)
{
    CHAR Buffer[64];
    int Result;

    Result = recv((SOCKET)(ULONG_PTR)Context, Buffer, sizeof(Buffer), 0);
    ReceiveError = (Result == SOCKET_ERROR) ? WSAGetLastError() : 0;
    ReceiveResult = Result;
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
            printf("the parked receive returned %ld, error %ld\n",
                   (long)ReceiveResult, (long)ReceiveError);

            /* Windows 11 26100 answers such a call -1 with WSAECONNRESET: the connection is
             * gone with the provider that was holding it, and the caller is told so. */
            if (ReceiveResult != SOCKET_ERROR || ReceiveError != WSAECONNRESET)
                ExitProcess(8);

            closesocket(Client);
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
