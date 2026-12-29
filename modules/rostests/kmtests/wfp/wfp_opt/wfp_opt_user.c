/*
 * PROJECT:     LiberNT user-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Classify options and the packet list security information
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "wfp_opt.h"

START_TEST(WfpOpt)
{
    WSADATA WsaData;
    SOCKET Server;
    SOCKET Client;
    SOCKET Listener;
    SOCKET Accepted;
    struct sockaddr_in Address;
    CHAR Buffer[16];
    int Received;
    int Error;

    ok_eq_int(WSAStartup(MAKEWORD(2, 2), &WsaData), 0);

    KmtLoadDriver(L"wfpopt", FALSE);
    KmtOpenDriver();
    ok_eq_int(KmtSendToDriver(IOCTL_WFPOPT_SETUP), ERROR_SUCCESS);

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_port = htons(WFPOPT_PORT);
    Address.sin_addr.s_addr = htonl(0x7f000001);

    /* a datagram, which reaches the datagram layer with a net buffer list to ask about */
    Server = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    Client = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Server != INVALID_SOCKET && Client != INVALID_SOCKET, "sockets %Iu %Iu\n", Server, Client);
    ok(bind(Server, (struct sockaddr *)&Address, sizeof(Address)) == 0,
       "bind failed: %d\n", WSAGetLastError());

    ok_eq_int(KmtSendToDriver(IOCTL_WFPOPT_ARM), ERROR_SUCCESS);
    ok(sendto(Client, "OPTS0001", 8, 0, (struct sockaddr *)&Address, sizeof(Address)) == 8,
       "sendto failed: %d\n", WSAGetLastError());
    Received = recv(Server, Buffer, sizeof(Buffer), 0);
    ok_eq_int(Received, 8);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPOPT_DATAGRAM), ERROR_SUCCESS);
    closesocket(Client);
    closesocket(Server);

    /* a connect, which reaches the two layers that have no packet to ask about */
    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Address.sin_port = htons(WFPOPT_PORT + 1);
    ok(Listener != INVALID_SOCKET, "listener %Iu\n", Listener);
    ok(bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) == 0,
       "bind failed: %d\n", WSAGetLastError());
    ok(listen(Listener, 4) == 0, "listen failed: %d\n", WSAGetLastError());
    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Error = connect(Client, (struct sockaddr *)&Address, sizeof(Address));
    ok(Error == 0, "connect returned %d, error %d\n", Error, WSAGetLastError());
    Accepted = accept(Listener, NULL, NULL);
    ok(Accepted != INVALID_SOCKET, "accept failed: %d\n", WSAGetLastError());
    ok(send(Client, "OPTS0002", 8, 0) == 8, "send failed: %d\n", WSAGetLastError());
    ok_eq_int(KmtSendToDriver(IOCTL_WFPOPT_CONNECT), ERROR_SUCCESS);
    if (Accepted != INVALID_SOCKET)
    {
        closesocket(Accepted);
    }
    closesocket(Client);
    closesocket(Listener);

    ok_eq_int(KmtSendToDriver(IOCTL_WFPOPT_TEARDOWN), ERROR_SUCCESS);
    KmtCloseDriver();
    KmtUnloadDriver();
    WSACleanup();
}
