/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Windows Filtering Platform pended classification test, user-mode part
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <winsock2.h>

#include "wfp_pend.h"

typedef struct _CONNECT_JOB
{
    SOCKET Socket;
    int Result;
    int Error;
    DWORD Elapsed;
} CONNECT_JOB;

static struct sockaddr_in Server;

static
DWORD
WINAPI
ConnectThread(
    _In_ LPVOID Parameter)
{
    CONNECT_JOB *Job = Parameter;
    DWORD Start = GetTickCount();

    Job->Result = connect(Job->Socket, (struct sockaddr *)&Server, sizeof(Server));
    Job->Error = Job->Result ? WSAGetLastError() : 0;
    Job->Elapsed = GetTickCount() - Start;
    return 0;
}

static
VOID
SetMode(
    _In_ ULONG Mode)
{
    ok_eq_int(KmtSendUlongToDriver(IOCTL_WFPPEND_MODE, Mode), ERROR_SUCCESS);
}

static
UINT64
CheckMode(
    _In_ ULONG Mode)
{
    union
    {
        ULONG Mode;
        UINT64 Handle;
    } Buffer;
    DWORD Length = sizeof(Buffer);

    Buffer.Handle = 0;
    Buffer.Mode = Mode;
    ok_eq_int(KmtSendBufferToDriver(IOCTL_WFPPEND_CHECK, &Buffer, sizeof(ULONG), &Length), ERROR_SUCCESS);
    return Length == sizeof(UINT64) ? Buffer.Handle : 0;
}

/* Connects with the given mode and returns the result; the accepted socket is closed */
static
int
TryConnect(
    _In_ SOCKET Listener,
    _In_ ULONG Mode,
    _Out_ PDWORD Elapsed)
{
    CONNECT_JOB Job;
    SOCKET Accepted;
    fd_set Set;
    struct timeval Timeout = { 0, 200000 };

    SetMode(Mode);
    Job.Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Job.Socket != INVALID_SOCKET, "socket failed: %d\n", WSAGetLastError());
    ConnectThread(&Job);
    *Elapsed = Job.Elapsed;

    FD_ZERO(&Set);
    FD_SET(Listener, &Set);
    if (Job.Result == 0 && select(0, &Set, NULL, NULL, &Timeout) == 1)
    {
        Accepted = accept(Listener, NULL, NULL);
        if (Accepted != INVALID_SOCKET)
        {
            closesocket(Accepted);
        }
    }
    closesocket(Job.Socket);
    return Job.Result ? Job.Error : 0;
}

START_TEST(WfpPend)
{
    SOCKET Listener;
    CONNECT_JOB Job;
    HANDLE Thread;
    WSADATA WsaData;
    UINT64 Stale;
    DWORD Error, Elapsed, Length;
    int Result;

    Error = WSAStartup(MAKEWORD(2, 2), &WsaData);
    ok_eq_int(Error, 0);
    if (Error)
    {
        return;
    }

    Error = KmtLoadAndOpenDriver(L"WfpPend", TRUE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
    {
        WSACleanup();
        return;
    }
    ok_eq_int(KmtSendToDriver(IOCTL_WFPPEND_SETUP), ERROR_SUCCESS);

    ZeroMemory(&Server, sizeof(Server));
    Server.sin_family = AF_INET;
    Server.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Server.sin_port = htons(WFPPEND_SERVER_PORT);
    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(bind(Listener, (struct sockaddr *)&Server, sizeof(Server)) == 0, "bind failed: %d\n", WSAGetLastError());
    ok(listen(Listener, 4) == 0, "listen failed: %d\n", WSAGetLastError());

    /* FwpsPendClassify0 completed later with PERMIT: the connect waits for it, then succeeds */
    Result = TryConnect(Listener, WFPPEND_MODE_CLASSIFY_PERMIT, &Elapsed);
    ok_eq_int(Result, 0);
    ok(Elapsed >= 250, "connect returned after %lu ms, before the completion\n", Elapsed);
    CheckMode(WFPPEND_MODE_CLASSIFY_PERMIT);

    /* Completed later with BLOCK: the connect fails */
    Result = TryConnect(Listener, WFPPEND_MODE_CLASSIFY_BLOCK, &Elapsed);
    ok(Result != 0, "connect succeeded although the pended verdict was BLOCK\n");
    CheckMode(WFPPEND_MODE_CLASSIFY_BLOCK);

    /* FwpsPendOperation0 + FwpsCompleteOperation0: the engine reauthorizes, the callout permits */
    Result = TryConnect(Listener, WFPPEND_MODE_OPERATION_REAUTH, &Elapsed);
    ok_eq_int(Result, 0);
    CheckMode(WFPPEND_MODE_OPERATION_REAUTH);

    /* Inbound: the SYN is absorbed, the completion is applied when it is retransmitted */
    Result = TryConnect(Listener, WFPPEND_MODE_INBOUND_OPERATION, &Elapsed);
    ok_eq_int(Result, 0);
    CheckMode(WFPPEND_MODE_INBOUND_OPERATION);

    /* Bad handles are refused, not dereferenced */
    Result = TryConnect(Listener, WFPPEND_MODE_CANNOT_PEND, &Elapsed);
    ok_eq_int(Result, 0);
    CheckMode(WFPPEND_MODE_CANNOT_PEND);

    /* Never completed, and the socket is closed while the connect waits: the waiting connect
       is cancelled (the thread is not stuck until the callout completes), and a late completion
       of the stale context changes nothing */
    SetMode(WFPPEND_MODE_NEVER);
    Job.Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Thread = CreateThread(NULL, 0, ConnectThread, &Job, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (Thread != NULL)
    {
        ok_eq_int(WaitForSingleObject(Thread, 1000), WAIT_TIMEOUT);
        Stale = CheckMode(WFPPEND_MODE_NEVER);
        ok(Stale != 0, "no pended handle\n");
        closesocket(Job.Socket);
        ok_eq_int(WaitForSingleObject(Thread, 5000), WAIT_OBJECT_0);
        ok(Job.Result != 0, "connect succeeded although its socket was closed while it waited\n");
        CloseHandle(Thread);
        Length = 0;
        Error = KmtSendBufferToDriver(IOCTL_WFPPEND_LATE, &Stale, sizeof(Stale), &Length);
        ok_eq_int(Error, ERROR_SUCCESS);
    }
    else
    {
        closesocket(Job.Socket);
    }

    /* Never completed, and the callout is unregistered: the connect fails closed, and a late
       completion of the stale context changes nothing */
    SetMode(WFPPEND_MODE_NEVER);
    Job.Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Thread = CreateThread(NULL, 0, ConnectThread, &Job, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (Thread != NULL)
    {
        ok_eq_int(WaitForSingleObject(Thread, 1000), WAIT_TIMEOUT);
        Stale = CheckMode(WFPPEND_MODE_NEVER);
        ok(Stale != 0, "no pended handle\n");
        ok_eq_int(KmtSendToDriver(IOCTL_WFPPEND_UNREGISTER), ERROR_SUCCESS);
        ok_eq_int(WaitForSingleObject(Thread, 5000), WAIT_OBJECT_0);
        ok(Job.Result != 0, "connect succeeded although the pended context was never completed\n");
        CloseHandle(Thread);
        Length = 0;
        Error = KmtSendBufferToDriver(IOCTL_WFPPEND_LATE, &Stale, sizeof(Stale), &Length);
        ok_eq_int(Error, ERROR_SUCCESS);
    }
    closesocket(Job.Socket);

    /* With the callout gone the filter permits (FWPM_FILTER_FLAG_PERMIT_IF_CALLOUT_UNREGISTERED):
       nothing of the cancelled context was left behind */
    Result = TryConnect(Listener, WFPPEND_MODE_NONE, &Elapsed);
    ok_eq_int(Result, 0);

    closesocket(Listener);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPPEND_TEARDOWN), ERROR_SUCCESS);
    KmtCloseDriver();
    KmtUnloadDriver();
    WSACleanup();
}
