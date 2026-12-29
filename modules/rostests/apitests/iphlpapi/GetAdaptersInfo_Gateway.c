/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     GetAdaptersInfo reports the gateway the routing table has
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

static PIP_ADAPTER_INFO
GetAdapters(_Out_ PULONG Size)
{
    PIP_ADAPTER_INFO Info;
    ULONG Error;

    *Size = 0;
    Error = GetAdaptersInfo(NULL, Size);
    if (Error != ERROR_BUFFER_OVERFLOW)
    {
        skip("GetAdaptersInfo sizing returned %lu, expected ERROR_BUFFER_OVERFLOW\n", Error);
        return NULL;
    }

    Info = HeapAlloc(GetProcessHeap(), 0, *Size);
    if (Info == NULL)
        return NULL;

    Error = GetAdaptersInfo(Info, Size);
    if (Error != NO_ERROR)
    {
        skip("GetAdaptersInfo returned %lu\n", Error);
        HeapFree(GetProcessHeap(), 0, Info);
        return NULL;
    }

    return Info;
}

START_TEST(GetAdaptersInfo_Gateway)
{
    PMIB_IPFORWARDTABLE Routes = NULL;
    PIP_ADAPTER_INFO Info, Adapter;
    ULONG Size = 0, i, Checked = 0;
    DWORD Error;

    Error = GetIpForwardTable(NULL, &Size, FALSE);
    if (Error != ERROR_INSUFFICIENT_BUFFER)
    {
        skip("GetIpForwardTable sizing returned %lu\n", Error);
        return;
    }

    Routes = HeapAlloc(GetProcessHeap(), 0, Size);
    if (Routes == NULL)
        return;

    Error = GetIpForwardTable(Routes, &Size, FALSE);
    if (Error != NO_ERROR)
    {
        skip("GetIpForwardTable returned %lu\n", Error);
        HeapFree(GetProcessHeap(), 0, Routes);
        return;
    }

    Info = GetAdapters(&Size);
    if (Info == NULL)
    {
        HeapFree(GetProcessHeap(), 0, Routes);
        return;
    }

    /* Whatever the routing table says is the next hop for a default route on
       an interface, GetAdaptersInfo has to report as that adapter's gateway.
       The two are read from different places, and a caller that reads only
       GetAdaptersInfo - ipconfig, netsh and every app that asks for the
       gateway - sees nothing at all when they disagree. */
    for (i = 0; i < Routes->dwNumEntries; i++)
    {
        PMIB_IPFORWARDROW Route = &Routes->table[i];
        IN_ADDR Hop;

        if (Route->dwForwardDest != 0 || Route->dwForwardMask != 0)
            continue;
        if (Route->dwForwardNextHop == 0)
            continue;

        Hop.s_addr = Route->dwForwardNextHop;
        trace("default route on interface %lu via %s\n",
              Route->dwForwardIfIndex, inet_ntoa(Hop));

        for (Adapter = Info; Adapter != NULL; Adapter = Adapter->Next)
        {
            if (Adapter->Index != Route->dwForwardIfIndex)
                continue;

            Checked++;
            ok(Adapter->GatewayList.IpAddress.String[0] != ANSI_NULL &&
               strcmp(Adapter->GatewayList.IpAddress.String, "0.0.0.0") != 0,
               "interface %lu has a default route via %s, but GetAdaptersInfo "
               "reports its gateway as \"%s\"\n",
               Route->dwForwardIfIndex, inet_ntoa(Hop),
               Adapter->GatewayList.IpAddress.String);

            if (Adapter->GatewayList.IpAddress.String[0] != ANSI_NULL)
                ok(strcmp(Adapter->GatewayList.IpAddress.String, inet_ntoa(Hop)) == 0,
                   "interface %lu: gateway is \"%s\", the routing table says %s\n",
                   Route->dwForwardIfIndex, Adapter->GatewayList.IpAddress.String,
                   inet_ntoa(Hop));
            break;
        }

        if (Adapter == NULL)
            ok(0, "interface %lu has a default route but GetAdaptersInfo does "
                  "not list that interface at all\n", Route->dwForwardIfIndex);
    }

    if (Checked == 0)
        skip("no interface has a default route, nothing to compare\n");

    HeapFree(GetProcessHeap(), 0, Info);
    HeapFree(GetProcessHeap(), 0, Routes);
}
