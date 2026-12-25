/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test for the order of the WSAAsyncSelect messages of a new connection
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "ws2_32.h"

#define WM_SOCKET (WM_USER + 1)
#define ROUNDS 20

static void Test_Connect(HWND hwnd, SOCKET Listener, const struct sockaddr_in *Address, LONG Events, int Expected, ULONG Round)
{
    WORD Seen[4] = { 0 };
    int Count = 0, Error;
    DWORD Start = GetTickCount();
    SOCKET Client, Server;
    MSG msg;

    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Client != INVALID_SOCKET, "round %lu: socket failed, error %d\n", Round, WSAGetLastError());
    ok_int(WSAAsyncSelect(Client, hwnd, WM_SOCKET, Events), 0);
    Error = connect(Client, (const struct sockaddr *)Address, sizeof(*Address)) ? WSAGetLastError() : 0;
    ok(Error == 0 || Error == WSAEWOULDBLOCK, "round %lu: connect error %d\n", Round, Error);
    Server = accept(Listener, NULL, NULL);
    ok(Server != INVALID_SOCKET, "round %lu: accept failed, error %d\n", Round, WSAGetLastError());

    /* Wait for the expected messages and 50 ms more */
    while (GetTickCount() - Start < (Count < Expected ? 3000 : 50))
    {
        if (!PeekMessageW(&msg, hwnd, WM_SOCKET, WM_SOCKET, PM_REMOVE))
        {
            Sleep(1);
            continue;
        }
        ok(msg.wParam == Client, "round %lu: wrong socket\n", Round);
        ok(WSAGETSELECTERROR(msg.lParam) == 0, "round %lu: event %x error %d\n",
           Round, WSAGETSELECTEVENT(msg.lParam), WSAGETSELECTERROR(msg.lParam));
        if (Count < (int)_countof(Seen))
            Seen[Count] = WSAGETSELECTEVENT(msg.lParam);
        Count++;
        Start = GetTickCount();
    }

    ok(Count == Expected, "round %lu events %lx: %d messages, expected %d\n", Round, Events, Count, Expected);
    if (Events & FD_CONNECT)
        ok(Seen[0] == FD_CONNECT && Seen[1] == FD_WRITE, "round %lu: events %x, %x\n", Round, Seen[0], Seen[1]);
    else
        ok(Seen[0] == FD_WRITE, "round %lu: event %x\n", Round, Seen[0]);

    /* The client first, and no message of this round may reach the next one: the handle can be the same */
    closesocket(Client);
    closesocket(Server);
    while (PeekMessageW(&msg, hwnd, WM_SOCKET, WM_SOCKET, PM_REMOVE));
}

/* Nobody listens at Address: one FD_CONNECT with the error, and nothing else */
static void Test_Refused(HWND hwnd, const struct sockaddr_in *Address)
{
    int Count = 0, Error, Length = sizeof(Error);
    DWORD Start = GetTickCount();
    SOCKET Client;
    MSG msg;

    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Client != INVALID_SOCKET, "socket failed, error %d\n", WSAGetLastError());
    ok_int(WSAAsyncSelect(Client, hwnd, WM_SOCKET, FD_CONNECT | FD_WRITE | FD_READ | FD_CLOSE), 0);
    ok_int(connect(Client, (const struct sockaddr *)Address, sizeof(*Address)), SOCKET_ERROR);
    ok_int(WSAGetLastError(), WSAEWOULDBLOCK);

    /* Windows tries again for two seconds */
    while (GetTickCount() - Start < (Count ? 200 : 10000))
    {
        if (!PeekMessageW(&msg, hwnd, WM_SOCKET, WM_SOCKET, PM_REMOVE))
        {
            Sleep(5);
            continue;
        }
        ok(WSAGETSELECTEVENT(msg.lParam) == FD_CONNECT, "event %x\n", WSAGETSELECTEVENT(msg.lParam));
        ok(WSAGETSELECTERROR(msg.lParam) == WSAECONNREFUSED, "error %d\n", WSAGETSELECTERROR(msg.lParam));
        Count++;
        Start = GetTickCount();
    }
    ok_int(Count, 1);
    Error = 0;
    ok_int(getsockopt(Client, SOL_SOCKET, SO_ERROR, (char *)&Error, &Length), 0);
    ok_int(Error, WSAECONNREFUSED);
    closesocket(Client);
}

/* The other side closes the connection normally or aborts it */
static void Test_Closed(HWND hwnd, SOCKET Listener, const struct sockaddr_in *Address, BOOL Abort)
{
    struct linger Linger = { 1, 0 };
    int Count = 0, Expected = Abort ? WSAECONNABORTED : 0;
    DWORD Start;
    SOCKET Client, Server;
    MSG msg;

    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok_int(connect(Client, (const struct sockaddr *)Address, sizeof(*Address)), 0);
    Server = accept(Listener, NULL, NULL);
    ok(Server != INVALID_SOCKET, "accept failed, error %d\n", WSAGetLastError());
    ok_int(WSAAsyncSelect(Client, hwnd, WM_SOCKET, FD_READ | FD_CLOSE), 0);
    if (Abort)
        ok_int(setsockopt(Server, SOL_SOCKET, SO_LINGER, (const char *)&Linger, sizeof(Linger)), 0);
    closesocket(Server);

    Start = GetTickCount();
    while (GetTickCount() - Start < (Count ? 100 : 3000))
    {
        if (!PeekMessageW(&msg, hwnd, WM_SOCKET, WM_SOCKET, PM_REMOVE))
        {
            Sleep(1);
            continue;
        }
        ok(WSAGETSELECTEVENT(msg.lParam) == FD_CLOSE, "abort %d: event %x\n", Abort, WSAGETSELECTEVENT(msg.lParam));
        ok(WSAGETSELECTERROR(msg.lParam) == Expected, "abort %d: error %d\n", Abort, WSAGETSELECTERROR(msg.lParam));
        Count++;
        Start = GetTickCount();
    }
    ok_int(Count, 1);
    closesocket(Client);
}

START_TEST(AsyncSelectOrder)
{
    WSADATA WsaData;
    SOCKET Listener;
    struct sockaddr_in Address = { 0 };
    int Length = sizeof(Address);
    HWND hwnd;
    ULONG i;

    ok_int(WSAStartup(MAKEWORD(2, 2), &WsaData), 0);
    hwnd = CreateWindowExW(0, L"Static", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    ok(hwnd != NULL, "no window\n");

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok_int(bind(Listener, (struct sockaddr *)&Address, sizeof(Address)), 0);
    ok_int(getsockname(Listener, (struct sockaddr *)&Address, &Length), 0);
    ok_int(listen(Listener, 5), 0);

    for (i = 0; i < ROUNDS; i++)
    {
        Test_Connect(hwnd, Listener, &Address, FD_CONNECT | FD_WRITE | FD_READ | FD_CLOSE, 2, i);
        Test_Connect(hwnd, Listener, &Address, FD_WRITE | FD_READ | FD_CLOSE, 1, i);
    }

    Test_Closed(hwnd, Listener, &Address, FALSE);
    Test_Closed(hwnd, Listener, &Address, TRUE);

    closesocket(Listener);
    Test_Refused(hwnd, &Address);

    DestroyWindow(hwnd);
    WSACleanup();
}
