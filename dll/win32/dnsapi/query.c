/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS system libraries
 * FILE:        lib/dnsapi/dnsapi/query.c
 * PURPOSE:     DNSAPI functions built on the ADNS library.
 * PROGRAMER:   Art Yerkes
 * UPDATE HISTORY:
 *              12/15/03 -- Created
 */

#include "precomp.h"
#include <winreg.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <strsafe.h>

#define NDEBUG
#include <debug.h>

static
BOOL
ParseIpv4Address(
    _In_ PCWSTR AddressString,
    _Out_ PIN_ADDR pAddress)
{
    PCWSTR pTerminator = NULL;
    NTSTATUS Status;

    Status = RtlIpv4StringToAddressW(AddressString,
                                     TRUE,
                                     &pTerminator,
                                     pAddress);
    if (NT_SUCCESS(Status) && pTerminator != NULL && *pTerminator == L'\0')
        return TRUE;

    return FALSE;
}


static
BOOL
ParseIpv6Address(
    _In_ PCWSTR AddressString,
    _Out_ PIN6_ADDR pAddress)
{
    PCWSTR pTerminator = NULL;
    NTSTATUS Status;

    Status = RtlIpv6StringToAddressW(AddressString,
                                     &pTerminator,
                                     pAddress);
    if (NT_SUCCESS(Status) && pTerminator != NULL && *pTerminator == L'\0')
        return TRUE;

    return FALSE;
}


static
PDNS_RECORDW
CreateRecordForIpAddress(
    _In_ PCWSTR Name,
    _In_ WORD Type)
{
    IN_ADDR Ip4Address;
    IN6_ADDR Ip6Address;
    PDNS_RECORDW pRecord = NULL;

    if (Type == DNS_TYPE_A)
    {
        if (ParseIpv4Address(Name, &Ip4Address))
        {
            pRecord = RtlAllocateHeap(RtlGetProcessHeap(),
                                      HEAP_ZERO_MEMORY,
                                      sizeof(DNS_RECORDW));
            if (pRecord == NULL)
                return NULL;

            pRecord->pName = RtlAllocateHeap(RtlGetProcessHeap(),
                                             0,
                                             (wcslen(Name) + 1) * sizeof(WCHAR));
            if (pRecord == NULL)
            {
                RtlFreeHeap(RtlGetProcessHeap(), 0, pRecord);
                return NULL;
            }

            wcscpy(pRecord->pName, Name);
            pRecord->wType = DNS_TYPE_A;
            pRecord->wDataLength = sizeof(DNS_A_DATA);
            pRecord->Flags.S.Section = DnsSectionQuestion;
            pRecord->Flags.S.CharSet = DnsCharSetUnicode;
            pRecord->dwTtl = 7 * 24 * 60 * 60;

            pRecord->Data.A.IpAddress = Ip4Address.S_un.S_addr;

            return pRecord;
        }
    }
    else if (Type == DNS_TYPE_AAAA)
    {
        if (ParseIpv6Address(Name, &Ip6Address))
        {
            pRecord = RtlAllocateHeap(RtlGetProcessHeap(),
                                      HEAP_ZERO_MEMORY,
                                      sizeof(DNS_RECORDW));
            if (pRecord == NULL)
                return NULL;

            pRecord->pName = RtlAllocateHeap(RtlGetProcessHeap(),
                                             0,
                                             (wcslen(Name) + 1) * sizeof(WCHAR));
            if (pRecord == NULL)
            {
                RtlFreeHeap(RtlGetProcessHeap(), 0, pRecord);
                return NULL;
            }

            wcscpy(pRecord->pName, Name);
            pRecord->wType = DNS_TYPE_AAAA;
            pRecord->wDataLength = sizeof(DNS_AAAA_DATA);
            pRecord->Flags.S.Section = DnsSectionQuestion;
            pRecord->Flags.S.CharSet = DnsCharSetUnicode;
            pRecord->dwTtl = 7 * 24 * 60 * 60;

            CopyMemory(&pRecord->Data.AAAA.Ip6Address,
                       &Ip6Address.u.Byte,
                       sizeof(IN6_ADDR));

            return pRecord;
        }
    }

    return NULL;
}


/* DnsQuery ****************************
 * Begin a DNS query, and allow the result to be placed in the application
 * supplied result pointer.  The result can be manipulated with the record
 * functions.
 *
 * Name                 -- The DNS object to be queried.
 * Type                 -- The type of records to be returned.  These are
 *                          listed in windns.h
 * Options              -- Query options.  DNS_QUERY_STANDARD is the base
 *                          state, and every other option takes precedence.
 *                          multiple options can be combined.  Listed in
 *                          windns.h
 * Servers              -- List of alternate servers (optional)
 * QueryResultSet       -- Pointer to the result pointer that will be filled
 *                          when the response is available.
 * Reserved             -- Response as it appears on the wire.  Optional.
 */


static PWCHAR
DnsCToW(const CHAR *NarrowString)
{
    PWCHAR WideString;
    int WideLen = MultiByteToWideChar(CP_ACP,
                                      0,
                                      NarrowString,
                                      -1,
                                      NULL,
                                      0);
    if (WideLen == 0)
        return NULL;
    WideString = RtlAllocateHeap(RtlGetProcessHeap(), 0, WideLen * sizeof(WCHAR));
    if (WideString == NULL)
    {
        return NULL;
    }
    MultiByteToWideChar(CP_ACP,
                        0,
                        NarrowString,
                        -1,
                        WideString,
                        WideLen);

    return WideString;
}


static PWCHAR
DnsUTF8ToW(const CHAR *NarrowString)
{
    PWCHAR WideString;
    int WideLen = MultiByteToWideChar(CP_UTF8,
                                      0,
                                      NarrowString,
                                      -1,
                                      NULL,
                                      0);
    if (WideLen == 0)
        return NULL;
    WideString = RtlAllocateHeap(RtlGetProcessHeap(), 0, WideLen * sizeof(WCHAR));
    if (WideString == NULL)
    {
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8,
                        0,
                        NarrowString,
                        -1,
                        WideString,
                        WideLen);

    return WideString;
}

DNS_STATUS WINAPI
DnsQuery_CodePage(UINT CodePage,
           LPCSTR Name,
           WORD Type,
           DWORD Options,
           PVOID Extra,
           PDNS_RECORD *QueryResultSet,
           PVOID *Reserved)
{
    PWCHAR Buffer;
    DNS_STATUS Status;
    PDNS_RECORD QueryResultWide = NULL;

    if (Name == NULL)
        return ERROR_INVALID_PARAMETER;
    if (QueryResultSet == NULL)
        return ERROR_INVALID_PARAMETER;

    switch (CodePage)
    {
    case CP_ACP:
        Buffer = DnsCToW(Name);
        break;

    case CP_UTF8:
        Buffer = DnsUTF8ToW(Name);
        break;

    default:
        return ERROR_INVALID_PARAMETER;
    }

    Status = DnsQuery_W(Buffer, Type, Options, Extra, &QueryResultWide, Reserved);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);

    *QueryResultSet = NULL;
    if (Status == ERROR_SUCCESS && QueryResultWide)
    {
        *QueryResultSet = DnsRecordSetCopyEx(QueryResultWide, DnsCharSetUnicode,
                                             CodePage == CP_ACP ? DnsCharSetAnsi : DnsCharSetUtf8);
        DnsRecordListFree(QueryResultWide, DnsFreeRecordList);
        if (!*QueryResultSet)
            Status = ERROR_OUTOFMEMORY;
    }

    return Status;
}

DNS_STATUS WINAPI
DnsQuery_A(LPCSTR Name,
           WORD Type,
           DWORD Options,
           PVOID Extra,
           PDNS_RECORD *QueryResultSet,
           PVOID *Reserved)
{
    return DnsQuery_CodePage(CP_ACP, Name, Type, Options, Extra, QueryResultSet, Reserved);
}

DNS_STATUS WINAPI
DnsQuery_UTF8(LPCSTR Name,
              WORD Type,
              DWORD Options,
              PVOID Extra,
              PDNS_RECORD *QueryResultSet,
              PVOID *Reserved)
{
    return DnsQuery_CodePage(CP_UTF8, Name, Type, Options, Extra, QueryResultSet, Reserved);
}

static
BOOL
IsResolverMarshalledType(WORD Type)
{
    switch (Type)
    {
    case DNS_TYPE_A:
    case DNS_TYPE_NS:
    case DNS_TYPE_MD:
    case DNS_TYPE_MF:
    case DNS_TYPE_CNAME:
    case DNS_TYPE_SOA:
    case DNS_TYPE_MB:
    case DNS_TYPE_MG:
    case DNS_TYPE_MR:
    case DNS_TYPE_PTR:
    case DNS_TYPE_MINFO:
    case DNS_TYPE_MX:
    case DNS_TYPE_RP:
    case DNS_TYPE_AFSDB:
    case DNS_TYPE_RT:
    case DNS_TYPE_AAAA:
    case DNS_TYPE_SRV:
        return TRUE;
    default:
        return FALSE;
    }
}

DNS_STATUS
WINAPI
DnsQuery_W(LPCWSTR Name,
           WORD Type,
           DWORD Options,
           PVOID Extra,
           PDNS_RECORD *QueryResultSet,
           PVOID *Reserved)
{
    DWORD dwRecords = 0;
    PDNS_RECORDW pRecord = NULL;
    size_t NameLen, i;
    DNS_STATUS Status = ERROR_SUCCESS;

    DPRINT("DnsQuery_W()\n");

    if ((Name == NULL) ||
        (QueryResultSet == NULL))
        return ERROR_INVALID_PARAMETER;

    *QueryResultSet = NULL;

    /* Create an A or AAAA record for an IP4 or IP6 address */
    pRecord = CreateRecordForIpAddress(Name,
                                       Type);
    if (pRecord != NULL)
    {
        *QueryResultSet = (PDNS_RECORD)pRecord;
        return ERROR_SUCCESS;
    }

    /*
     * Check allowed characters
     * According to RFC a-z,A-Z,0-9,-,_, but can't start or end with - or _
     */
    NameLen = wcslen(Name);
    if (NameLen &&
        (Name[0] == L'-' || Name[0] == L'_' || Name[NameLen - 1] == L'-' ||
         Name[NameLen - 1] == L'_' || wcsstr(Name, L"..") != NULL))
    {
        return ERROR_INVALID_NAME;
    }

    i = 0;
    while (i < NameLen)
    {
        if (!((Name[i] >= L'a' && Name[i] <= L'z') ||
              (Name[i] >= L'A' && Name[i] <= L'Z') ||
              (Name[i] >= L'0' && Name[i] <= L'9') ||
              Name[i] == L'-' || Name[i] == L'_' || Name[i] == L'.'))
        {
            return DNS_ERROR_INVALID_NAME_CHAR;
        }

        i++;
    }

    if (!IsResolverMarshalledType(Type))
        return Query_Main(Name, Type, Options, QueryResultSet);

    RpcTryExcept
    {
        Status = R_ResolverQuery(NULL,
                                 Name,
                                 Type,
                                 Options,
                                 &dwRecords,
                                 (DNS_RECORDW **)QueryResultSet);
        DPRINT("R_ResolverQuery() returned %lu\n", Status);
    }
    RpcExcept(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = RpcExceptionCode();
        DPRINT("Exception returned %lu\n", Status);
    }
    RpcEndExcept;

    if (Status == RPC_S_SERVER_UNAVAILABLE || Status == RPC_S_UNKNOWN_IF || Status == EPT_S_NOT_REGISTERED)
        Status = Query_Main(Name, Type, Options, QueryResultSet);

    return Status;
}

typedef struct _DNSAPI_ASYNC_QUERY
{
    LONG Refs;
    CRITICAL_SECTION Lock;
    BOOL Cancelled;
    BOOL Finished;
    PWSTR Name;
    WORD Type;
    ULONG64 Options;
    PVOID QueryContext;
    PDNS_QUERY_COMPLETION_ROUTINE Callback;
    PDNS_QUERY_RESULT CallerResults;
    PDNS_QUERY_CANCEL Slot;
    PDNS_ADDR_ARRAY Servers;
} DNSAPI_ASYNC_QUERY, *PDNSAPI_ASYNC_QUERY;

static SRWLOCK DnsQueryExSlotLock = SRWLOCK_INIT;

static PDNSAPI_ASYNC_QUERY
DnsQueryExClaimSlot(_In_ PDNS_QUERY_CANCEL Slot,
                    _In_ PDNSAPI_ASYNC_QUERY Expected)
{
    PDNSAPI_ASYNC_QUERY Op;

    AcquireSRWLockExclusive(&DnsQueryExSlotLock);
    RtlCopyMemory(&Op, Slot->Reserved, sizeof(Op));
    if (Op != NULL && Expected != NULL && Op != Expected)
        Op = NULL;
    else
        RtlZeroMemory(Slot->Reserved, sizeof(Op));
    ReleaseSRWLockExclusive(&DnsQueryExSlotLock);
    return Op;
}

static DWORD WINAPI
DnsQueryExWorker(PVOID Parameter)
{
    PDNSAPI_ASYNC_QUERY Op = Parameter;
    PDNS_RECORD Records = NULL;
    DNS_STATUS Status;
    BOOL Cancelled;

    if (Op->Servers != NULL)
        Status = DnsIntResolveWithServers(Op->Name, Op->Type, (DWORD)Op->Options,
                                          Op->Servers, (PDNS_RECORDW *)&Records);
    else
    Status = DnsQuery_W(Op->Name,

                        Op->Type,
                        (DWORD)Op->Options,
                        NULL,
                        &Records,
                        NULL);

    RtlFreeHeap(RtlGetProcessHeap(), 0, Op->Name);
    Op->Name = NULL;

    EnterCriticalSection(&Op->Lock);
    Op->Finished = TRUE;
    Cancelled = Op->Cancelled;
    LeaveCriticalSection(&Op->Lock);

    if (Cancelled)
    {
        if (Records != NULL)
            DnsRecordListFree(Records, DnsFreeRecordList);
        Records = NULL;
        Status = ERROR_CANCELLED;
    }

    /* Claim the caller's cancel slot before touching the caller's result
     * structure or invoking the completion routine; nothing of the caller's
     * is touched after the completion routine returns. */
    if (Op->Slot != NULL)
    {
        if (DnsQueryExClaimSlot(Op->Slot, Op) == Op)
            InterlockedDecrement(&Op->Refs);
    }

    Op->CallerResults->Version = DNS_QUERY_RESULTS_VERSION1;
    Op->CallerResults->QueryStatus = Status;
    Op->CallerResults->QueryOptions = Op->Options;
    Op->CallerResults->pQueryRecords = Records;
    Op->CallerResults->Reserved = NULL;

    Op->Callback(Op->QueryContext, Op->CallerResults);

    if (Op->Servers != NULL)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Op->Servers);

    if (InterlockedDecrement(&Op->Refs) == 0)
    {
        DeleteCriticalSection(&Op->Lock);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Op);
    }
    return 0;
}

VOID WINAPI
DnsCancelQuery(PDNS_QUERY_CANCEL pCancelHandle)
{
    PDNSAPI_ASYNC_QUERY Op;

    if (pCancelHandle == NULL)
        return;

    Op = DnsQueryExClaimSlot(pCancelHandle, NULL);
    if (Op == NULL)
        return;

    EnterCriticalSection(&Op->Lock);
    if (!Op->Finished)
        Op->Cancelled = TRUE;
    LeaveCriticalSection(&Op->Lock);

    if (InterlockedDecrement(&Op->Refs) == 0)
    {
        DeleteCriticalSection(&Op->Lock);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Op);
    }
}

static DNS_STATUS QueryLocalName(LPCWSTR Name, WORD Type, PDNS_RECORD *Result);
static DNS_STATUS QueryHostsFile(LPCWSTR Name, WORD Type, PDNS_RECORD *Result);

DNS_STATUS WINAPI
DnsQueryEx(PDNS_QUERY_REQUEST pQueryRequest,
           PDNS_QUERY_RESULT pQueryResults,
           PDNS_QUERY_CANCEL pCancelHandle)
{
    PDNSAPI_ASYNC_QUERY Op;
    HANDLE Thread;

    if (pQueryRequest == NULL || pQueryResults == NULL)
        return ERROR_INVALID_PARAMETER;
    /* Windows 11 takes request versions 1 and 2 and results version 1 only */
    if (pQueryRequest->Version < DNS_QUERY_REQUEST_VERSION1 || pQueryRequest->Version > 2 ||
        pQueryResults->Version != DNS_QUERY_RESULTS_VERSION1)
        return ERROR_INVALID_PARAMETER;
    if (pQueryRequest->QueryName == NULL)
        return ERROR_INVALID_PARAMETER;
    if ((pQueryRequest->pDnsServerList != NULL) &&
        ((pQueryRequest->pDnsServerList->AddrCount == 0) ||
         (pQueryRequest->pDnsServerList->AddrCount > DNS_MAX_SERVERS)))
        return ERROR_INVALID_PARAMETER;
    if (pQueryRequest->pDnsServerList != NULL)
    {
        ULONG i;

        /* Windows 11 refuses a server address that names a port: the port is always 53 */
        for (i = 0; i < pQueryRequest->pDnsServerList->AddrCount; i++)
        {
            const SOCKADDR_INET *Address = (const SOCKADDR_INET *)pQueryRequest->pDnsServerList->AddrArray[i].MaxSa;

            if (Address->Ipv4.sin_port != 0)
                return ERROR_INVALID_PARAMETER;
        }
    }

    if (pQueryRequest->pQueryCompletionCallback == NULL)
    {
        PDNS_RECORD Records = NULL;
        DNS_STATUS Status;

        if (pQueryRequest->pDnsServerList != NULL)
            Status = DnsIntResolveWithServers(pQueryRequest->QueryName,
                                            pQueryRequest->QueryType,
                                            (DWORD)pQueryRequest->QueryOptions,
                                            pQueryRequest->pDnsServerList,
                                            (PDNS_RECORDW *)&Records);
        else
        Status = DnsQuery_W(pQueryRequest->QueryName,
                            pQueryRequest->QueryType,
                            (DWORD)pQueryRequest->QueryOptions,
                            NULL,
                            &Records,
                            NULL);

        pQueryResults->Version = DNS_QUERY_RESULTS_VERSION1;
        pQueryResults->QueryStatus = Status;
        pQueryResults->QueryOptions = pQueryRequest->QueryOptions;
        pQueryResults->pQueryRecords = Records;
        pQueryResults->Reserved = NULL;
        return Status;
    }

    /* A name the hosts file or the cache answers completes at once, without a completion routine call */
    if (pQueryRequest->pDnsServerList == NULL)
    {
        PDNS_RECORD Local = NULL;
        DNS_STATUS LocalStatus = QueryLocalName(pQueryRequest->QueryName, pQueryRequest->QueryType, &Local);

        if (LocalStatus == ERROR_FILE_NOT_FOUND && !(pQueryRequest->QueryOptions & DNS_QUERY_WIRE_ONLY))
            LocalStatus = QueryHostsFile(pQueryRequest->QueryName, pQueryRequest->QueryType, &Local);
        if (LocalStatus == ERROR_SUCCESS)
        {
            pQueryResults->Version = DNS_QUERY_RESULTS_VERSION1;
            pQueryResults->QueryStatus = ERROR_SUCCESS;
            pQueryResults->QueryOptions = pQueryRequest->QueryOptions;
            pQueryResults->pQueryRecords = Local;
            pQueryResults->Reserved = NULL;
            return ERROR_SUCCESS;
        }
    }

    Op = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Op));
    if (Op == NULL)
        return ERROR_OUTOFMEMORY;

    {
        SIZE_T NameLength = wcslen(pQueryRequest->QueryName) + 1;

        Op->Name = RtlAllocateHeap(RtlGetProcessHeap(), 0, NameLength * sizeof(WCHAR));
        if (Op->Name)
            StringCchCopyW(Op->Name, NameLength, pQueryRequest->QueryName);
    }
    if (Op->Name == NULL)
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Op);
        return ERROR_OUTOFMEMORY;
    }
    Op->Type = pQueryRequest->QueryType;
    Op->Options = pQueryRequest->QueryOptions;
    Op->QueryContext = pQueryRequest->pQueryContext;
    Op->Callback = pQueryRequest->pQueryCompletionCallback;
    Op->CallerResults = pQueryResults;
    Op->Slot = pCancelHandle;
    Op->Refs = pCancelHandle ? 2 : 1;
    InitializeCriticalSection(&Op->Lock);

    if (pQueryRequest->pDnsServerList != NULL)
    {
        ULONG ServerCount = min(pQueryRequest->pDnsServerList->AddrCount, DNS_MAX_SERVERS);

        Op->Servers = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY,
                                      FIELD_OFFSET(DNS_ADDR_ARRAY, AddrArray) +
                                      ServerCount * sizeof(DNS_ADDR));
        if (Op->Servers == NULL)
        {
            if (pCancelHandle)
                RtlZeroMemory(pCancelHandle->Reserved, sizeof(Op));
            DeleteCriticalSection(&Op->Lock);
            RtlFreeHeap(RtlGetProcessHeap(), 0, Op->Name);
            RtlFreeHeap(RtlGetProcessHeap(), 0, Op);
            return ERROR_OUTOFMEMORY;
        }
        Op->Servers->MaxCount = ServerCount;
        Op->Servers->AddrCount = ServerCount;
        RtlCopyMemory(Op->Servers->AddrArray, pQueryRequest->pDnsServerList->AddrArray,
                      ServerCount * sizeof(DNS_ADDR));
    }

    if (pCancelHandle)
        RtlCopyMemory(pCancelHandle->Reserved, &Op, sizeof(Op));

    Thread = CreateThread(NULL, 0, DnsQueryExWorker, Op, 0, NULL);
    if (Thread == NULL)
    {
        if (pCancelHandle)
            RtlZeroMemory(pCancelHandle->Reserved, sizeof(Op));
        DeleteCriticalSection(&Op->Lock);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Op->Name);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Op);
        return ERROR_OUTOFMEMORY;
    }
    CloseHandle(Thread);

    return DNS_REQUEST_PENDING;
}

WCHAR
*xstrsave(const WCHAR *str)
{
    WCHAR *p;
    size_t len = 0;

    /* FIXME: how much instead of MAX_PATH? */
    StringCbLengthW(str, MAX_PATH, &len);
    len+=sizeof(WCHAR);

    p = RtlAllocateHeap(RtlGetProcessHeap(), 0, len);

    if (p)
        StringCbCopyW(p, len, str);

    return p;
}

CHAR
*xstrsaveA(const CHAR *str)
{
    CHAR *p;
    size_t len = 0;

    /* FIXME: how much instead of MAX_PATH? */
    StringCbLengthA(str, MAX_PATH, &len);
    len++;

    p = RtlAllocateHeap(RtlGetProcessHeap(), 0, len);

    if (p)
        StringCbCopyA(p, len, str);

    return p;
}


static
BOOL
IsLocalHostName(LPCWSTR Name)
{
    WCHAR Host[MAX_HOSTNAME_LEN + 1], Domain[MAX_DOMAIN_NAME_LEN + 1], Full[MAX_HOSTNAME_LEN + MAX_DOMAIN_NAME_LEN + 2];
    PFIXED_INFO Info;
    ULONG Size = 0;
    SIZE_T Length = wcslen(Name);
    WCHAR Query[DNS_MAX_NAME_BUFFER_LENGTH];
    BOOL Found = FALSE;

    if (!Length || Length >= ARRAYSIZE(Query))
        return FALSE;
    StringCchCopyW(Query, ARRAYSIZE(Query), Name);
    if (Query[Length - 1] == L'.')
        Query[Length - 1] = UNICODE_NULL;

    if (GetNetworkParams(NULL, &Size) != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Info = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Info)
        return FALSE;
    if (GetNetworkParams(Info, &Size) == ERROR_SUCCESS)
    {
        MultiByteToWideChar(CP_ACP, 0, Info->HostName, -1, Host, ARRAYSIZE(Host));
        MultiByteToWideChar(CP_ACP, 0, Info->DomainName, -1, Domain, ARRAYSIZE(Domain));
        Found = !_wcsicmp(Query, Host);
        if (!Found && Domain[0] &&
            SUCCEEDED(StringCchPrintfW(Full, ARRAYSIZE(Full), L"%s.%s", Host, Domain)))
            Found = !_wcsicmp(Query, Full);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Info);
    return Found;
}

static
BOOL
AppendAddressRecord(LPCWSTR Name, WORD Type, const VOID *Address, PDNS_RECORD **Tail, DWORD Ttl, DWORD Section)
{
    PDNS_RECORD Record = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(DNS_RECORD));

    if (!Record)
        return FALSE;
    Record->pName = (LPSTR)xstrsave(Name);
    if (!Record->pName)
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Record);
        return FALSE;
    }
    Record->wType = Type;
    Record->Flags.S.Section = Section;
    Record->Flags.S.CharSet = DnsCharSetUnicode;
    Record->dwTtl = Ttl;
    if (Type == DNS_TYPE_A)
    {
        Record->wDataLength = sizeof(DNS_A_DATA);
        CopyMemory(&Record->Data.A.IpAddress, Address, sizeof(IP4_ADDRESS));
    }
    else
    {
        Record->wDataLength = sizeof(DNS_AAAA_DATA);
        CopyMemory(&Record->Data.AAAA.Ip6Address, Address, sizeof(IP6_ADDRESS));
    }
    **Tail = Record;
    *Tail = &Record->pNext;
    return TRUE;
}

static
DNS_STATUS
QueryLocalName(LPCWSTR Name, WORD Type, PDNS_RECORD *Result)
{
    static const IN6_ADDR Loopback6 = {{IN6ADDR_LOOPBACK_INIT}};
    PDNS_RECORD *Tail = Result;
    PIP_ADAPTER_ADDRESSES List, Adapter;
    ULONG Size = 16384;
    DWORD Error;
    IP4_ADDRESS Loopback4 = htonl(INADDR_LOOPBACK);

    if (!Name[0])
    {
        WCHAR Host[MAX_HOSTNAME_LEN + 1];
        DWORD HostLength = ARRAYSIZE(Host);

        /* FIXME: the AAAA address and the other record types of the empty name are not measured on Windows */
        if (Type != DNS_TYPE_A && Type != DNS_TYPE_AAAA)
            return DNS_INFO_NO_RECORDS;
        if (!GetComputerNameExW(ComputerNameDnsHostname, Host, &HostLength))
            return GetLastError();
        if (Type == DNS_TYPE_A)
            return AppendAddressRecord(Host, Type, &Loopback4, &Tail, 1200, DnsSectionQuestion) ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
        return AppendAddressRecord(Host, Type, &Loopback6, &Tail, 1200, DnsSectionQuestion) ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
    }

    if (!_wcsicmp(Name, L"localhost") || !_wcsicmp(Name, L"localhost."))
    {
        if (Type == DNS_TYPE_A)
            return AppendAddressRecord(Name, Type, &Loopback4, &Tail, 1200, DnsSectionQuestion) ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
        if (Type == DNS_TYPE_AAAA)
            return AppendAddressRecord(Name, Type, &Loopback6, &Tail, 1200, DnsSectionQuestion) ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
        return DNS_INFO_NO_RECORDS;
    }

    if ((Type != DNS_TYPE_A && Type != DNS_TYPE_AAAA) || !IsLocalHostName(Name))
        return ERROR_FILE_NOT_FOUND;

    for (;;)
    {
        List = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
        if (!List)
            return ERROR_OUTOFMEMORY;
        Error = GetAdaptersAddresses(Type == DNS_TYPE_A ? AF_INET : AF_INET6,
                                     GAA_FLAG_SKIP_FRIENDLY_NAME | GAA_FLAG_SKIP_DNS_SERVER |
                                     GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST,
                                     NULL, List, &Size);
        if (Error != ERROR_BUFFER_OVERFLOW)
            break;
        RtlFreeHeap(RtlGetProcessHeap(), 0, List);
    }

    if (Error == ERROR_SUCCESS)
    {
        for (Adapter = List; Adapter; Adapter = Adapter->Next)
        {
            PIP_ADAPTER_UNICAST_ADDRESS Unicast;

            if (Adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK || Adapter->OperStatus != IfOperStatusUp)
                continue;
            for (Unicast = Adapter->FirstUnicastAddress; Unicast; Unicast = Unicast->Next)
            {
                const SOCKADDR *Address = Unicast->Address.lpSockaddr;

                if (Unicast->DadState != IpDadStatePreferred && Unicast->DadState != IpDadStateDeprecated)
                    continue;
                if (Type == DNS_TYPE_A && Address->sa_family == AF_INET)
                    AppendAddressRecord(Name, Type, &((const SOCKADDR_IN *)Address)->sin_addr, &Tail, 0, DnsSectionAnswer);
                else if (Type == DNS_TYPE_AAAA && Address->sa_family == AF_INET6)
                    AppendAddressRecord(Name, Type, &((const SOCKADDR_IN6 *)Address)->sin6_addr, &Tail, 0, DnsSectionAnswer);
            }
        }
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, List);

    if (!*Result)
    {
        if (Type == DNS_TYPE_A)
            return AppendAddressRecord(Name, Type, &Loopback4, &Tail, 0, DnsSectionAnswer) ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
        return AppendAddressRecord(Name, Type, &Loopback6, &Tail, 0, DnsSectionAnswer) ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
    }
    return ERROR_SUCCESS;
}

#define HOSTS_FILE_LIMIT (1024 * 1024)

/* The hosts file is %DatabasePath%\hosts, DatabasePath being a value of Tcpip\Parameters
 * (%SystemRoot%\system32\drivers\etc when it is not set) */
static
HANDLE
OpenHostsFile(VOID)
{
    WCHAR Path[MAX_PATH], Expanded[MAX_PATH];
    DWORD Size = sizeof(Path), Type = 0;
    SIZE_T Length;
    HKEY Key;

    Path[0] = UNICODE_NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"System\\CurrentControlSet\\Services\\Tcpip\\Parameters",
                      0, KEY_QUERY_VALUE, &Key) == ERROR_SUCCESS)
    {
        if (RegQueryValueExW(Key, L"DatabasePath", NULL, &Type, (LPBYTE)Path, &Size) != ERROR_SUCCESS ||
            (Type != REG_SZ && Type != REG_EXPAND_SZ))
            Path[0] = UNICODE_NULL;
        RegCloseKey(Key);
    }
    Path[ARRAYSIZE(Path) - 1] = UNICODE_NULL;

    if (Path[0])
    {
        DWORD Written = ExpandEnvironmentStringsW(Path, Expanded, ARRAYSIZE(Expanded));

        if (!Written || Written > ARRAYSIZE(Expanded))
            return INVALID_HANDLE_VALUE;
    }
    else
    {
        if (!GetSystemDirectoryW(Expanded, ARRAYSIZE(Expanded)) ||
            FAILED(StringCchCatW(Expanded, ARRAYSIZE(Expanded), L"\\drivers\\etc")))
            return INVALID_HANDLE_VALUE;
    }

    Length = wcslen(Expanded);
    if (Length && Expanded[Length - 1] != L'\\' && FAILED(StringCchCatW(Expanded, ARRAYSIZE(Expanded), L"\\")))
        return INVALID_HANDLE_VALUE;
    if (FAILED(StringCchCatW(Expanded, ARRAYSIZE(Expanded), L"hosts")))
        return INVALID_HANDLE_VALUE;

    return CreateFileW(Expanded, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}

/* Next blank-separated word of a hosts file line; terminates it in place */
static
PSTR
NextHostsToken(PSTR *Cursor)
{
    PSTR Start = *Cursor, End;

    while (*Start == ' ' || *Start == '\t' || *Start == '\r')
        Start++;
    if (!*Start)
    {
        *Cursor = Start;
        return NULL;
    }
    End = Start;
    while (*End && *End != ' ' && *End != '\t' && *End != '\r')
        End++;
    if (*End)
        *End++ = ANSI_NULL;
    *Cursor = End;
    return Start;
}

/* A name in the hosts file is answered before DNS is asked, as on Windows. The file is read on every query,
 * so an entry added or removed while the system runs takes effect at once: there is no copy to go stale.
 * ERROR_FILE_NOT_FOUND means "not in the file, ask DNS"; a name that is listed but has no address of the
 * requested family answers with no records instead of leaving the machine. */
static
DNS_STATUS
QueryHostsFile(LPCWSTR Name, WORD Type, PDNS_RECORD *Result)
{
    WCHAR Query[DNS_MAX_NAME_BUFFER_LENGTH], Word[DNS_MAX_NAME_BUFFER_LENGTH];
    SIZE_T Length = wcslen(Name);
    PDNS_RECORD *Tail = Result;
    BOOL NameFound = FALSE;
    DWORD Size, Read = 0;
    HANDLE File;
    PSTR Data, Line, Next;

    if ((Type != DNS_TYPE_A && Type != DNS_TYPE_AAAA) || !Length || Length >= ARRAYSIZE(Query))
        return ERROR_FILE_NOT_FOUND;
    StringCchCopyW(Query, ARRAYSIZE(Query), Name);
    if (Query[Length - 1] == L'.')
        Query[Length - 1] = UNICODE_NULL;

    File = OpenHostsFile();
    if (File == INVALID_HANDLE_VALUE)
        return ERROR_FILE_NOT_FOUND;
    Size = GetFileSize(File, NULL);
    if (Size == INVALID_FILE_SIZE || Size > HOSTS_FILE_LIMIT)
    {
        CloseHandle(File);
        return ERROR_FILE_NOT_FOUND;
    }
    Data = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size + 1);
    if (!Data)
    {
        CloseHandle(File);
        return ERROR_FILE_NOT_FOUND;
    }
    if (!ReadFile(File, Data, Size, &Read, NULL))
        Read = 0;
    CloseHandle(File);
    Data[Read] = ANSI_NULL;

    for (Line = Data; *Line; Line = Next)
    {
        PSTR End = strchr(Line, '\n'), Hash, Cursor, Address, Token;
        IN_ADDR Address4;
        IN6_ADDR Address6;
        BOOL Is4 = FALSE, Is6 = FALSE;

        if (End)
        {
            *End = ANSI_NULL;
            Next = End + 1;
        }
        else
            Next = Line + strlen(Line);

        Hash = strchr(Line, '#');
        if (Hash)
            *Hash = ANSI_NULL;

        Cursor = Line;
        Address = NextHostsToken(&Cursor);
        if (!Address || strlen(Address) >= ARRAYSIZE(Word) ||
            !MultiByteToWideChar(CP_ACP, 0, Address, -1, Word, ARRAYSIZE(Word)))
            continue;
        Is4 = ParseIpv4Address(Word, &Address4);
        Is6 = !Is4 && ParseIpv6Address(Word, &Address6);
        if (!Is4 && !Is6)
            continue;

        /* only the first name of the line resolves; Windows ignores the aliases after it */
        if ((Token = NextHostsToken(&Cursor)) != NULL)
        {
            if (strlen(Token) >= ARRAYSIZE(Word) || !MultiByteToWideChar(CP_ACP, 0, Token, -1, Word, ARRAYSIZE(Word)))
                continue;
            if (_wcsicmp(Word, Query))
                continue;
            NameFound = TRUE;
            if (Type == DNS_TYPE_A && Is4)
                AppendAddressRecord(Word, Type, &Address4, &Tail, 86400, DnsSectionAnswer);
            else if (Type == DNS_TYPE_AAAA && Is6)
                AppendAddressRecord(Word, Type, &Address6, &Tail, 86400, DnsSectionAnswer);
        }
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Data);

    if (*Result)
        return ERROR_SUCCESS;
    return NameFound ? DNS_INFO_NO_RECORDS : ERROR_FILE_NOT_FOUND;
}

DNS_STATUS
WINAPI
Query_Main(LPCWSTR Name,
           WORD Type,
           DWORD Options,
           PDNS_RECORD *QueryResultSet)
{
    DNS_STATUS Status;

    if (Name == NULL || QueryResultSet == NULL)
        return ERROR_INVALID_PARAMETER;

    *QueryResultSet = NULL;

    Status = QueryLocalName(Name, Type, QueryResultSet);
    if (Status != ERROR_FILE_NOT_FOUND)
        return Status;

    if (!(Options & DNS_QUERY_WIRE_ONLY))
    {
        Status = QueryHostsFile(Name, Type, QueryResultSet);
        if (Status != ERROR_FILE_NOT_FOUND)
            return Status;
    }

    return DnsIntResolve(Name, Type, Options, (PDNS_RECORDW *)QueryResultSet);
}

void
DnsIntFreeRecordList(PDNS_RECORD ToDelete)
{
    UINT i;
    PDNS_RECORD next = 0;

    while(ToDelete)
    {
        if(ToDelete->pName)
            RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->pName);

        switch(ToDelete->wType)
        {
            case DNS_TYPE_CNAME:
            case DNS_TYPE_PTR:
            case DNS_TYPE_NS:
            case DNS_TYPE_MB:
            case DNS_TYPE_MD:
            case DNS_TYPE_MF:
            case DNS_TYPE_MG:
            case DNS_TYPE_MR:
                RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.PTR.pNameHost);
                break;

            case DNS_TYPE_MX:
                RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.MX.pNameExchange);
                break;

            case DNS_TYPE_MINFO:
                RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.MINFO.pNameMailbox);
                RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.MINFO.pNameErrorsMailbox);
                break;

            case DNS_TYPE_SOA:
                RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.SOA.pNamePrimaryServer);
                RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.SOA.pNameAdministrator);
                break;

            case DNS_TYPE_SRV:
                RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.SRV.pNameTarget);
                break;

            case DNS_TYPE_HINFO:
                for(i = 0; i < ToDelete->Data.TXT.dwStringCount; i++)
                    RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.TXT.pStringArray[i]);

                RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.TXT.pStringArray);
                break;

            case DNS_TYPE_TEXT:
                for(i = 0; i < ToDelete->Data.TXT.dwStringCount; i++)
                    RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete->Data.TXT.pStringArray[i]);
                break;
        }

        next = ToDelete->pNext;
        RtlFreeHeap(RtlGetProcessHeap(), 0, ToDelete);
        ToDelete = next;
    }
}

BOOL
WINAPI
DnsFlushResolverCache(VOID)
{
    DNS_STATUS Status = ERROR_SUCCESS;

    DPRINT("DnsFlushResolverCache()\n");

    RpcTryExcept
    {
        Status = R_ResolverFlushCache(NULL);
        DPRINT("R_ResolverFlushCache() returned %lu\n", Status);
    }
    RpcExcept(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = RpcExceptionCode();
        DPRINT("Exception returned %lu\n", Status);
    }
    RpcEndExcept;

    return (Status == ERROR_SUCCESS);
}


BOOL
WINAPI
DnsFlushResolverCacheEntry_A(
    _In_ LPCSTR pszEntry)
{
    DNS_STATUS Status = ERROR_SUCCESS;
    LPWSTR pszUnicodeEntry;

    DPRINT1("DnsFlushResolverCacheEntry_A(%s)\n", pszEntry);

    if (pszEntry == NULL)
        return FALSE;

    pszUnicodeEntry = DnsCToW(pszEntry);
    if (pszUnicodeEntry == NULL)
        return FALSE;

    RpcTryExcept
    {
        Status = R_ResolverFlushCacheEntry(NULL, pszUnicodeEntry, DNS_TYPE_ANY);
        DPRINT("R_ResolverFlushCacheEntry() returned %lu\n", Status);
    }
    RpcExcept(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = RpcExceptionCode();
        DPRINT("Exception returned %lu\n", Status);
    }
    RpcEndExcept;

    RtlFreeHeap(RtlGetProcessHeap(), 0, pszUnicodeEntry);

    return (Status == ERROR_SUCCESS);
}


BOOL
WINAPI
DnsFlushResolverCacheEntry_UTF8(
    _In_ LPCSTR pszEntry)
{
    DNS_STATUS Status = ERROR_SUCCESS;
    LPWSTR pszUnicodeEntry;

    DPRINT1("DnsFlushResolverCacheEntry_UTF8(%s)\n", pszEntry);

    if (pszEntry == NULL)
        return FALSE;

    pszUnicodeEntry = DnsCToW(pszEntry);
    if (pszUnicodeEntry == NULL)
        return FALSE;

    RpcTryExcept
    {
        Status = R_ResolverFlushCacheEntry(NULL, pszUnicodeEntry, DNS_TYPE_ANY);
        DPRINT("R_ResolverFlushCacheEntry() returned %lu\n", Status);
    }
    RpcExcept(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = RpcExceptionCode();
        DPRINT("Exception returned %lu\n", Status);
    }
    RpcEndExcept;

    RtlFreeHeap(RtlGetProcessHeap(), 0, pszUnicodeEntry);

    return (Status == ERROR_SUCCESS);
}


BOOL
WINAPI
DnsFlushResolverCacheEntry_W(
    _In_ LPCWSTR pszEntry)
{
    DNS_STATUS Status = ERROR_SUCCESS;

    DPRINT1("DnsFlushResolverCacheEntry_W(%S)\n", pszEntry);

    if (pszEntry == NULL)
        return FALSE;

    RpcTryExcept
    {
        Status = R_ResolverFlushCacheEntry(NULL, pszEntry, DNS_TYPE_ANY);
        DPRINT("R_ResolverFlushCacheEntry() returned %lu\n", Status);
    }
    RpcExcept(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = RpcExceptionCode();
        DPRINT("Exception returned %lu\n", Status);
    }
    RpcEndExcept;

    return (Status == ERROR_SUCCESS);
}


BOOL
WINAPI
DnsGetCacheDataTable(
    _Out_ PDNS_CACHE_ENTRY *DnsCache)
{
    DNS_STATUS Status = ERROR_SUCCESS;
    PDNS_CACHE_ENTRY CacheEntries = NULL;

    if (DnsCache == NULL)
        return FALSE;

    RpcTryExcept
    {
        Status = CRrReadCache(NULL,
                              &CacheEntries);
        DPRINT("CRrReadCache() returned %lu\n", Status);
    }
    RpcExcept(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = RpcExceptionCode();
        DPRINT1("Exception returned %lu\n", Status);
    }
    RpcEndExcept;

    if (Status != ERROR_SUCCESS)
        return FALSE;

    if (CacheEntries == NULL)
        return FALSE;

    *DnsCache = CacheEntries;

    return TRUE;
}

DWORD
WINAPI
GetCurrentTimeInSeconds(VOID)
{
    FILETIME Time;
    FILETIME Adjustment;
    ULARGE_INTEGER lTime, lAdj;
    SYSTEMTIME st = {1970, 1, 0, 1, 0, 0, 0};

    SystemTimeToFileTime(&st, &Adjustment);
    memcpy(&lAdj, &Adjustment, sizeof(lAdj));
    GetSystemTimeAsFileTime(&Time);
    memcpy(&lTime, &Time, sizeof(lTime));
    lTime.QuadPart -= lAdj.QuadPart;
    return (DWORD)(lTime.QuadPart/10000000ULL);
}
