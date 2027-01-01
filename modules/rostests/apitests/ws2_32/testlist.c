
#define STANDALONE
#include <apitest.h>

extern void func_CloseUnread(void);
extern void func_SendBufferShrink(void);
extern void func_BufferedRecv(void);
extern void func_AsyncSelectOrder(void);
extern void func_BusyLoopback(void);
extern void func_CloseCompletion(void);
extern void func_GetAddrInfoEx(void);
extern void func_MulticastInterface(void);
extern void func_ReuseDelivery(void);
extern void func_accept_backlog(void);
extern void func_addresslistsort(void);
extern void func_afunix(void);
extern void func_bind(void);
extern void func_broadcast(void);
extern void func_cancel(void);
extern void func_close(void);
extern void func_connect_after_abort(void);
extern void func_connect_already(void);
extern void func_connect_any(void);
extern void func_connect_select(void);
extern void func_dualstack(void);
extern void func_dualstack_mapped(void);
extern void func_getaddrinfo(void);
extern void func_getaddrinfoex(void);
extern void func_gethostname(void);
extern void func_getnameinfo(void);
extern void func_getservbyname(void);
extern void func_getservbyport(void);
extern void func_ioctlsocket(void);
extern void func_nonblocking(void);
extern void func_nostartup(void);
extern void func_oob(void);
extern void func_open_osfhandle(void);
extern void func_pollable_event(void);
extern void func_loopback_pingpong(void);
extern void func_recv(void);
extern void func_select_edge(void);
extern void func_send(void);
extern void func_shutdown_linger(void);
extern void func_sockopt(void);
extern void func_sendto_neighbor(void);
extern void func_udp_connreset(void);
extern void func_udp_queue(void);
extern void func_udp_quic(void);
extern void func_WSAAsync(void);
extern void func_WSAIoctl(void);
extern void func_WSARecv(void);
extern void func_WSABufferArray(void);
extern void func_WSACleanupHeap(void);
extern void func_WSAStartup(void);
extern void func_WSCProviderInfo(void);

const struct test winetest_testlist[] =
{
    { "CloseUnread", func_CloseUnread },
    { "SendBufferShrink", func_SendBufferShrink },
    { "BufferedRecv", func_BufferedRecv },
    { "AsyncSelectOrder", func_AsyncSelectOrder },
    { "BusyLoopback", func_BusyLoopback },
    { "CloseCompletion", func_CloseCompletion },
    { "GetAddrInfoEx", func_GetAddrInfoEx },
    { "MulticastInterface", func_MulticastInterface },
    { "ReuseDelivery", func_ReuseDelivery },
    { "accept_backlog", func_accept_backlog },
    { "addresslistsort", func_addresslistsort },
    { "afunix", func_afunix },
    { "bind", func_bind },
    { "broadcast", func_broadcast },
    { "cancel", func_cancel },
    { "close", func_close },
    { "connect_after_abort", func_connect_after_abort },
    { "connect_already", func_connect_already },
    { "connect_any", func_connect_any },
    { "connect_select", func_connect_select },
    { "dualstack", func_dualstack },
    { "dualstack_mapped", func_dualstack_mapped },
    { "getaddrinfo", func_getaddrinfo },
    { "getaddrinfoex", func_getaddrinfoex },
    { "gethostname", func_gethostname },
    { "getnameinfo", func_getnameinfo },
    { "getservbyname", func_getservbyname },
    { "getservbyport", func_getservbyport },
    { "ioctlsocket", func_ioctlsocket },
    { "nonblocking", func_nonblocking },
    { "nostartup", func_nostartup },
    { "oob", func_oob },
    { "open_osfhandle", func_open_osfhandle },
    { "pollable_event", func_pollable_event },
    { "loopback_pingpong", func_loopback_pingpong },
    { "recv", func_recv },
    { "select_edge", func_select_edge },
    { "send", func_send },
    { "shutdown_linger", func_shutdown_linger },
    { "sockopt", func_sockopt },
    { "sendto_neighbor", func_sendto_neighbor },
    { "udp_connreset", func_udp_connreset },
    { "udp_queue", func_udp_queue },
    { "udp_quic", func_udp_quic },
    { "WSAAsync", func_WSAAsync },
    { "WSAIoctl", func_WSAIoctl },
    { "WSARecv", func_WSARecv },
    { "WSABufferArray", func_WSABufferArray },
    { "WSACleanupHeap", func_WSACleanupHeap },
    { "WSAStartup", func_WSAStartup },
    { "WSCProviderInfo", func_WSCProviderInfo },
    { 0, 0 }
};

