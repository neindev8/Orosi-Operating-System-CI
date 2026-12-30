/*
 * PROJECT:     LiberNT user-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     What a connectionless endpoint's classification state costs over time
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "wfp_life.h"

static
VOID
SendTo(
    _In_ SOCKET Sender,
    _In_ ULONG Address,
    _In_ ULONG Count,
    _In_ ULONG GapMs)
{
    struct sockaddr_in Remote;
    ULONG Index;

    ZeroMemory(&Remote, sizeof(Remote));
    Remote.sin_family = AF_INET;
    Remote.sin_port = htons(WFPLIFE_PORT);
    Remote.sin_addr.s_addr = htonl(Address);

    for (Index = 0; Index < Count; Index++)
    {
        (VOID)sendto(Sender, "life", 4, 0, (struct sockaddr *)&Remote, sizeof(Remote));
        if (GapMs != 0)
        {
            Sleep(GapMs);
        }
    }
}

static
VOID
FreshSender(
    _Inout_ SOCKET *Sender)
{
    BOOL Broadcast = TRUE;

    if (*Sender != INVALID_SOCKET)
    {
        closesocket(*Sender);
    }
    /* Closing an endpoint takes its states away and tells the callouts so. That happens on the
       stack's own thread, so the phase that follows waits for it to be over before it arms its
       tally, or it would count the end of the phase before it. */
    Sleep(WFPLIFE_SETTLE_MS);
    *Sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(*Sender != INVALID_SOCKET, "sender %Iu\n", *Sender);
    (VOID)setsockopt(*Sender, SOL_SOCKET, SO_BROADCAST, (const char *)&Broadcast,
                     sizeof(Broadcast));
}

START_TEST(WfpLife)
{
    WSADATA WsaData;
    SOCKET Receiver;
    SOCKET Sender = INVALID_SOCKET;
    struct sockaddr_in Local;

    ok_eq_int(WSAStartup(MAKEWORD(2, 2), &WsaData), 0);

    KmtLoadDriver(L"wfplife", FALSE);
    KmtOpenDriver();
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_SETUP), ERROR_SUCCESS);

    Receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Receiver != INVALID_SOCKET, "receiver %Iu\n", Receiver);
    FreshSender(&Sender);

    ZeroMemory(&Local, sizeof(Local));
    Local.sin_family = AF_INET;
    Local.sin_port = htons(WFPLIFE_PORT);
    Local.sin_addr.s_addr = htonl(0x7f000001);
    ok_eq_int(bind(Receiver, (struct sockaddr *)&Local, sizeof(Local)), 0);

    /* A burst: one endpoint, one peer, datagrams close together. What the stack classifies here
       says whether an authorisation is taken once and kept, or taken for every datagram. */
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_ARM), ERROR_SUCCESS);
    SendTo(Sender, 0x7f000001, WFPLIFE_BURST, 200);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_BURST), ERROR_SUCCESS);

    /* Silences the state is measured to survive: ten, thirty and sixty seconds, with a send either
       side of each. One authorisation covers the lot. */
    FreshSender(&Sender);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_ARM), ERROR_SUCCESS);
    SendTo(Sender, 0x7f000001, 1, 0);
    Sleep(WFPLIFE_SHORT_1_MS);
    SendTo(Sender, 0x7f000001, 1, 0);
    Sleep(WFPLIFE_SHORT_2_MS);
    SendTo(Sender, 0x7f000001, 1, 0);
    Sleep(WFPLIFE_SHORT_3_MS);
    SendTo(Sender, 0x7f000001, 1, 0);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_SHORT_IDLES), ERROR_SUCCESS);

    /* Nothing at all is sent during this silence, so whatever happens to the state happens on the
       stack's own account. */
    Sleep(WFPLIFE_LONG_MS);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_SWEEP), ERROR_SUCCESS);

    /* The send after that silence, on the same endpoint and peer and without resetting the tally:
       it is authorised again, which makes two. */
    SendTo(Sender, 0x7f000001, 1, 0);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_LONG_IDLE), ERROR_SUCCESS);

    /* The same two silences for a group, where the state is measured to end sooner. */
    FreshSender(&Sender);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_ARM), ERROR_SUCCESS);
    SendTo(Sender, 0xefff0001, 1, 0);
    Sleep(WFPLIFE_SHORT_1_MS);
    SendTo(Sender, 0xefff0001, 1, 0);
    Sleep(WFPLIFE_MCAST_KEEP_MS);
    SendTo(Sender, 0xefff0001, 1, 0);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_MCAST_SHORT), ERROR_SUCCESS);

    Sleep(WFPLIFE_MCAST_MS);
    SendTo(Sender, 0xefff0001, 1, 0);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_MCAST_LONG), ERROR_SUCCESS);

    /* A callout asking for an hour at the authorisation, over a silence that otherwise ends the
       state. A fresh endpoint, so the authorisation this phase counts is its own. */
    FreshSender(&Sender);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_ARM_LONG), ERROR_SUCCESS);
    SendTo(Sender, 0x7f000001, 1, 0);
    Sleep(WFPLIFE_LONG_MS);
    SendTo(Sender, 0x7f000001, 1, 0);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_OPTION_LONG), ERROR_SUCCESS);

    /* A callout asking for ten seconds, over a silence long enough for a sweep to act on it: the
       state is measured to go early, and the send after it to be authorised again. */
    FreshSender(&Sender);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_ARM_SHORT), ERROR_SUCCESS);
    SendTo(Sender, 0x7f000001, 1, 0);
    Sleep(WFPLIFE_SWEEP_MS);
    SendTo(Sender, 0x7f000001, 1, 0);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_OPTION_SHORT), ERROR_SUCCESS);

    /* Two groups and the broadcast address from one endpoint. Windows authorises these once for the
       endpoint rather than once for each destination; this stack takes one each, which is a
       divergence of its own and is only reported here. */
    FreshSender(&Sender);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_ARM), ERROR_SUCCESS);
    SendTo(Sender, 0xefff0001, 2, 100);
    SendTo(Sender, 0xefff0002, 2, 100);
    SendTo(Sender, 0xffffffff, 2, 100);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_GROUPS), ERROR_SUCCESS);

    /* The endpoints go first: a callout cannot be unregistered while a state still holds a context
       of its own, and closing an endpoint is what takes its states away. */
    closesocket(Sender);
    closesocket(Receiver);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPLIFE_TEARDOWN), ERROR_SUCCESS);
    KmtCloseDriver();
    KmtUnloadDriver();
    WSACleanup();
}
