/*
 * PROJECT:     ReactOS netstat utility
 * LICENSE:     GPL - See COPYING in the top level directory
 * PURPOSE:     display IP stack statistics
 * COPYRIGHT:   Copyright 2005 Ged Murphy <gedmurphy@gmail.com>
 */
/*
 * TODO:
 * implement -b, -t, -v
 * clean up GetIpHostName
 */

#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include <windef.h>
#include <winbase.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <netiodef.h> /* brings mstcpip.h, which declares RtlIpv6AddressToStringA; ip2string.h would clash */
#include <strsafe.h>

#include <conutils.h>

#include "netstat.h"
#include "resource.h"

enum ProtoType {IP, TCP, UDP, ICMP, TCPV6, UDPV6, NOPROTO} Protocol;
DWORD Interval; /* time to pause between printing output */

/* TCP endpoint states */
PCWSTR TcpState[] = {
    L"???",
    L"CLOSED",
    L"LISTENING",
    L"SYN_SENT",
    L"SYN_RCVD",
    L"ESTABLISHED",
    L"FIN_WAIT1",
    L"FIN_WAIT2",
    L"CLOSE_WAIT",
    L"CLOSING",
    L"LAST_ACK",
    L"TIME_WAIT",
    L"DELETE_TCB",
    L"BOUND"        /* TCP_STATE_BOUND */
};

/*
 * format message string and display output
 */
VOID DoFormatMessage(DWORD ErrorCode)
{
    if (ErrorCode == ERROR_SUCCESS)
        return;

    ConMsgPuts(StdErr, FORMAT_MESSAGE_FROM_SYSTEM,
               NULL, ErrorCode, LANG_USER_DEFAULT);
}

VOID DisplayTableHeader(VOID)
{
    ConResPuts(StdOut, IDS_ACTIVE_CONNECT);
    ConResPuts(StdOut, IDS_DISPLAY_THEADER);
    if (bDoShowProcessId)
        ConResPuts(StdOut, IDS_DISPLAY_PROCESS);
    else
        ConPuts(StdOut, L"\n");
}

/*
 * Parse command line parameters and set any options
 */
BOOL ParseCmdline(int argc, wchar_t* argv[])
{
    LPWSTR Proto;
    WCHAR c;
    INT i;

    if ((argc == 1) || (iswdigit(*argv[1])))
        bNoOptions = TRUE;

    /* Parse command line for options we have been given. */
    for (i = 1; i < argc; i++)
    {
        if ((argc > 1) && (argv[i][0] == L'-' || argv[i][0] == L'/'))
        {
            while ((c = *++argv[i]) != L'\0')
            {
                switch (towlower(c))
                {
                    case L'a':
                        bDoShowAllCons = TRUE;
                        break;
                    case L'b':
                        // UNIMPLEMENTED.
                        ConPuts(StdErr, L"'b' option is FIXME (Accepted option though unimplemented feature).\n");
                        bDoShowProcName = TRUE;
                        break;
                    case L'e':
                        bDoShowEthStats = TRUE;
                        break;
                    case L'n':
                        bDoShowNumbers = TRUE;
                        break;
                    case L'o':
                        bDoShowProcessId = TRUE;
                        break;
                    case L'q':
                        /* All connections and listeners, and the bound TCP ports */
                        bDoShowAllCons = TRUE;
                        bDoShowBound = TRUE;
                        break;
                    case L'p':
                        bDoShowProtoCons = TRUE;
                        if (i+1 >= argc)
                        {
                            Protocol = NOPROTO;
                            break;
                        }

                        Proto = argv[i+1];
                        if (!_wcsicmp(L"IP", Proto))
                            Protocol = IP;
                        else if (!_wcsicmp(L"ICMP", Proto))
                            Protocol = ICMP;
                        else if (!_wcsicmp(L"TCP", Proto))
                            Protocol = TCP;
                        else if (!_wcsicmp(L"UDP", Proto))
                            Protocol = UDP;
                        else if (!_wcsicmp(L"TCPv6", Proto))
                            Protocol = TCPV6;
                        else if (!_wcsicmp(L"UDPv6", Proto))
                            Protocol = UDPV6;
                        else
                            goto StopParsingAndShowUsageHelp;
                        break;
                    case L'r':
                        bDoShowRouteTable = TRUE;
                        break;
                    case L's':
                        bDoShowProtoStats = TRUE;
                        break;
                    case L't':
                        // UNIMPLEMENTED.
                        ConPuts(StdErr, L"'t' option is FIXME (Accepted option though unimplemented feature).\n");
                        break;
                    case L'v':
                        // UNIMPLEMENTED.
                        ConPuts(StdErr, L"'v' option is FIXME (Accepted option though unimplemented feature).\n");
                        bDoDispSeqComp = TRUE;
                        break;
                    default:
StopParsingAndShowUsageHelp:
                        ConResPuts(StdErr, IDS_USAGE);
                        return FALSE;
                }
            }
        }
        else if (iswdigit(*argv[i]) != 0)
        {
            if (swscanf(argv[i], L"%lu", &Interval) != EOF)
                bLoopOutput = TRUE;
            else
                return FALSE;
        }
    }

    return TRUE;
}

/*
 * Print the routing table with route.exe from the system directory, never
 * through a command interpreter or a search of the current directory.
 */
static BOOL ShowRouteTable(VOID)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 16];
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    UINT Length;

    Length = GetSystemDirectoryW(Path, ARRAYSIZE(Path));
    if (Length == 0 || Length >= ARRAYSIZE(Path))
        return FALSE;
    if (FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\route.exe")) ||
        FAILED(StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" print", Path)))
        return FALSE;

    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    if (!CreateProcessW(Path, CommandLine, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        return FALSE;

    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

/* netstat -s: the statistics of every protocol, as -s -p without a protocol shows them too */
static VOID ShowAllProtoStatistics(VOID)
{
    ShowIpStatistics();
    ShowIcmpStatistics();
    ShowIcmp6Statistics();
    ShowTcpStatistics();
    ShowTcp6Statistics();
    ShowUdpStatistics();
}

BOOL DisplayOutput(VOID)
{
    if (bNoOptions)
    {
        DisplayTableHeader();
        return ShowTcpTable() && ShowTcp6Table();
    }

    if (bDoShowRouteTable)
    {
        if (!ShowRouteTable())
        {
            ConResPuts(StdErr, IDS_ERROR_ROUTE);
            return FALSE;
        }
        return TRUE;
    }

    if (bDoShowEthStats)
    {
        ShowEthernetStatistics();
        return TRUE;
    }

    if (bDoShowProtoCons)
    {
        switch (Protocol)
        {
            case IP:
                if (bDoShowProtoStats)
                    ShowIpStatistics();
                return TRUE;
            case ICMP:
                if (bDoShowProtoStats)
                    ShowIcmpStatistics();
                return TRUE;
            case TCP:
                if (bDoShowProtoStats)
                    ShowTcpStatistics();
                DisplayTableHeader();
                return ShowTcpTable();
            case UDP:
                if (bDoShowProtoStats)
                    ShowUdpStatistics();
                DisplayTableHeader();
                return (bDoShowAllCons ? ShowUdpTable() : TRUE);
            case TCPV6:
                if (bDoShowProtoStats)
                    ShowTcp6Statistics();
                DisplayTableHeader();
                return ShowTcp6Table();
            case UDPV6:
                DisplayTableHeader();
                return (bDoShowAllCons ? ShowUdp6Table() : TRUE);
            case NOPROTO:
                if (bDoShowProtoStats)
                {
                    ShowAllProtoStatistics();
                }
                DisplayTableHeader();
                return TRUE;
            default:
                break;
        }
    }
    else if (bDoShowProtoStats)
    {
        ShowAllProtoStatistics();
        return TRUE;
    }
    else
    {
        DisplayTableHeader();
        if (ShowTcpTable() && ShowTcp6Table() && bDoShowAllCons && ShowUdpTable())
            ShowUdp6Table();
    }

    return TRUE;
}

VOID ShowIpStatistics(VOID)
{
    MIB_IPSTATS IpStats;
    DWORD dwRetVal;

    if ((dwRetVal = GetIpStatistics(&IpStats)) == NO_ERROR)
    {
        ConResPuts(StdOut, IDS_IP4_STAT_HEADER);
        ConResPrintf(StdOut, IDS_IP_PACK_REC, IpStats.dwInReceives);
        ConResPrintf(StdOut, IDS_IP_HEAD_REC_ERROR, IpStats.dwInHdrErrors);
        ConResPrintf(StdOut, IDS_IP_ADDR_REC_ERROR, IpStats.dwInAddrErrors);
        ConResPrintf(StdOut, IDS_IP_DATAG_FWD, IpStats.dwForwDatagrams);
        ConResPrintf(StdOut, IDS_IP_UNKNOWN_PRO_REC, IpStats.dwInUnknownProtos);
        ConResPrintf(StdOut, IDS_IP_REC_PACK_DISCARD, IpStats.dwInDiscards);
        ConResPrintf(StdOut, IDS_IP_REC_PACK_DELIVER, IpStats.dwInDelivers);
        ConResPrintf(StdOut, IDS_IP_OUT_REQUEST, IpStats.dwOutRequests);
        ConResPrintf(StdOut, IDS_IP_ROUTE_DISCARD, IpStats.dwRoutingDiscards);
        ConResPrintf(StdOut, IDS_IP_DISCARD_OUT_PACK, IpStats.dwOutDiscards);
        ConResPrintf(StdOut, IDS_IP_OUT_PACKET_NO_ROUTE, IpStats.dwOutNoRoutes);
        ConResPrintf(StdOut, IDS_IP_REASSEMBLE_REQUIRED, IpStats.dwReasmReqds);
        ConResPrintf(StdOut, IDS_IP_REASSEMBLE_SUCCESS, IpStats.dwReasmOks);
        ConResPrintf(StdOut, IDS_IP_REASSEMBLE_FAILURE, IpStats.dwReasmFails);
        ConResPrintf(StdOut, IDS_IP_DATAG_FRAG_SUCCESS, IpStats.dwFragOks);
        ConResPrintf(StdOut, IDS_IP_DATAG_FRAG_FAILURE, IpStats.dwFragFails);
        ConResPrintf(StdOut, IDS_IP_DATAG_FRAG_CREATE, IpStats.dwFragCreates);
    }
    else
    {
        DoFormatMessage(dwRetVal);
    }
}

VOID ShowIcmpStatistics(VOID)
{
    MIB_ICMP IcmpStats;
    DWORD dwRetVal;

    if ((dwRetVal = GetIcmpStatistics(&IcmpStats)) == NO_ERROR)
    {
        ConResPuts(StdOut, IDS_ICMP4_STAT_HEADER);
        ConResPuts(StdOut, IDS_ICMP_THEADER);
        ConResPrintf(StdOut, IDS_ICMP_MSG,
            IcmpStats.stats.icmpInStats.dwMsgs, IcmpStats.stats.icmpOutStats.dwMsgs);
        ConResPrintf(StdOut, IDS_ICMP_ERROR,
            IcmpStats.stats.icmpInStats.dwErrors, IcmpStats.stats.icmpOutStats.dwErrors);
        ConResPrintf(StdOut, IDS_ICMP_DEST_UNREACH,
            IcmpStats.stats.icmpInStats.dwDestUnreachs, IcmpStats.stats.icmpOutStats.dwDestUnreachs);
        ConResPrintf(StdOut, IDS_ICMP_TIME_EXCEED,
            IcmpStats.stats.icmpInStats.dwTimeExcds, IcmpStats.stats.icmpOutStats.dwTimeExcds);
        ConResPrintf(StdOut, IDS_ICMP_PARAM_PROBLEM,
            IcmpStats.stats.icmpInStats.dwParmProbs, IcmpStats.stats.icmpOutStats.dwParmProbs);
        ConResPrintf(StdOut, IDS_ICMP_SRC_QUENCHES,
            IcmpStats.stats.icmpInStats.dwSrcQuenchs, IcmpStats.stats.icmpOutStats.dwSrcQuenchs);
        ConResPrintf(StdOut, IDS_ICMP_REDIRECT,
            IcmpStats.stats.icmpInStats.dwRedirects, IcmpStats.stats.icmpOutStats.dwRedirects);
        ConResPrintf(StdOut, IDS_ICMP_ECHO,
            IcmpStats.stats.icmpInStats.dwEchos, IcmpStats.stats.icmpOutStats.dwEchos);
        ConResPrintf(StdOut, IDS_ICMP_ECHO_REPLY,
            IcmpStats.stats.icmpInStats.dwEchoReps, IcmpStats.stats.icmpOutStats.dwEchoReps);
        ConResPrintf(StdOut, IDS_ICMP_TIMESTAMP,
            IcmpStats.stats.icmpInStats.dwTimestamps, IcmpStats.stats.icmpOutStats.dwTimestamps);
        ConResPrintf(StdOut, IDS_ICMP_TIMESTAMP_REPLY,
            IcmpStats.stats.icmpInStats.dwTimestampReps, IcmpStats.stats.icmpOutStats.dwTimestampReps);
        ConResPrintf(StdOut, IDS_ICMP_ADDRESSS_MASK,
            IcmpStats.stats.icmpInStats.dwAddrMasks, IcmpStats.stats.icmpOutStats.dwAddrMasks);
        ConResPrintf(StdOut, IDS_ICMP_ADDRESSS_MASK_REPLY,
            IcmpStats.stats.icmpInStats.dwAddrMaskReps, IcmpStats.stats.icmpOutStats.dwAddrMaskReps);
    }
    else
    {
        DoFormatMessage(dwRetVal);
    }
}

/* The IPv6 stack counts its ICMP messages and errors, not each message type */
VOID ShowIcmp6Statistics(VOID)
{
    MIB_ICMP_EX IcmpStats;

    if (GetIcmpStatisticsEx(&IcmpStats, AF_INET6) != NO_ERROR)
        return;

    ConResPuts(StdOut, IDS_ICMP6_STAT_HEADER);
    ConResPuts(StdOut, IDS_ICMP_THEADER);
    ConResPrintf(StdOut, IDS_ICMP_MSG, IcmpStats.icmpInStats.dwMsgs, IcmpStats.icmpOutStats.dwMsgs);
    ConResPrintf(StdOut, IDS_ICMP_ERROR, IcmpStats.icmpInStats.dwErrors, IcmpStats.icmpOutStats.dwErrors);
}

static VOID ShowTcpFamilyStatistics(DWORD Family, UINT HeaderId)
{
    MIB_TCPSTATS tcpStats;
    DWORD dwRetVal;

    if ((dwRetVal = GetTcpStatisticsEx(&tcpStats, Family)) == NO_ERROR)
    {
        ConResPuts(StdOut, HeaderId);
        ConResPrintf(StdOut, IDS_TCP_ACTIVE_OPEN, tcpStats.dwActiveOpens);
        ConResPrintf(StdOut, IDS_TCP_PASS_OPEN, tcpStats.dwPassiveOpens);
        ConResPrintf(StdOut, IDS_TCP_FAIL_CONNECT, tcpStats.dwAttemptFails);
        ConResPrintf(StdOut, IDS_TCP_RESET_CONNECT, tcpStats.dwEstabResets);
        ConResPrintf(StdOut, IDS_TCP_CURRENT_CONNECT, tcpStats.dwCurrEstab);
        ConResPrintf(StdOut, IDS_TCP_SEG_RECEIVE, tcpStats.dwInSegs);
        ConResPrintf(StdOut, IDS_TCP_SEG_SENT, tcpStats.dwOutSegs);
        ConResPrintf(StdOut, IDS_TCP_SEG_RETRANSMIT, tcpStats.dwRetransSegs);
    }
    else
    {
        DoFormatMessage(dwRetVal);
    }
}

VOID ShowTcpStatistics(VOID)
{
    ShowTcpFamilyStatistics(AF_INET, IDS_TCP4_HEADER);
}

VOID ShowTcp6Statistics(VOID)
{
    ShowTcpFamilyStatistics(AF_INET6, IDS_TCP6_HEADER);
}

VOID ShowUdpStatistics(VOID)
{
    MIB_UDPSTATS udpStats;
    DWORD dwRetVal;

    if ((dwRetVal = GetUdpStatistics(&udpStats)) == NO_ERROR)
    {
        ConResPuts(StdOut, IDS_UDP_IP4_HEADER);
        ConResPrintf(StdOut, IDS_UDP_DATAG_RECEIVE, udpStats.dwInDatagrams);
        ConResPrintf(StdOut, IDS_UDP_NO_PORT, udpStats.dwNoPorts);
        ConResPrintf(StdOut, IDS_UDP_RECEIVE_ERROR, udpStats.dwInErrors);
        ConResPrintf(StdOut, IDS_UDP_DATAG_SEND, udpStats.dwOutDatagrams);
    }
    else
    {
        DoFormatMessage(dwRetVal);
    }
}

VOID ShowEthernetStatistics(VOID)
{
    PMIB_IFTABLE pIfTable;
    DWORD dwSize = 0;
    DWORD dwRetVal = 0;

    pIfTable = (MIB_IFTABLE*)HeapAlloc(GetProcessHeap(), 0, sizeof(MIB_IFTABLE));
    if (!pIfTable)
        return;

    if (GetIfTable(pIfTable, &dwSize, 0) == ERROR_INSUFFICIENT_BUFFER)
    {
        HeapFree(GetProcessHeap(), 0, pIfTable);
        pIfTable = (MIB_IFTABLE*)HeapAlloc(GetProcessHeap(), 0, dwSize);
        if (!pIfTable)
            return;

        if ((dwRetVal = GetIfTable(pIfTable, &dwSize, 0)) == NO_ERROR)
        {
            DWORD i;
            ULONG inOctets = 0, outOctets = 0, inUcast = 0, outUcast = 0;
            ULONG inNUcast = 0, outNUcast = 0, inDiscards = 0, outDiscards = 0;
            ULONG inErrors = 0, outErrors = 0, inUnknown = 0;

            /* Aggregate the non-loopback interfaces, as Windows netstat -e does;
             * the loopback entry carries no real traffic and must not be the
             * only one reported (it is typically table[0]). */
            for (i = 0; i < pIfTable->dwNumEntries; i++)
            {
                MIB_IFROW *row = &pIfTable->table[i];
                if (row->dwType == MIB_IF_TYPE_LOOPBACK)
                    continue;
                inOctets    += row->dwInOctets;
                outOctets   += row->dwOutOctets;
                inUcast     += row->dwInUcastPkts;
                outUcast    += row->dwOutUcastPkts;
                inNUcast    += row->dwInNUcastPkts;
                outNUcast   += row->dwOutNUcastPkts;
                inDiscards  += row->dwInDiscards;
                outDiscards += row->dwOutDiscards;
                inErrors    += row->dwInErrors;
                outErrors   += row->dwOutErrors;
                inUnknown   += row->dwInUnknownProtos;
            }

            ConResPuts(StdOut, IDS_ETHERNET_INTERFACE_STAT);
            ConResPuts(StdOut, IDS_ETHERNET_THEADER);
            ConResPrintf(StdOut, IDS_ETHERNET_BYTES, inOctets, outOctets);
            ConResPrintf(StdOut, IDS_ETHERNET_UNICAST_PACKET, inUcast, outUcast);
            ConResPrintf(StdOut, IDS_ETHERNET_NON_UNICAST_PACKET, inNUcast, outNUcast);
            ConResPrintf(StdOut, IDS_ETHERNET_DISCARD, inDiscards, outDiscards);
            ConResPrintf(StdOut, IDS_ETHERNET_ERROR, inErrors, outErrors);
            ConResPrintf(StdOut, IDS_ETHERNET_UNKNOWN, inUnknown);
        }
        else
        {
            DoFormatMessage(dwRetVal);
        }
    }
    HeapFree(GetProcessHeap(), 0, pIfTable);
}

/*
 * netstat -q: TCP addresses that are bound but neither listen nor connect.
 * They come from iphlpapi's bound endpoint tables, as on Windows, and are
 * merged into the connection table in its sort order. The state value is
 * netstat's own; the MIB states end at DELETE_TCB.
 */
#define TCP_STATE_BOUND 13

/* iphlpapi exports without an SDK declaration; the table comes from Heap */
DWORD WINAPI InternalGetBoundTcpEndpointTable(PMIB_TCPTABLE2 *Table, HANDLE Heap, DWORD Flags);
DWORD WINAPI InternalGetBoundTcp6EndpointTable(PMIB_TCP6TABLE2 *Table, HANDLE Heap, DWORD Flags);

static
int
__cdecl
CompareTcpRows(const void *First, const void *Second)
{
    const MIB_TCPROW_OWNER_PID *A = First, *B = Second;

    if (A->dwLocalAddr != B->dwLocalAddr)
        return ntohl(A->dwLocalAddr) < ntohl(B->dwLocalAddr) ? -1 : 1;
    if (A->dwLocalPort != B->dwLocalPort)
        return ntohs((USHORT)A->dwLocalPort) < ntohs((USHORT)B->dwLocalPort) ? -1 : 1;
    if (A->dwRemoteAddr != B->dwRemoteAddr)
        return ntohl(A->dwRemoteAddr) < ntohl(B->dwRemoteAddr) ? -1 : 1;
    if (A->dwRemotePort != B->dwRemotePort)
        return ntohs((USHORT)A->dwRemotePort) < ntohs((USHORT)B->dwRemotePort) ? -1 : 1;
    return 0;
}

static
int
__cdecl
CompareTcp6Rows(const void *First, const void *Second)
{
    const MIB_TCP6ROW_OWNER_PID *A = First, *B = Second;
    int Result;

    Result = memcmp(A->ucLocalAddr, B->ucLocalAddr, sizeof(A->ucLocalAddr));
    if (Result == 0 && A->dwLocalScopeId != B->dwLocalScopeId)
        Result = A->dwLocalScopeId < B->dwLocalScopeId ? -1 : 1;
    if (Result == 0 && A->dwLocalPort != B->dwLocalPort)
        Result = ntohs((USHORT)A->dwLocalPort) < ntohs((USHORT)B->dwLocalPort) ? -1 : 1;
    if (Result == 0)
        Result = memcmp(A->ucRemoteAddr, B->ucRemoteAddr, sizeof(A->ucRemoteAddr));
    if (Result == 0 && A->dwRemoteScopeId != B->dwRemoteScopeId)
        Result = A->dwRemoteScopeId < B->dwRemoteScopeId ? -1 : 1;
    if (Result == 0 && A->dwRemotePort != B->dwRemotePort)
        Result = ntohs((USHORT)A->dwRemotePort) < ntohs((USHORT)B->dwRemotePort) ? -1 : 1;
    return Result;
}

/*
 * Append the bound addresses of one family to a table returned by
 * GetExtendedTcpTable(TCP_TABLE_OWNER_PID_ALL) and sort it again. Returns the
 * table to use, which is the one passed in when there is nothing to add or no
 * memory to add it with.
 */
static
PVOID
AddTcpBoundRows(PVOID Table, ADDRESS_FAMILY Family)
{
    PVOID Bound = NULL, Grown;
    SIZE_T Offset, RowSize;
    DWORD Wanted, Entries = *(PDWORD)Table, i;

    if (Family == AF_INET6)
    {
        Offset = FIELD_OFFSET(MIB_TCP6TABLE_OWNER_PID, table);
        RowSize = sizeof(MIB_TCP6ROW_OWNER_PID);
        if (InternalGetBoundTcp6EndpointTable((PMIB_TCP6TABLE2 *)&Bound, GetProcessHeap(), 0) != NO_ERROR)
            return Table;
    }
    else
    {
        Offset = FIELD_OFFSET(MIB_TCPTABLE_OWNER_PID, table);
        RowSize = sizeof(MIB_TCPROW_OWNER_PID);
        if (InternalGetBoundTcpEndpointTable((PMIB_TCPTABLE2 *)&Bound, GetProcessHeap(), 0) != NO_ERROR)
            return Table;
    }

    Wanted = *(PDWORD)Bound;
    Grown = Wanted ? HeapReAlloc(GetProcessHeap(), 0, Table, Offset + (Entries + Wanted) * RowSize) : NULL;
    if (Grown)
    {
        Table = Grown;
        for (i = 0; i < Wanted; i++)
        {
            if (Family == AF_INET6)
            {
                const MIB_TCP6ROW2 *Src = &((PMIB_TCP6TABLE2)Bound)->table[i];
                PMIB_TCP6ROW_OWNER_PID Row = &((PMIB_TCP6TABLE_OWNER_PID)Table)->table[Entries++];

                ZeroMemory(Row, sizeof(*Row));
                memcpy(Row->ucLocalAddr, &Src->LocalAddr, sizeof(Row->ucLocalAddr));
                Row->dwLocalScopeId = Src->dwLocalScopeId;
                Row->dwLocalPort = Src->dwLocalPort;
                Row->dwState = TCP_STATE_BOUND;
                Row->dwOwningPid = Src->dwOwningPid;
            }
            else
            {
                const MIB_TCPROW2 *Src = &((PMIB_TCPTABLE2)Bound)->table[i];
                PMIB_TCPROW_OWNER_PID Row = &((PMIB_TCPTABLE_OWNER_PID)Table)->table[Entries++];

                ZeroMemory(Row, sizeof(*Row));
                Row->dwLocalAddr = Src->dwLocalAddr;
                Row->dwLocalPort = Src->dwLocalPort;
                Row->dwState = TCP_STATE_BOUND;
                Row->dwOwningPid = Src->dwOwningPid;
            }
        }
        *(PDWORD)Table = Entries;
        qsort((PBYTE)Table + Offset, Entries, RowSize, Family == AF_INET6 ? CompareTcp6Rows : CompareTcpRows);
    }

    HeapFree(GetProcessHeap(), 0, Bound);
    return Table;
}

BOOL ShowTcpTable(VOID)
{
    PMIB_TCPTABLE_OWNER_PID tcpTable;
    DWORD error, dwSize;
    DWORD i;
    CHAR HostIp[HOSTNAMELEN], HostPort[PORTNAMELEN];
    CHAR RemoteIp[HOSTNAMELEN], RemotePort[PORTNAMELEN];
    CHAR Host[ADDRESSLEN];
    CHAR Remote[ADDRESSLEN];
    CHAR PID[64];

    /* Get the table of TCP endpoints */
    dwSize = sizeof(MIB_TCPTABLE_OWNER_PID);
    /* Should also work when we get new connections between 2 GetTcpTable()
     * calls: */
    do
    {
        tcpTable = (PMIB_TCPTABLE_OWNER_PID)HeapAlloc(GetProcessHeap(), 0, dwSize);
        if (!tcpTable)
            return FALSE;
        error = GetExtendedTcpTable(tcpTable, &dwSize, TRUE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        if (error != NO_ERROR)
            HeapFree(GetProcessHeap(), 0, tcpTable);
    }
    while (error == ERROR_INSUFFICIENT_BUFFER);

    if (error != NO_ERROR)
    {
        ConResPrintf(StdErr, IDS_ERROR_TCP_SNAPSHOT);
        DoFormatMessage(error);
        return FALSE;
    }

    if (bDoShowBound)
        tcpTable = AddTcpBoundRows(tcpTable, AF_INET);

    /* Dump the TCP table */
    for (i = 0; i < tcpTable->dwNumEntries; i++)
    {
        /* If we aren't showing all connections, only display established, close wait
         * and time wait. This is the default output for netstat */
        if (bDoShowAllCons || (tcpTable->table[i].dwState ==  MIB_TCP_STATE_ESTAB)
            || (tcpTable->table[i].dwState ==  MIB_TCP_STATE_CLOSE_WAIT)
            || (tcpTable->table[i].dwState ==  MIB_TCP_STATE_TIME_WAIT))
        {
            /* I've split this up so it's easier to follow */
            GetIpHostName(TRUE, tcpTable->table[i].dwLocalAddr, HostIp, sizeof(HostIp));
            GetPortName(tcpTable->table[i].dwLocalPort, "tcp", HostPort, sizeof(HostPort));
            StringCchPrintfA(Host, ARRAYSIZE(Host), "%s:%s", HostIp, HostPort);

            if (tcpTable->table[i].dwState == MIB_TCP_STATE_LISTEN ||
                tcpTable->table[i].dwState == TCP_STATE_BOUND)
            {
                /* A listener has no peer: Windows prints 0.0.0.0:0 (with -n)
                 * or <hostname>:0, whatever address the socket is bound to. */
                GetIpHostName(TRUE, 0, RemoteIp, sizeof(RemoteIp));
                StringCchPrintfA(Remote, ARRAYSIZE(Remote), "%s:0", RemoteIp);
            }
            else
            {
                GetIpHostName(FALSE, tcpTable->table[i].dwRemoteAddr, RemoteIp, sizeof(RemoteIp));
                GetPortName(tcpTable->table[i].dwRemotePort, "tcp", RemotePort, sizeof(RemotePort));
                StringCchPrintfA(Remote, ARRAYSIZE(Remote), "%s:%s", RemoteIp, RemotePort);
            }

            if (bDoShowProcessId)
            {
                StringCchPrintfA(PID, ARRAYSIZE(PID), "%lu", tcpTable->table[i].dwOwningPid);
            }
            else
            {
                PID[0] = 0;
            }

            ConPrintf(StdOut, L"  %-6s %-22S %-22S %-11s %S\n", L"TCP",
                      Host, Remote,
                      TcpState[tcpTable->table[i].dwState < ARRAYSIZE(TcpState) ? tcpTable->table[i].dwState : 0], PID);
        }
    }

    HeapFree(GetProcessHeap(), 0, tcpTable);
    return TRUE;
}

BOOL ShowUdpTable(VOID)
{
    PMIB_UDPTABLE_OWNER_PID udpTable;
    DWORD error, dwSize;
    DWORD i;
    CHAR HostIp[HOSTNAMELEN], HostPort[PORTNAMELEN];
    CHAR Host[ADDRESSLEN];
    CHAR PID[64];

    /* Get the table of UDP endpoints */
    dwSize = 0;
    error = GetExtendedUdpTable(NULL, &dwSize, TRUE, AF_INET, UDP_TABLE_OWNER_PID, 0);
    if (error != ERROR_INSUFFICIENT_BUFFER)
    {
        ConResPuts(StdErr, IDS_ERROR_UDP_ENDPOINT);
        DoFormatMessage(error);
        return FALSE;
    }
    udpTable = (PMIB_UDPTABLE_OWNER_PID)HeapAlloc(GetProcessHeap(), 0, dwSize);
    if (!udpTable)
        return FALSE;
    error = GetExtendedUdpTable(udpTable, &dwSize, TRUE, AF_INET, UDP_TABLE_OWNER_PID, 0);
    if (error)
    {
        ConResPuts(StdErr, IDS_ERROR_UDP_ENDPOINT_TABLE);
        DoFormatMessage(error);
        HeapFree(GetProcessHeap(), 0, udpTable);
        return FALSE;
    }

    /* Dump the UDP table */
    for (i = 0; i < udpTable->dwNumEntries; i++)
    {
        /* I've split this up so it's easier to follow */
        GetIpHostName(TRUE, udpTable->table[i].dwLocalAddr, HostIp, sizeof(HostIp));
        GetPortName(udpTable->table[i].dwLocalPort, "udp", HostPort, sizeof(HostPort));

        StringCchPrintfA(Host, ARRAYSIZE(Host), "%s:%s", HostIp, HostPort);

        if (bDoShowProcessId)
        {
            StringCchPrintfA(PID, ARRAYSIZE(PID), "%lu", udpTable->table[i].dwOwningPid);
        }
        else
        {
            PID[0] = 0;
        }

        ConPrintf(StdOut, L"  %-6s %-22S %-34s %S\n", L"UDP", Host, L"*:*", PID);
    }

    HeapFree(GetProcessHeap(), 0, udpTable);
    return TRUE;
}

static
PCHAR
GetIp6HostName(const UCHAR Address[16], DWORD ScopeId, CHAR Name[], SIZE_T NameLen)
{
    CHAR Text[INET6_ADDRSTRLEN];
    const IN6_ADDR *Address6 = (const IN6_ADDR *)Address;

    RtlIpv6AddressToStringA(Address6, Text);
    if (ScopeId && (IN6_IS_ADDR_LINKLOCAL(Address6) || IN6_IS_ADDR_SITELOCAL(Address6)))
        _snprintf(Name, NameLen, "[%s%%%lu]", Text, ScopeId);
    else
        _snprintf(Name, NameLen, "[%s]", Text);
    Name[NameLen - 1] = '\0';
    return Name;
}

BOOL ShowTcp6Table(VOID)
{
    PMIB_TCP6TABLE_OWNER_PID tcpTable;
    DWORD error, dwSize = sizeof(MIB_TCP6TABLE_OWNER_PID);
    DWORD i;
    CHAR HostIp[HOSTNAMELEN], HostPort[PORTNAMELEN];
    CHAR RemoteIp[HOSTNAMELEN], RemotePort[PORTNAMELEN];
    CHAR Host[ADDRESSLEN + 32];
    CHAR Remote[ADDRESSLEN + 32];
    CHAR PID[64];

    do
    {
        tcpTable = (PMIB_TCP6TABLE_OWNER_PID)HeapAlloc(GetProcessHeap(), 0, dwSize);
        if (!tcpTable)
            return FALSE;
        error = GetExtendedTcpTable(tcpTable, &dwSize, TRUE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
        if (error != NO_ERROR)
            HeapFree(GetProcessHeap(), 0, tcpTable);
    }
    while (error == ERROR_INSUFFICIENT_BUFFER);

    if (error != NO_ERROR)
    {
        ConResPrintf(StdErr, IDS_ERROR_TCP_SNAPSHOT);
        DoFormatMessage(error);
        return FALSE;
    }

    if (bDoShowBound)
        tcpTable = AddTcpBoundRows(tcpTable, AF_INET6);

    for (i = 0; i < tcpTable->dwNumEntries; i++)
    {
        PMIB_TCP6ROW_OWNER_PID Row = &tcpTable->table[i];

        if (!bDoShowAllCons && Row->dwState != MIB_TCP_STATE_ESTAB &&
            Row->dwState != MIB_TCP_STATE_CLOSE_WAIT && Row->dwState != MIB_TCP_STATE_TIME_WAIT)
            continue;

        GetIp6HostName(Row->ucLocalAddr, Row->dwLocalScopeId, HostIp, sizeof(HostIp));
        GetPortName(Row->dwLocalPort, "tcp", HostPort, sizeof(HostPort));
        StringCchPrintfA(Host, ARRAYSIZE(Host), "%s:%s", HostIp, HostPort);

        if (Row->dwState == MIB_TCP_STATE_LISTEN || Row->dwState == TCP_STATE_BOUND)
        {
            StringCchPrintfA(Remote, ARRAYSIZE(Remote), "[::]:0");
        }
        else
        {
            GetIp6HostName(Row->ucRemoteAddr, Row->dwRemoteScopeId, RemoteIp, sizeof(RemoteIp));
            GetPortName(Row->dwRemotePort, "tcp", RemotePort, sizeof(RemotePort));
            StringCchPrintfA(Remote, ARRAYSIZE(Remote), "%s:%s", RemoteIp, RemotePort);
        }

        if (bDoShowProcessId)
            StringCchPrintfA(PID, ARRAYSIZE(PID), "%lu", Row->dwOwningPid);
        else
            PID[0] = 0;

        ConPrintf(StdOut, L"  %-6s %-22S %-22S %-11s %S\n", L"TCP", Host, Remote,
                  TcpState[Row->dwState < ARRAYSIZE(TcpState) ? Row->dwState : 0], PID);
    }

    HeapFree(GetProcessHeap(), 0, tcpTable);
    return TRUE;
}

BOOL ShowUdp6Table(VOID)
{
    PMIB_UDP6TABLE_OWNER_PID udpTable;
    DWORD error, dwSize = 0;
    DWORD i;
    CHAR HostIp[HOSTNAMELEN], HostPort[PORTNAMELEN];
    CHAR Host[ADDRESSLEN + 32];
    CHAR PID[64];

    error = GetExtendedUdpTable(NULL, &dwSize, TRUE, AF_INET6, UDP_TABLE_OWNER_PID, 0);
    if (error != ERROR_INSUFFICIENT_BUFFER)
    {
        ConResPuts(StdErr, IDS_ERROR_UDP_ENDPOINT);
        DoFormatMessage(error);
        return FALSE;
    }
    udpTable = (PMIB_UDP6TABLE_OWNER_PID)HeapAlloc(GetProcessHeap(), 0, dwSize);
    if (!udpTable)
        return FALSE;
    error = GetExtendedUdpTable(udpTable, &dwSize, TRUE, AF_INET6, UDP_TABLE_OWNER_PID, 0);
    if (error)
    {
        ConResPuts(StdErr, IDS_ERROR_UDP_ENDPOINT_TABLE);
        DoFormatMessage(error);
        HeapFree(GetProcessHeap(), 0, udpTable);
        return FALSE;
    }

    for (i = 0; i < udpTable->dwNumEntries; i++)
    {
        PMIB_UDP6ROW_OWNER_PID Row = &udpTable->table[i];

        GetIp6HostName(Row->ucLocalAddr, Row->dwLocalScopeId, HostIp, sizeof(HostIp));
        GetPortName(Row->dwLocalPort, "udp", HostPort, sizeof(HostPort));
        StringCchPrintfA(Host, ARRAYSIZE(Host), "%s:%s", HostIp, HostPort);

        if (bDoShowProcessId)
            StringCchPrintfA(PID, ARRAYSIZE(PID), "%lu", Row->dwOwningPid);
        else
            PID[0] = 0;

        ConPrintf(StdOut, L"  %-6s %-22S %-22s %S\n", L"UDP", Host, L"*:*", PID);
    }

    HeapFree(GetProcessHeap(), 0, udpTable);
    return TRUE;
}

/*
 * Translate port numbers into their text equivalent if there is one
 */
PCHAR
GetPortName(UINT Port, PCSTR Proto, CHAR Name[], INT NameLen)
{
    struct servent *pServent;

    if (bDoShowNumbers)
    {
        StringCchPrintfA(Name, NameLen, "%u", htons((WORD)Port));
        return Name;
    }
    /* Try to translate to a name */
    if ((pServent = getservbyport(Port, Proto)))
        StringCchCopyA(Name, NameLen, pServent->s_name);
    else
        StringCchPrintfA(Name, NameLen, "%u", htons((WORD)Port));
    return Name;
}

/*
 * convert addresses into dotted decimal or hostname
 */
PCHAR
GetIpHostName(BOOL Local, UINT IpAddr, CHAR Name[], INT NameLen)
{
    UINT nIpAddr;

    /* display dotted decimal */
    nIpAddr = htonl(IpAddr);
    if (bDoShowNumbers) {
        StringCchPrintfA(Name, NameLen, "%u.%u.%u.%u",
            (nIpAddr >> 24) & 0xFF,
            (nIpAddr >> 16) & 0xFF,
            (nIpAddr >> 8) & 0xFF,
            (nIpAddr) & 0xFF);
        return Name;
    }

    Name[0] = '\0';

    /* try to resolve the name */
    if (!IpAddr) {
        if (!Local) {
            StringCchPrintfA(Name, NameLen, "%u.%u.%u.%u",
                (nIpAddr >> 24) & 0xFF,
                (nIpAddr >> 16) & 0xFF,
                (nIpAddr >> 8) & 0xFF,
                (nIpAddr) & 0xFF);
        } else {
            if (gethostname(Name, NameLen) != 0)
                DoFormatMessage(WSAGetLastError());
        }
    } else if (IpAddr == 0x0100007f) {
        if (Local) {
            if (gethostname(Name, NameLen) != 0)
                DoFormatMessage(WSAGetLastError());
        } else {
            StringCchCopyA(Name, NameLen, "localhost");
        }
    } else {
        StringCchPrintfA(Name, NameLen, "%u.%u.%u.%u",
            ((nIpAddr >> 24) & 0x000000FF),
            ((nIpAddr >> 16) & 0x000000FF),
            ((nIpAddr >> 8) & 0x000000FF),
            ((nIpAddr) & 0x000000FF));
    }
    return Name;
}

/*
 * Parse command line parameters and set any options
 * Run display output, looping over set interval if a number is given
 */
int wmain(int argc, wchar_t *argv[])
{
    BOOL Success;
    WSADATA wsaData;

    /* Initialize the Console Standard Streams */
    ConInitStdStreams();

    if (!ParseCmdline(argc, argv))
        return EXIT_FAILURE;

    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
    {
        ConResPrintf(StdErr, IDS_ERROR_WSA_START, WSAGetLastError());
        return EXIT_FAILURE;
    }

    Success = DisplayOutput();
    while (bLoopOutput && Success)
    {
        Sleep(Interval > MAXDWORD / 1000 ? MAXDWORD - 1 : Interval * 1000);
        Success = DisplayOutput();
    }

    WSACleanup();
    return (Success ? EXIT_SUCCESS : EXIT_FAILURE);
}
