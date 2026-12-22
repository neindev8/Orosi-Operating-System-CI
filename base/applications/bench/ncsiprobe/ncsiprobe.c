/*
 * PROJECT:     Orosi bench tools
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Dump what the connectivity APIs report: NLM, wininet, adapters, routes
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#define COBJMACROS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <wininet.h>
#include <initguid.h>
#include <netlistmgr.h>
#include <stdio.h>

static void
Address(const SOCKADDR *Sa, WCHAR *Text, DWORD Chars)
{
    DWORD n = Chars;

    Text[0] = L'\0';
    if (Sa)
        WSAAddressToStringW((SOCKADDR *)Sa, Sa->sa_family == AF_INET6 ? sizeof(SOCKADDR_IN6) : sizeof(SOCKADDR_IN), NULL, Text, &n);
}

static void
DumpNlm(void)
{
    INetworkListManager *Mgr;
    VARIANT_BOOL Flag;
    NLM_CONNECTIVITY Conn;
    IEnumNetworks *Enum;
    INetwork *Net;
    HRESULT hr;

    hr = CoCreateInstance(&CLSID_NetworkListManager, NULL, CLSCTX_ALL, &IID_INetworkListManager, (void **)&Mgr);
    wprintf(L"NLM create: 0x%08lx\n", (ULONG)hr);
    if (FAILED(hr))
        return;
    Flag = 0;
    hr = INetworkListManager_get_IsConnectedToInternet(Mgr, &Flag);
    wprintf(L"NLM IsConnectedToInternet: hr=0x%08lx value=%d\n", (ULONG)hr, (int)Flag);
    Flag = 0;
    hr = INetworkListManager_get_IsConnected(Mgr, &Flag);
    wprintf(L"NLM IsConnected: hr=0x%08lx value=%d\n", (ULONG)hr, (int)Flag);
    Conn = 0;
    hr = INetworkListManager_GetConnectivity(Mgr, &Conn);
    wprintf(L"NLM GetConnectivity: hr=0x%08lx value=0x%lx\n", (ULONG)hr, (ULONG)Conn);
    hr = INetworkListManager_GetNetworks(Mgr, NLM_ENUM_NETWORK_ALL, &Enum);
    wprintf(L"NLM GetNetworks: hr=0x%08lx\n", (ULONG)hr);
    if (SUCCEEDED(hr))
    {
        ULONG got;
        while (IEnumNetworks_Next(Enum, 1, &Net, &got) == S_OK && got)
        {
            BSTR Name = NULL;
            NLM_NETWORK_CATEGORY Cat = 0;

            INetwork_GetName(Net, &Name);
            INetwork_GetCategory(Net, &Cat);
            Conn = 0;
            INetwork_GetConnectivity(Net, &Conn);
            wprintf(L"  network '%s' category=%d connectivity=0x%lx\n", Name ? Name : L"?", (int)Cat, (ULONG)Conn);
            SysFreeString(Name);
            INetwork_Release(Net);
        }
        IEnumNetworks_Release(Enum);
    }
    INetworkListManager_Release(Mgr);
}

static void
DumpAdapters(void)
{
    ULONG Size = 16384, Err;
    IP_ADAPTER_ADDRESSES *Buf, *Aa;
    ULONG Flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;

    Buf = malloc(Size);
    Err = GetAdaptersAddresses(AF_UNSPEC, Flags, NULL, Buf, &Size);
    if (Err == ERROR_BUFFER_OVERFLOW)
    {
        free(Buf);
        Buf = malloc(Size);
        Err = GetAdaptersAddresses(AF_UNSPEC, Flags, NULL, Buf, &Size);
    }
    wprintf(L"GetAdaptersAddresses: %lu\n", Err);
    if (Err != ERROR_SUCCESS)
    {
        free(Buf);
        return;
    }
    for (Aa = Buf; Aa; Aa = Aa->Next)
    {
        IP_ADAPTER_UNICAST_ADDRESS *U;
        IP_ADAPTER_GATEWAY_ADDRESS *G;
        NET_LUID Luid;
        GUID Guid;
        DWORD r1, r2;
        WCHAR Text[128];

        r1 = ConvertInterfaceIndexToLuid(Aa->IfIndex, &Luid);
        r2 = r1 ? r1 : ConvertInterfaceLuidToGuid(&Luid, &Guid);
        wprintf(L"adapter if=%lu type=%lu oper=%d name='%s' luid2guid=%lu\n", Aa->IfIndex, Aa->IfType,
                (int)Aa->OperStatus, Aa->FriendlyName ? Aa->FriendlyName : L"(null)", r2);
        for (U = Aa->FirstUnicastAddress; U; U = U->Next)
        {
            Address(U->Address.lpSockaddr, Text, 128);
            wprintf(L"    addr %s\n", Text);
        }
        for (G = Aa->FirstGatewayAddress; G; G = G->Next)
        {
            Address(G->Address.lpSockaddr, Text, 128);
            wprintf(L"    gateway %s\n", Text);
        }
    }
    free(Buf);
}

static void
DumpRoutes(void)
{
    MIB_IPFORWARD_TABLE2 *T;
    ULONG i;
    WCHAR Dest[64], Hop[64];

    if (GetIpForwardTable2(AF_UNSPEC, &T) != NO_ERROR)
    {
        wprintf(L"GetIpForwardTable2 failed\n");
        return;
    }
    for (i = 0; i < T->NumEntries; i++)
    {
        MIB_IPFORWARD_ROW2 *R = &T->Table[i];
        DWORD n = 64;

        Dest[0] = Hop[0] = 0;
        if (R->DestinationPrefix.Prefix.si_family == AF_INET)
        {
            n = 64;
            WSAAddressToStringW((SOCKADDR *)&R->DestinationPrefix.Prefix.Ipv4, sizeof(SOCKADDR_IN), NULL, Dest, &n);
            n = 64;
            WSAAddressToStringW((SOCKADDR *)&R->NextHop.Ipv4, sizeof(SOCKADDR_IN), NULL, Hop, &n);
        }
        wprintf(L"route if=%lu fam=%d dest=%s/%u next=%s metric=%lu\n", R->InterfaceIndex,
                (int)R->DestinationPrefix.Prefix.si_family, Dest, R->DestinationPrefix.PrefixLength, Hop, R->Metric);
    }
    FreeMibTable(T);
}

int wmain(void)
{
    WSADATA Wsa;
    DWORD State = 0;
    BOOL Ok;

    WSAStartup(MAKEWORD(2, 2), &Wsa);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);

    Ok = InternetGetConnectedState(&State, 0);
    wprintf(L"InternetGetConnectedState: %d flags=0x%lx lasterr=%lu\n", (int)Ok, State, GetLastError());
    DumpNlm();
    DumpAdapters();
    DumpRoutes();
    return 0;
}
