
#define STANDALONE
#include <apitest.h>

extern void func_GetAdaptersInfo_Gateway(void);
extern void func_GetExtendedTcpTable(void);
extern void func_GetExtendedUdpTable(void);
extern void func_GetIfEntry(void);
extern void func_GetInterfaceName(void);
extern void func_GetIpNetEntry2(void);
extern void func_GetNetworkParams(void);
extern void func_GetOwnerModuleFromTcpEntry(void);
extern void func_GetOwnerModuleFromUdpEntry(void);
extern void func_icmp(void);
extern void func_icmp_echo(void);
extern void func_InitializeIpInterfaceEntry(void);
extern void func_IpNetEntry(void);
extern void func_IpReleaseRenew(void);
extern void func_loopback_alias(void);
extern void func_NetioTables(void);
extern void func_NotifyIpInterfaceChange(void);
extern void func_NotifyRouteChange(void);
extern void func_SendARP(void);
extern void func_UnicastIpAddressChange(void);
extern void func_UnicastIpAddressTimeChange(void);

const struct test winetest_testlist[] =
{
    { "GetAdaptersInfo_Gateway",    func_GetAdaptersInfo_Gateway },
    { "GetExtendedTcpTable",        func_GetExtendedTcpTable },
    { "GetExtendedUdpTable",        func_GetExtendedUdpTable },
    { "GetIfEntry",                 func_GetIfEntry },
    { "GetInterfaceName",           func_GetInterfaceName },
    { "GetIpNetEntry2",             func_GetIpNetEntry2 },
    { "GetNetworkParams",           func_GetNetworkParams },
    { "GetOwnerModuleFromTcpEntry", func_GetOwnerModuleFromTcpEntry },
    { "GetOwnerModuleFromUdpEntry", func_GetOwnerModuleFromUdpEntry },
    { "icmp",                       func_icmp },
    { "icmp_echo",                  func_icmp_echo },
    { "InitializeIpInterfaceEntry", func_InitializeIpInterfaceEntry },
    { "IpNetEntry",                 func_IpNetEntry },
    { "IpReleaseRenew",             func_IpReleaseRenew },
    { "loopback_alias",             func_loopback_alias },
    { "NetioTables",                func_NetioTables },
    { "NotifyIpInterfaceChange",    func_NotifyIpInterfaceChange },
    { "NotifyRouteChange",          func_NotifyRouteChange },
    { "SendARP",                    func_SendARP },
    { "UnicastIpAddressChange",     func_UnicastIpAddressChange },
    { "UnicastIpAddressTimeChange", func_UnicastIpAddressTimeChange },

    { 0, 0 }
};
