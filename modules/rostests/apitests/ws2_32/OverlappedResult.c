/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL - See COPYING in the top level directory
 * PURPOSE:     Test that a failed WSAGetOverlappedResult always says why
 * COPYRIGHT:   Copyright 2027 worker-nr-tcpip3
 */

#include "ws2_32.h"

/* A socket call that fails has to name its error. WSAGetOverlappedResult
   returning FALSE with WSAGetLastError() == 0 tells a caller that the call
   did not succeed and that nothing went wrong, which cannot both be acted
   on: code that branches on the return value and then asks why is left
   without an answer, and code that branches on the error alone is told the
   operation finished when it did not.

   This is a contract, not a timing question, which is deliberate. The
   window that exposes it is narrow and load-dependent, so a test that
   asserted a particular completion time would be intermittent by
   construction and would stay red for a reason nobody could fix. Every
   poll below is free to find the request still pending - that is a normal
   answer and is counted, not judged. What is judged is only this: on every
   call that returned FALSE, the error was not zero. */

#define PAIRS        32
#define POLL_LIMIT   2000

struct PAIR
{
    SOCKET Client;
    SOCKET Server;
    WSAOVERLAPPED Overlapped;
    char Buffer[64];
    DWORD Flags;
    BOOL Done;
};

static struct PAIR Pairs[PAIRS];

START_TEST(OverlappedResult)
{
    WSADATA wsaData;
    SOCKET Listener = INVALID_SOCKET;
    SOCKADDR_IN Address;
    WSABUF WsaBuf;
    DWORD Bytes;
    DWORD Flags;
    int Len;
    int ret;
    int error;
    SIZE_T i;
    SIZE_T Poll;
    SIZE_T Outstanding;
    SIZE_T Violations = 0;
    SIZE_T Witnessed = 0;
    BOOL WasPending;
    SIZE_T FalseCalls = 0;
    SIZE_T IncompleteCalls = 0;
    SIZE_T Completed = 0;

    ret = WSAStartup(MAKEWORD(2, 2), &wsaData);
    ok(ret == 0, "WSAStartup failed with %d\n", ret);
    if (ret != 0)
        return;

    for (i = 0; i < PAIRS; i++)
    {
        Pairs[i].Client = INVALID_SOCKET;
        Pairs[i].Server = INVALID_SOCKET;
        Pairs[i].Done = FALSE;
    }

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Listener == INVALID_SOCKET)
    {
        skip("Failed to create listening socket, error %d\n", WSAGetLastError());
        goto Exit;
    }

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_port = 0;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    ret = bind(Listener, (SOCKADDR *)&Address, sizeof(Address));
    if (ret == SOCKET_ERROR)
    {
        skip("Failed to bind, error %d\n", WSAGetLastError());
        goto Exit;
    }

    ret = listen(Listener, PAIRS);
    if (ret == SOCKET_ERROR)
    {
        skip("Failed to listen, error %d\n", WSAGetLastError());
        goto Exit;
    }

    Len = sizeof(Address);
    ret = getsockname(Listener, (SOCKADDR *)&Address, &Len);
    if (ret == SOCKET_ERROR)
    {
        skip("Failed to get the listening address, error %d\n", WSAGetLastError());
        goto Exit;
    }

    /* Park one overlapped receive on each of many connections. Many, because
       the window is entered only when the request completes while the call is
       inside it; one connection would find it rarely enough to look green. */
    for (i = 0; i < PAIRS; i++)
    {
        Pairs[i].Client = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP,
                                     NULL, 0, WSA_FLAG_OVERLAPPED);
        if (Pairs[i].Client == INVALID_SOCKET)
        {
            skip("[%Iu] Failed to create client socket, error %d\n", i, WSAGetLastError());
            goto Exit;
        }

        ret = connect(Pairs[i].Client, (SOCKADDR *)&Address, sizeof(Address));
        if (ret == SOCKET_ERROR)
        {
            skip("[%Iu] Failed to connect, error %d\n", i, WSAGetLastError());
            goto Exit;
        }

        Pairs[i].Server = accept(Listener, NULL, NULL);
        if (Pairs[i].Server == INVALID_SOCKET)
        {
            skip("[%Iu] Failed to accept, error %d\n", i, WSAGetLastError());
            goto Exit;
        }

        ZeroMemory(&Pairs[i].Overlapped, sizeof(Pairs[i].Overlapped));
        Pairs[i].Overlapped.hEvent = WSACreateEvent();
        Pairs[i].Flags = 0;
        WsaBuf.len = sizeof(Pairs[i].Buffer);
        WsaBuf.buf = Pairs[i].Buffer;

        ret = WSARecv(Pairs[i].Client, &WsaBuf, 1, NULL,
                      &Pairs[i].Flags, &Pairs[i].Overlapped, NULL);
        error = WSAGetLastError();
        if (ret != SOCKET_ERROR || error != WSA_IO_PENDING)
        {
            skip("[%Iu] WSARecv did not park: returned %d error %d\n", i, ret, error);
            goto Exit;
        }
    }

    /* Close one connection and poll that same one at once, then the next.
       Closing them all first and polling afterwards was measured doing the
       opposite of what it was for: every completion had the time of the
       remaining closes to land, and all 32 were finished before the first
       poll, so the window was never entered once in six runs. The request
       has to still be in flight when the call is made, which means nothing
       may happen between the close and the poll. */
    for (i = 0; i < PAIRS; i++)
    {
        closesocket(Pairs[i].Server);
        Pairs[i].Server = INVALID_SOCKET;

        for (Poll = 0; Poll < POLL_LIMIT; Poll++)
        {
            Bytes = 0x55555555;
            Flags = 0x55555555;
            SetLastError(0xdeadbeef);
            /* Whether the request is still pending as the call begins is the
               only way from out here to tell the window apart from a receive
               that had already finished: once the call returns, a request that
               finished during it and one that finished before it look alike. */
            WasPending = !HasOverlappedIoCompleted(&Pairs[i].Overlapped);
            ret = WSAGetOverlappedResult(Pairs[i].Client, &Pairs[i].Overlapped,
                                         &Bytes, FALSE, &Flags);
            error = WSAGetLastError();

            if (WasPending)
                Witnessed++;

            if (ret)
            {
                Completed++;
                break;
            }

            FalseCalls++;

            if (error == WSA_IO_INCOMPLETE)
            {
                IncompleteCalls++;
                continue;
            }

            /* Any other error is a real answer and ends this one. */
            if (error != 0 && error != 0xdeadbeef)
                break;

            /* FALSE with no error, or with the last error untouched. Either
               way the caller is told the call failed and not told why. */
            Violations++;
            break;
        }
        Pairs[i].Done = TRUE;
    }
    Outstanding = PAIRS - Completed;

    trace("%Iu polls began with the request still pending; %Iu polls returned "
          "FALSE, of which %Iu said WSA_IO_INCOMPLETE; %Iu receives completed, "
          "%Iu still outstanding\n",
          Witnessed, FalseCalls, IncompleteCalls, Completed, Outstanding);

    /* Skip on the witness, never on the absence of failure. A run where no
       call returned FALSE is what a repaired msafd is supposed to look like,
       so treating that as "not measured" would make this test unable to pass
       however correct the code was; and treating it as a pass would make it
       unable to notice it had measured nothing. What separates the two is
       whether any call began with its request still pending - that is the
       window, whichever way the call then answered. */
    if (Witnessed == 0)
    {
        skip("no poll began with its receive still pending; the window this "
             "test is about was never entered, so this run says nothing either "
             "way about how a call inside it answers\n");
        goto Exit;
    }

    ok(Violations == 0,
       "WSAGetOverlappedResult returned FALSE with WSAGetLastError() == 0 on %Iu of %d "
       "parked receives; a call that failed has to name its error\n",
       Violations, PAIRS);

Exit:
    for (i = 0; i < PAIRS; i++)
    {
        if (Pairs[i].Server != INVALID_SOCKET)
            closesocket(Pairs[i].Server);
        if (Pairs[i].Client != INVALID_SOCKET)
            closesocket(Pairs[i].Client);
        if (Pairs[i].Overlapped.hEvent != NULL)
            WSACloseEvent(Pairs[i].Overlapped.hEvent);
    }
    if (Listener != INVALID_SOCKET)
        closesocket(Listener);

    WSACleanup();
}
