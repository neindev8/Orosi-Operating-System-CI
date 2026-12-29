/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WFP classification of whole IP packets, user-mode part
 * COPYRIGHT:   Copyright 2026 Ostap Brehin <osbre@protonmail.com>
 */

#include <kmt_test.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "wfp_ip.h"

START_TEST(WfpIp)
{
    SOCKET Server = INVALID_SOCKET, Client = INVALID_SOCKET;
    struct sockaddr_in Address;
    char Buffer[64];
    WSADATA WsaData;
    DWORD Error;
    int Received;

    Error = WSAStartup(MAKEWORD(2, 2), &WsaData);
    ok_eq_int(Error, 0);
    if (Error)
    {
        return;
    }

    Error = KmtLoadAndOpenDriver(L"WfpIp", TRUE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
    {
        WSACleanup();
        return;
    }

    Error = KmtSendToDriver(IOCTL_WFPIP_SETUP);
    ok_eq_int(Error, ERROR_SUCCESS);

    Server = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    Client = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Server != INVALID_SOCKET && Client != INVALID_SOCKET, "sockets %Iu %Iu\n", Server, Client);

    RtlZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_port = htons(WFPIP_SERVER_PORT);
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok(bind(Server, (struct sockaddr *)&Address, sizeof(Address)) == 0, "bind failed: %d\n", WSAGetLastError());

    Error = KmtSendToDriver(IOCTL_WFPIP_ARM);
    ok_eq_int(Error, ERROR_SUCCESS);

    /* one datagram over the loopback: the stack classifies it as a whole IP packet both ways */
    ok(sendto(Client,
              WFPIP_PAYLOAD,
              (int)strlen(WFPIP_PAYLOAD),
              0,
              (struct sockaddr *)&Address,
              sizeof(Address)) == (int)strlen(WFPIP_PAYLOAD),
       "sendto failed: %d\n", WSAGetLastError());

    Received = recv(Server, Buffer, sizeof(Buffer), 0);
    ok(Received == (int)strlen(WFPIP_PAYLOAD) && !memcmp(Buffer, WFPIP_PAYLOAD, Received),
       "recv returned %d, error %d\n", Received, WSAGetLastError());

    Error = KmtSendToDriver(IOCTL_WFPIP_EXCHANGED);
    ok_eq_int(Error, ERROR_SUCCESS);

    if (Client != INVALID_SOCKET)
    {
        closesocket(Client);
    }
    if (Server != INVALID_SOCKET)
    {
        closesocket(Server);
    }

    Error = KmtSendToDriver(IOCTL_WFPIP_TEARDOWN);
    ok_eq_int(Error, ERROR_SUCCESS);

    KmtCloseDriver();
    KmtUnloadDriver();
    WSACleanup();
}
