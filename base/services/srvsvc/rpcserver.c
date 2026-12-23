/*
 *  ReactOS Services
 *  Copyright (C) 2015 ReactOS Team
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with this program; if not, write to the Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */
/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS Services
 * FILE:             base/services/srvsvc/rpcserver.c
 * PURPOSE:          Server service
 * PROGRAMMER:       Eric Kohl
 */

/* INCLUDES *****************************************************************/

#include "precomp.h"

#include <lmapibuf.h>
#include <lmwksta.h>

#include "ndk/kefuncs.h"
#include "ndk/rtlfuncs.h"
#include "winerror.h"
#include "lmerr.h"

WINE_DEFAULT_DEBUG_CHANNEL(srvsvc);

/* FUNCTIONS *****************************************************************/

/* midl_user_allocate copy of a wide string, NULL when the source is NULL or memory is short. */
static
PWSTR
SrvsvcDupString(
    PCWSTR Source)
{
    PWSTR Copy;
    SIZE_T Size;

    if (Source == NULL)
        return NULL;
    Size = (wcslen(Source) + 1) * sizeof(WCHAR);
    Copy = midl_user_allocate(Size);
    if (Copy != NULL)
        memcpy(Copy, Source, Size);
    return Copy;
}

/* The transport list is for authenticated callers: an anonymous or unidentifiable one is refused. */
static
BOOL
SrvsvcCallerIsAuthenticated(VOID)
{
    BYTE Buffer[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)];
    BYTE Anonymous[SECURITY_MAX_SID_SIZE];
    DWORD Length, SidLength = sizeof(Anonymous);
    HANDLE hToken = NULL;
    BOOL Result = FALSE;

    if (RpcImpersonateClient(NULL) != RPC_S_OK)
        return FALSE;

    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &hToken))
    {
        if (GetTokenInformation(hToken, TokenUser, Buffer, sizeof(Buffer), &Length) &&
            CreateWellKnownSid(WinAnonymousSid, NULL, Anonymous, &SidLength))
            Result = !EqualSid(((PTOKEN_USER)Buffer)->User.Sid, Anonymous);
        CloseHandle(hToken);
    }

    RpcRevertToSelf();
    return Result;
}


DWORD
WINAPI
RpcThreadRoutine(
    LPVOID lpParameter)
{
    RPC_STATUS Status;

    Status = RpcServerUseProtseqEpW(L"ncacn_np", 20, L"\\pipe\\srvsvc", NULL);
    if (Status != RPC_S_OK && Status != RPC_S_ALREADY_LISTENING &&
        Status != RPC_S_DUPLICATE_ENDPOINT)
    {
        ERR("RpcServerUseProtseqEpW() failed (Status %lx)\n", Status);
        return 0;
    }

    Status = RpcServerRegisterIf(srvsvc_v3_0_s_ifspec, NULL, NULL);
    if (Status != RPC_S_OK)
    {
        ERR("RpcServerRegisterIf() failed (Status %lx)\n", Status);
        return 0;
    }

    Status = RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, FALSE);
    if (Status != RPC_S_OK && Status != RPC_S_ALREADY_LISTENING)
    {
        ERR("RpcServerListen() failed (Status %lx)\n", Status);
    }

    return 0;
}


VOID
RpcStopServer(VOID)
{
    /* Not RpcMgmtStopServerListening: it closes the pipe listener for good and stops the whole process. */
    RpcServerUnregisterIf(srvsvc_v3_0_s_ifspec, NULL, FALSE);
}


void __RPC_FAR * __RPC_USER midl_user_allocate(SIZE_T len)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, len);
}


void __RPC_USER midl_user_free(void __RPC_FAR * ptr)
{
    HeapFree(GetProcessHeap(), 0, ptr);
}


void __RPC_USER SHARE_DEL_HANDLE_rundown(SHARE_DEL_HANDLE hClientHandle)
{
}


/* Function 0 */
void
__stdcall
Opnum0NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 1 */
void
__stdcall
Opnum1NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 2 */
void
__stdcall
Opnum2NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 3 */
void
__stdcall
Opnum3NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 4 */
void
__stdcall
Opnum4NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}

/* Function 5 */
void
__stdcall
Opnum5NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 6 */
void
__stdcall
Opnum6NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 7 */
void
__stdcall
Opnum7NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 8 */
NET_API_STATUS
__stdcall
NetrConnectionEnum(
    SRVSVC_HANDLE ServerName,
    WCHAR *Qualifier,
    LPCONNECT_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    /* No file server runs on this system yet, so no connection to a share exists: an empty list */
    if (!InfoStruct) return ERROR_INVALID_PARAMETER;
    if (!Qualifier) return ERROR_INVALID_PARAMETER;
    switch (InfoStruct->Level)
    {
    case 0:
        if (!InfoStruct->ConnectInfo.Level0) return ERROR_INVALID_PARAMETER;
        InfoStruct->ConnectInfo.Level0->EntriesRead = 0;
        InfoStruct->ConnectInfo.Level0->Buffer = NULL;
        break;
    case 1:
        if (!InfoStruct->ConnectInfo.Level1) return ERROR_INVALID_PARAMETER;
        InfoStruct->ConnectInfo.Level1->EntriesRead = 0;
        InfoStruct->ConnectInfo.Level1->Buffer = NULL;
        break;
    default:
        return ERROR_INVALID_LEVEL;
    }
    if (TotalEntries) *TotalEntries = 0;
    if (ResumeHandle) *ResumeHandle = 0;
    return NERR_Success;
}


/* Function 9 */
NET_API_STATUS
__stdcall
NetrFileEnum(
    SRVSVC_HANDLE ServerName,
    WCHAR *BasePath,
    WCHAR *UserName,
    PFILE_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    /* No file server runs on this system yet, so no file is ever open through it:
     * the list is empty (not an error), as Windows reports it with no open files */
    if (!InfoStruct) return ERROR_INVALID_PARAMETER;
    switch (InfoStruct->Level)
    {
    case 2:
        if (!InfoStruct->FileInfo.Level2) return ERROR_INVALID_PARAMETER;
        InfoStruct->FileInfo.Level2->EntriesRead = 0;
        InfoStruct->FileInfo.Level2->Buffer = NULL;
        break;
    case 3:
        if (!InfoStruct->FileInfo.Level3) return ERROR_INVALID_PARAMETER;
        InfoStruct->FileInfo.Level3->EntriesRead = 0;
        InfoStruct->FileInfo.Level3->Buffer = NULL;
        break;
    default:
        return ERROR_INVALID_LEVEL;
    }
    if (TotalEntries) *TotalEntries = 0;
    if (ResumeHandle) *ResumeHandle = 0;
    return NERR_Success;
}


/* Function 10 */
NET_API_STATUS
__stdcall
NetrFileGetInfo(
    SRVSVC_HANDLE ServerName,
    DWORD FileId,
    DWORD Level,
    LPFILE_INFO InfoStruct)
{
    if (Level != 2 && Level != 3) return ERROR_INVALID_LEVEL;
    return NERR_FileIdNotFound; /* no file is open (see NetrFileEnum) */
}


/* Function 11 */
NET_API_STATUS
__stdcall
NetrFileClose(
    SRVSVC_HANDLE ServerName,
    DWORD FileId)
{
    return NERR_FileIdNotFound; /* no file is open (see NetrFileEnum) */
}


/* Function 12 */
NET_API_STATUS
__stdcall
NetrSessionEnum(
    SRVSVC_HANDLE ServerName,
    WCHAR *ClientName,
    WCHAR *UserName,
    PSESSION_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    /* No file server runs on this system yet, so no client holds a session: an empty list */
    if (!InfoStruct) return ERROR_INVALID_PARAMETER;
    switch (InfoStruct->Level)
    {
    case 0:
        if (!InfoStruct->SessionInfo.Level0) return ERROR_INVALID_PARAMETER;
        InfoStruct->SessionInfo.Level0->EntriesRead = 0;
        InfoStruct->SessionInfo.Level0->Buffer = NULL;
        break;
    case 1:
        if (!InfoStruct->SessionInfo.Level1) return ERROR_INVALID_PARAMETER;
        InfoStruct->SessionInfo.Level1->EntriesRead = 0;
        InfoStruct->SessionInfo.Level1->Buffer = NULL;
        break;
    case 2:
        if (!InfoStruct->SessionInfo.Level2) return ERROR_INVALID_PARAMETER;
        InfoStruct->SessionInfo.Level2->EntriesRead = 0;
        InfoStruct->SessionInfo.Level2->Buffer = NULL;
        break;
    case 10:
        if (!InfoStruct->SessionInfo.Level10) return ERROR_INVALID_PARAMETER;
        InfoStruct->SessionInfo.Level10->EntriesRead = 0;
        InfoStruct->SessionInfo.Level10->Buffer = NULL;
        break;
    case 502:
        if (!InfoStruct->SessionInfo.Level502) return ERROR_INVALID_PARAMETER;
        InfoStruct->SessionInfo.Level502->EntriesRead = 0;
        InfoStruct->SessionInfo.Level502->Buffer = NULL;
        break;
    default:
        return ERROR_INVALID_LEVEL;
    }
    if (TotalEntries) *TotalEntries = 0;
    if (ResumeHandle) *ResumeHandle = 0;
    return NERR_Success;
}


/* Function 13 */
NET_API_STATUS
__stdcall
NetrSessionDel(
    SRVSVC_HANDLE ServerName,
    WCHAR *ClientName,
    WCHAR *UserName)
{
    return NERR_ClientNameNotFound; /* no client holds a session (see NetrSessionEnum) */
}


/* Functions 14-18, NetrShareAdd to NetrShareDel, are in share.c */


/* Function 21 */
NET_API_STATUS
__stdcall
NetrServerGetInfo(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSERVER_INFO InfoStruct)
{
    WCHAR szComputerName[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD dwComputerNameLength;
    LPSERVER_INFO_100 pInfo100 = NULL;
    LPSERVER_INFO_101 pInfo101 = NULL;
    LPSERVER_INFO_102 pInfo102 = NULL;
    OSVERSIONINFOW VersionInfo;

    TRACE("NetrServerGetInfo(%p %lu %p)\n",
          ServerName, Level, InfoStruct);

    dwComputerNameLength = MAX_COMPUTERNAME_LENGTH + 1;
    GetComputerNameW(szComputerName, &dwComputerNameLength);
    dwComputerNameLength++; /* include NULL terminator */

    VersionInfo.dwOSVersionInfoSize = sizeof(VersionInfo);
    GetVersionExW(&VersionInfo);

    switch (Level)
    {
        case 100:
            pInfo100 = midl_user_allocate(sizeof(SERVER_INFO_100));
            if (pInfo100 == NULL)
                return ERROR_NOT_ENOUGH_MEMORY;

            pInfo100->sv100_name = midl_user_allocate(dwComputerNameLength * sizeof(WCHAR));
            if (pInfo100->sv100_name == NULL)
            {
                midl_user_free(pInfo100);
                return ERROR_NOT_ENOUGH_MEMORY;
            }

            pInfo100->sv100_platform_id = PLATFORM_ID_NT;
            wcscpy(pInfo100->sv100_name, szComputerName);

            InfoStruct->ServerInfo100 = pInfo100;
            break;

        case 101:
            pInfo101 = midl_user_allocate(sizeof(SERVER_INFO_101));
            if (pInfo101 == NULL)
                return ERROR_NOT_ENOUGH_MEMORY;

            pInfo101->sv101_name = midl_user_allocate(dwComputerNameLength * sizeof(WCHAR));
            if (pInfo101->sv101_name == NULL)
            {
                midl_user_free(pInfo101);
                return ERROR_NOT_ENOUGH_MEMORY;
            }

            pInfo101->sv101_platform_id = PLATFORM_ID_NT;
            wcscpy(pInfo101->sv101_name, szComputerName);

            pInfo101->sv101_version_major = VersionInfo.dwMajorVersion;
            pInfo101->sv101_version_minor = VersionInfo.dwMinorVersion;
            pInfo101->sv101_type = dwServiceBits | SV_TYPE_NT;
            pInfo101->sv101_comment = NULL; /* FIXME */

            InfoStruct->ServerInfo101 = pInfo101;
            break;

        case 102:
            pInfo102 = midl_user_allocate(sizeof(SERVER_INFO_102));
            if (pInfo102 == NULL)
                return ERROR_NOT_ENOUGH_MEMORY;

            pInfo102->sv102_name = midl_user_allocate(dwComputerNameLength * sizeof(WCHAR));
            if (pInfo102->sv102_name == NULL)
            {
                midl_user_free(pInfo102);
                return ERROR_NOT_ENOUGH_MEMORY;
            }

            pInfo102->sv102_platform_id = PLATFORM_ID_NT;
            wcscpy(pInfo102->sv102_name, szComputerName);

            pInfo102->sv102_version_major = VersionInfo.dwMajorVersion;
            pInfo102->sv102_version_minor = VersionInfo.dwMinorVersion;
            pInfo102->sv102_type = dwServiceBits | SV_TYPE_NT;
            pInfo102->sv102_comment = NULL; /* FIXME */

            pInfo102->sv102_users = 0; /* FIXME */
            pInfo102->sv102_disc = 0; /* FIXME */
            pInfo102->sv102_hidden = SV_VISIBLE; /* FIXME */
            pInfo102->sv102_announce = 0; /* FIXME */
            pInfo102->sv102_anndelta = 0; /* FIXME */
            pInfo102->sv102_licenses = 0; /* FIXME */
            pInfo102->sv102_userpath = NULL; /* FIXME */

            InfoStruct->ServerInfo102 = pInfo102;
            break;

        default:
            FIXME("level %d unimplemented\n", Level);
            return ERROR_INVALID_LEVEL;
    }

    return NERR_Success;
}


/* Function 22 */
NET_API_STATUS
__stdcall
NetrServerSetInfo(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSERVER_INFO ServerInfo,
    DWORD *ParmErr)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 23 */
NET_API_STATUS
__stdcall
NetrServerDiskEnum(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    DISK_ENUM_CONTAINER *DiskInfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 24 */
NET_API_STATUS
__stdcall
NetrServerStatisticsGet(
    SRVSVC_HANDLE ServerName,
    WCHAR *Service,
    DWORD Level,
    DWORD Options,
    LPSTAT_SERVER_0 *InfoStruct)
{
    SYSTEM_TIMEOFDAY_INFORMATION TimeOfDayInfo;
    PSTAT_SERVER_0 pStatBuffer = NULL;
    NTSTATUS Status;

    TRACE("NetrServerStatisticsGet(%p %p %lu 0x%lx %p)\n",
          ServerName, Service, Level, Options, InfoStruct);

    if (Level != 0)
        return ERROR_INVALID_LEVEL;

    if (Options != 0)
        return ERROR_INVALID_PARAMETER;

    pStatBuffer = midl_user_allocate(sizeof(STAT_SERVER_0));
    if (pStatBuffer == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    ZeroMemory(pStatBuffer, sizeof(STAT_SERVER_0));

    /* Query the boot time */
    Status = NtQuerySystemInformation(SystemTimeOfDayInformation,
                                      &TimeOfDayInfo,
                                      sizeof(TimeOfDayInfo),
                                      NULL);
    if (NT_SUCCESS(Status))
    {
        ULONG Seconds = 0;
        if (RtlTimeToSecondsSince1970(&TimeOfDayInfo.BootTime, &Seconds))
        {
            pStatBuffer->sts0_start = Seconds;
        }
    }

    // FIXME: Return the actual statistcs data!

    *InfoStruct = pStatBuffer;

    return NERR_Success;
}


/* Function 25 */
NET_API_STATUS
__stdcall
NetrServerTransportAdd(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSERVER_TRANSPORT_INFO_0 Buffer)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 26 */
NET_API_STATUS
__stdcall
NetrServerTransportEnum(
    SRVSVC_HANDLE ServerName,
    LPSERVER_XPORT_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    PWKSTA_TRANSPORT_INFO_0 Transports = NULL;
    PSERVER_XPORT_INFO_0_CONTAINER Container;
    PSERVER_TRANSPORT_INFO_0 Entries = NULL;
    DWORD Read = 0, Total = 0, i;
    NET_API_STATUS Status;

    TRACE("NetrServerTransportEnum(%p %p %lu %p %p)\n",
          ServerName, InfoStruct, PreferedMaximumLength, TotalEntries, ResumeHandle);

    if (!SrvsvcCallerIsAuthenticated())
        return ERROR_ACCESS_DENIED;

    if (InfoStruct == NULL || TotalEntries == NULL)
        return ERROR_INVALID_PARAMETER;

    /* Level 0 is what net.exe and the netapi32 wrapper ask for; the others are not provided yet. */
    if (InfoStruct->Level != 0)
        return ERROR_INVALID_LEVEL;

    Container = InfoStruct->XportInfo.Level0;
    if (Container == NULL)
        return ERROR_INVALID_PARAMETER;

    /* The transports are the NetBIOS adapters, the same list the workstation side reports.
     * Stopgap: Windows takes this list from srv.sys; here it comes from the workstation
     * enumeration in netapi32, which fails if that cannot run. */
    Status = NetWkstaTransportEnum(NULL, 0, (LPBYTE *)&Transports, MAX_PREFERRED_LENGTH,
                                   &Read, &Total, NULL);
    if (Status == ERROR_NETWORK_UNREACHABLE)
    {
        /* No adapter: an empty list, not a failure. */
        Read = 0;
        Total = 0;
        Status = NERR_Success;
    }
    if (Status != NERR_Success && Status != ERROR_MORE_DATA)
        return Status;

    if (Read != 0)
    {
        WCHAR szName[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD dwLength = ARRAYSIZE(szName);
        BOOL NameOk;

        Entries = midl_user_allocate(Read * sizeof(SERVER_TRANSPORT_INFO_0));
        if (Entries == NULL)
        {
            NetApiBufferFree(Transports);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        ZeroMemory(Entries, Read * sizeof(SERVER_TRANSPORT_INFO_0));
        NameOk = GetComputerNameW(szName, &dwLength);

        for (i = 0; i < Read; i++)
        {
            Entries[i].svti0_numberofvcs = Transports[i].wkti0_number_of_vcs;
            Entries[i].svti0_transportname = SrvsvcDupString(Transports[i].wkti0_transport_name);
            Entries[i].svti0_networkaddress = SrvsvcDupString(Transports[i].wkti0_transport_address);

            /* As on Windows: the 16-byte NetBIOS server name, upper case, space padded, 0x20 suffix. */
            Entries[i].svti0_transportaddress = midl_user_allocate(16);
            if (Entries[i].svti0_transportaddress != NULL)
            {
                DWORD j;

                memset(Entries[i].svti0_transportaddress, ' ', 16);
                if (NameOk)
                {
                    for (j = 0; j < dwLength && j < 15; j++)
                    {
                        WCHAR ch = szName[j];

                        Entries[i].svti0_transportaddress[j] =
                            (ch >= L'a' && ch <= L'z') ? (unsigned char)(ch - L'a' + L'A') :
                            (ch < 0x80) ? (unsigned char)ch : '?';
                    }
                }
                Entries[i].svti0_transportaddresslength = 16;
            }

            if (Entries[i].svti0_transportname == NULL ||
                Entries[i].svti0_networkaddress == NULL ||
                Entries[i].svti0_transportaddress == NULL)
            {
                /* Out of memory: do not return a half-filled entry. Free what was copied. */
                DWORD k;

                for (k = 0; k <= i; k++)
                {
                    if (Entries[k].svti0_transportname) midl_user_free(Entries[k].svti0_transportname);
                    if (Entries[k].svti0_networkaddress) midl_user_free(Entries[k].svti0_networkaddress);
                    if (Entries[k].svti0_transportaddress) midl_user_free(Entries[k].svti0_transportaddress);
                }
                midl_user_free(Entries);
                NetApiBufferFree(Transports);
                return ERROR_NOT_ENOUGH_MEMORY;
            }
        }
    }

    NetApiBufferFree(Transports);

    Container->EntriesRead = Read;
    Container->Buffer = Entries;
    *TotalEntries = Read;
    if (ResumeHandle != NULL)
        *ResumeHandle = 0;

    return NERR_Success;
}


/* Function 27 */
NET_API_STATUS
__stdcall
NetrServerTransportDel(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSERVER_TRANSPORT_INFO_0 Buffer)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 28 */
NET_API_STATUS
__stdcall
NetrRemoteTOD(
    SRVSVC_HANDLE ServerName,
    LPTIME_OF_DAY_INFO *BufferPtr)
{
    SYSTEMTIME SystemTime;
    LARGE_INTEGER Time;
    TIME_ZONE_INFORMATION TimeZoneInfo;
    DWORD TimeZoneId;
    LPTIME_OF_DAY_INFO lpTod;

    TRACE("NetrRemoteTOD(%p %p)\n", ServerName, BufferPtr);

    *BufferPtr = midl_user_allocate(sizeof(TIME_OF_DAY_INFO));
    if (*BufferPtr == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    lpTod = *BufferPtr;

    /* Set the seconds since 1970 */
    NtQuerySystemTime(&Time);
    RtlTimeToSecondsSince1970(&Time,
                              &lpTod->tod_elapsedt);

    /* Set the tick count */
    lpTod->tod_msecs = GetTickCount();

    /* Set the timezone */
    TimeZoneId = GetTimeZoneInformation(&TimeZoneInfo);

    switch (TimeZoneId)
    {
        case TIME_ZONE_ID_UNKNOWN:
            lpTod->tod_timezone = TimeZoneInfo.Bias;
            break;

        case TIME_ZONE_ID_STANDARD:
            lpTod->tod_timezone = TimeZoneInfo.Bias + TimeZoneInfo.StandardBias;
            break;

        case TIME_ZONE_ID_DAYLIGHT:
            lpTod->tod_timezone = TimeZoneInfo.Bias + TimeZoneInfo.DaylightBias;
            break;

        default:
            lpTod->tod_timezone = 0;
    }

    /* Set the ??? */
    lpTod->tod_tinterval = 310;

    /* Set the date and time */
    GetSystemTime(&SystemTime);
    lpTod->tod_hours = SystemTime.wHour;
    lpTod->tod_mins = SystemTime.wMinute;
    lpTod->tod_secs = SystemTime.wSecond;
    lpTod->tod_hunds = SystemTime.wMilliseconds / 10;
    lpTod->tod_day = SystemTime.wDay;
    lpTod->tod_month = SystemTime.wMonth;
    lpTod->tod_year = SystemTime.wYear;
    lpTod->tod_weekday = SystemTime.wDayOfWeek;

    return NERR_Success;
}


/* Function 29 - Not used on wire */
NET_API_STATUS
__stdcall
NetrServerSetServiceBits(
    SRVSVC_HANDLE ServerName,
    WCHAR *Transport,
    DWORD ServiceBits,
    DWORD UpdateImmediately)
{
    FIXME("NetrServerSetServiceBits(%p %s %lx %lu)\n",
          ServerName, debugstr_w(Transport), ServiceBits, UpdateImmediately);

    /* FIXME: Support Transport */
    /* FIXME: Support UpdateImmdiately */

    dwServiceBits = ServiceBits;

    return NERR_Success;
}


/* Function 30 */
NET_API_STATUS
__stdcall
NetprPathType(
    SRVSVC_HANDLE ServerName,
    WCHAR *PathName,
    DWORD *PathType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 31 */
NET_API_STATUS
__stdcall
NetprPathCanonicalize(
    SRVSVC_HANDLE ServerName,
    WCHAR *PathName,
    unsigned char *Outbuf,
    DWORD OutbufLen,
    WCHAR *Prefix,
    DWORD *PathType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 32 */
long
__stdcall
NetprPathCompare(
    SRVSVC_HANDLE ServerName,
    WCHAR *PathName1,
    WCHAR *PathName2,
    DWORD PathType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 33 */
NET_API_STATUS
__stdcall
NetprNameValidate(
    SRVSVC_HANDLE ServerName,
    WCHAR * Name,
    DWORD NameType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 34 */
NET_API_STATUS
__stdcall
NetprNameCanonicalize(
    SRVSVC_HANDLE ServerName,
    WCHAR *Name,
    WCHAR *Outbuf,
    DWORD OutbufLen,
    DWORD NameType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 35 */
long
__stdcall
NetprNameCompare(
    SRVSVC_HANDLE ServerName,
    WCHAR *Name1,
    WCHAR *Name2,
    DWORD NameType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 37 */
NET_API_STATUS
__stdcall
NetrShareDelStart(
    SRVSVC_HANDLE ServerName,
    WCHAR *NetName,
    DWORD Reserved,
    PSHARE_DEL_HANDLE ContextHandle)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 38 */
NET_API_STATUS
__stdcall
NetrShareDelCommit(
    PSHARE_DEL_HANDLE ContextHandle)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 39 */
DWORD
__stdcall
NetrpGetFileSecurity(
    SRVSVC_HANDLE ServerName,
    WCHAR *ShareName,
    WCHAR *lpFileName,
    SECURITY_INFORMATION RequestedInformation,
    PADT_SECURITY_DESCRIPTOR *SecurityDescriptor)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 40 */
DWORD
__stdcall
NetrpSetFileSecurity(
    SRVSVC_HANDLE ServerName,
    WCHAR *ShareName,
    WCHAR *lpFileName,
    SECURITY_INFORMATION SecurityInformation,
    PADT_SECURITY_DESCRIPTOR SecurityDescriptor)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 41 */
NET_API_STATUS
__stdcall
NetrServerTransportAddEx(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPTRANSPORT_INFO Buffer)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 42 - Not used on wire */
NET_API_STATUS
__stdcall
NetrServerSetServiceBitsEx(
    SRVSVC_HANDLE ServerName,
    WCHAR *EmulatedServer,
    WCHAR *Transport,
    DWORD ServiceBitsOfInterest,
    DWORD ServiceBits,
    DWORD UpdateImmediately)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 43 */
NET_API_STATUS
__stdcall
NetrDfsGetVersion(
    SRVSVC_HANDLE ServerName,
    DWORD *Version)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 44 */
NET_API_STATUS
__stdcall
NetrDfsCreateLocalPartition(
    SRVSVC_HANDLE ServerName,
    WCHAR *ShareName,
    GUID *EntryUid,
    WCHAR *EntryPrefix,
    WCHAR *ShortName,
    LPNET_DFS_ENTRY_ID_CONTAINER RelationInfo,
    int Force)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 45 */
NET_API_STATUS
__stdcall
NetrDfsDeleteLocalPartition(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 46 */
NET_API_STATUS
__stdcall
NetrDfsSetLocalVolumeState(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix,
    unsigned long State)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 47 - Not used on wire */
NET_API_STATUS
__stdcall
NetrDfsSetServerInfo(void)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 48 */
NET_API_STATUS
__stdcall
NetrDfsCreateExitPoint(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix,
    unsigned long Type,
    DWORD ShortPrefixLen,
    WCHAR *ShortPrefix)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 49 */
NET_API_STATUS
__stdcall
NetrDfsDeleteExitPoint(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix,
    unsigned long Type)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 50 */
NET_API_STATUS
__stdcall
NetrDfsModifyPrefix(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 51 */
NET_API_STATUS
__stdcall
NetrDfsFixLocalVolume(
    SRVSVC_HANDLE ServerName,
    WCHAR *VolumeName,
    unsigned long EntryType,
    unsigned long ServiceType,
    WCHAR *StgId,
    GUID *EntryUid,
    WCHAR *EntryPrefix,
    LPNET_DFS_ENTRY_ID_CONTAINER RelationInfo,
    unsigned long CreateDisposition)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 52 */
NET_API_STATUS
__stdcall
NetrDfsManagerReportSiteInfo(
    SRVSVC_HANDLE ServerName,
    LPDFS_SITELIST_INFO *ppSiteInfo)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 53 */
NET_API_STATUS
__stdcall
NetrServerTransportDelEx(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPTRANSPORT_INFO Buffer)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}

/* EOF */
