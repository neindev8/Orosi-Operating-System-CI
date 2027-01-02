/*
 * PROJECT:     LiberNT WFP user-mode client
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform management API
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winioctl.h>
#include <rpc.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#define NTOS_MODE_USER
#include <ndk/iofuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/rtlfuncs.h>
#include <fwpmu.h>
#include <drivers/wfp/wfpioctl.h>
#include <drivers/wfp/wfpcontext.h>
#include <drivers/wfp/wfpfilter.h>
#include <drivers/wfp/wfpmgmt.h>

#define WFP_MAX_FILTER_BYTES (1024UL * 1024)
#define FWP_FACILITY_STATUS 0xC0220000
#define FWP_FACILITY_ERROR  0x80320000

static
DWORD
WfpControlWithSize(
    _In_ HANDLE EngineHandle,
    _In_ ULONG ControlCode,
    _In_reads_bytes_opt_(InputLength) PVOID Input,
    _In_ ULONG InputLength,
    _Out_writes_bytes_opt_(OutputLength) PVOID Output,
    _In_ ULONG OutputLength,
    _Out_opt_ PULONG_PTR Returned)
{
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;

    Status = NtDeviceIoControlFile(EngineHandle,
                                   NULL,
                                   NULL,
                                   NULL,
                                   &IoStatus,
                                   ControlCode,
                                   Input,
                                   InputLength,
                                   Output,
                                   OutputLength);
    if (Status == STATUS_PENDING)
    {
        Status = NtWaitForSingleObject(EngineHandle, FALSE, NULL);
        if (NT_SUCCESS(Status))
        {
            Status = IoStatus.Status;
        }
    }

    if (NT_SUCCESS(Status))
    {
        if (Returned)
            *Returned = IoStatus.Information;
        return ERROR_SUCCESS;
    }
    if (((ULONG)Status & 0xFFFF0000) == FWP_FACILITY_STATUS)
    {
        return FWP_FACILITY_ERROR | ((ULONG)Status & 0xFFFF);
    }
    return RtlNtStatusToDosError(Status);
}

static
DWORD
WfpControl(
    _In_ HANDLE EngineHandle,
    _In_ ULONG ControlCode,
    _In_reads_bytes_opt_(InputLength) PVOID Input,
    _In_ ULONG InputLength,
    _Out_writes_bytes_opt_(OutputLength) PVOID Output,
    _In_ ULONG OutputLength)
{
    return WfpControlWithSize(EngineHandle, ControlCode, Input, InputLength, Output, OutputLength, NULL);
}

static DWORD
WfpAddObject(HANDLE Engine, DWORD Code, PVOID Object, ULONG Size,
             const FWPM_DISPLAY_DATA0 *Display, PCWSTR Service, const FWP_BYTE_BLOB *Data,
             ULONG OutputLength)
{
    WFP_IOCTL_ADD *Add;
    ULONG Bytes;
    DWORD Error;

    if (!Display->name && !Display->description && !Service && !Data->size)
        return WfpControl(Engine, Code, Object, Size, OutputLength ? Object : NULL, OutputLength);
    if (Size > WFP_MAX_FILTER_BYTES)
        return FWP_E_OUT_OF_BOUNDS;
    Add = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Add) + Size + WFP_QUERY_MAX_BYTES);
    if (!Add)
        return ERROR_NOT_ENOUGH_MEMORY;
    Add->Code = Code;
    Add->ObjectBytes = Size;
    CopyMemory(Add + 1, Object, Size);
    if (WfpPackFields((BYTE *)(Add + 1) + Size, WFP_QUERY_MAX_BYTES, Add->StringBytes,
                      &Add->DataBytes, Display, Service, Data, &Bytes))
        Error = WfpControl(Engine, IOCTL_WFP_ADD_WITH_DATA, Add, sizeof(*Add) + Size + Bytes,
                           OutputLength ? Object : NULL, OutputLength);
    else
        Error = ERROR_INVALID_PARAMETER;
    HeapFree(GetProcessHeap(), 0, Add);
    return Error;
}

static
VOID
WfpEncodeObject(
    _Out_ PWFP_IOCTL_OBJECT Object,
    _In_ const GUID *Key,
    _In_opt_ const GUID *ProviderKey,
    _In_opt_ const GUID *LayerKey,
    _In_ ULONG Flags,
    _In_ USHORT Weight)
{
    ZeroMemory(Object, sizeof(*Object));
    Object->Key = *Key;
    Object->Flags = Flags;
    Object->Weight = Weight;
    if (ProviderKey != NULL)
    {
        Object->HasProvider = TRUE;
        Object->ProviderKey = *ProviderKey;
    }
    if (LayerKey != NULL)
    {
        Object->LayerKey = *LayerKey;
    }
}

void
WINAPI
FwpmFreeMemory0(
    _Inout_ void **p)
{
    if (p != NULL && *p != NULL)
    {
        HeapFree(GetProcessHeap(), 0, *p);
        *p = NULL;
    }
}

DWORD
WINAPI
FwpmEngineOpen0(
    _In_opt_ const wchar_t *serverName,
    _In_ UINT32 authnService,
    _In_opt_ SEC_WINNT_AUTH_IDENTITY_W *authIdentity,
    _In_opt_ const FWPM_SESSION0 *session,
    _Out_ HANDLE *engineHandle)
{
    WFP_IOCTL_OPEN Open;
    HANDLE Handle;
    DWORD Error;

    if (engineHandle == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    *engineHandle = NULL;
    if (serverName != NULL || authIdentity != NULL ||
        (authnService != RPC_C_AUTHN_WINNT && authnService != RPC_C_AUTHN_DEFAULT))
    {
        return RPC_S_CANNOT_SUPPORT;
    }

    Handle = CreateFileW(WFP_ENGINE_WIN32_NAME,
                         GENERIC_READ | GENERIC_WRITE,
                         0,
                         NULL,
                         OPEN_EXISTING,
                         0,
                         NULL);
    if (Handle == INVALID_HANDLE_VALUE)
    {
        return GetLastError();
    }

    Open.Flags = session != NULL ? session->flags : 0;
    Open.TransactionTimeout = session != NULL ? session->txnWaitTimeoutInMSec : 0;
    Error = WfpControl(Handle, IOCTL_WFP_OPEN, &Open, sizeof(Open), NULL, 0);
    if (Error != ERROR_SUCCESS)
    {
        CloseHandle(Handle);
        return Error;
    }

    *engineHandle = Handle;
    return ERROR_SUCCESS;
}

DWORD
WINAPI
FwpmEngineClose0(
    _Inout_ HANDLE engineHandle)
{
    return CloseHandle(engineHandle) ? ERROR_SUCCESS : GetLastError();
}

DWORD
WINAPI
FwpmTransactionBegin0(
    _In_ HANDLE engineHandle,
    _In_ UINT32 flags)
{
    ULONG Flags = flags;

    return WfpControl(engineHandle, IOCTL_WFP_TRANSACTION_BEGIN, &Flags, sizeof(Flags), NULL, 0);
}

DWORD
WINAPI
FwpmTransactionCommit0(
    _In_ HANDLE engineHandle)
{
    return WfpControl(engineHandle, IOCTL_WFP_TRANSACTION_COMMIT, NULL, 0, NULL, 0);
}

DWORD
WINAPI
FwpmTransactionAbort0(
    _In_ HANDLE engineHandle)
{
    return WfpControl(engineHandle, IOCTL_WFP_TRANSACTION_ABORT, NULL, 0, NULL, 0);
}

DWORD
WINAPI
FwpmProviderAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_PROVIDER0 *provider,
    _In_opt_ PSECURITY_DESCRIPTOR sd)
{
    WFP_IOCTL_OBJECT Object;

    if (sd != NULL)
        return ERROR_NOT_SUPPORTED;

    if (provider == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    WfpEncodeObject(&Object, &provider->providerKey, NULL, NULL, provider->flags, 0);
    return WfpAddObject(engineHandle, IOCTL_WFP_PROVIDER_ADD, &Object, sizeof(Object),
                        &provider->displayData, provider->serviceName, &provider->providerData, 0);
}

DWORD
WINAPI
FwpmProviderDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key)
{
    WFP_IOCTL_OBJECT Object;

    if (key == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    WfpEncodeObject(&Object, key, NULL, NULL, 0, 0);
    return WfpControl(engineHandle, IOCTL_WFP_PROVIDER_DELETE, &Object, sizeof(Object), NULL, 0);
}

DWORD
WINAPI
FwpmSubLayerAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_SUBLAYER0 *subLayer,
    _In_opt_ PSECURITY_DESCRIPTOR sd)
{
    WFP_IOCTL_OBJECT Object;

    if (sd != NULL)
        return ERROR_NOT_SUPPORTED;

    if (subLayer == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    WfpEncodeObject(&Object, &subLayer->subLayerKey, subLayer->providerKey, NULL, subLayer->flags, subLayer->weight);
    return WfpAddObject(engineHandle, IOCTL_WFP_SUBLAYER_ADD, &Object, sizeof(Object),
                        &subLayer->displayData, NULL, &subLayer->providerData, 0);
}

DWORD
WINAPI
FwpmSubLayerDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key)
{
    WFP_IOCTL_OBJECT Object;

    if (key == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    WfpEncodeObject(&Object, key, NULL, NULL, 0, 0);
    return WfpControl(engineHandle, IOCTL_WFP_SUBLAYER_DELETE, &Object, sizeof(Object), NULL, 0);
}

typedef union _WFP_QUERY_OBJECT
{
    FWPM_PROVIDER0 Provider;
    FWPM_SUBLAYER0 SubLayer;
    FWPM_CALLOUT0 Callout;
    FWPM_FILTER0 Filter;
} WFP_QUERY_OBJECT;

static DWORD
WfpDecodeObject(DWORD Code, PWFP_IOCTL_QUERY_RESULT Result, ULONG_PTR Returned,
                WFP_QUERY_OBJECT *Object)
{
    FWP_BYTE_BLOB *Data;
    PWSTR Strings[3] = {NULL};
    BOOL Callout = Code == IOCTL_WFP_CALLOUT_GET_KEY || Code == IOCTL_WFP_CALLOUT_GET_ID;
    DWORD Used = Callout ? sizeof(WFP_IOCTL_CALLOUT_RESULT) : sizeof(*Result);
    FWP_BYTE_BLOB Blob;

    if (Returned < Used || Returned > WFP_QUERY_MAX_BYTES || Result->HasProvider > 1)
        return ERROR_INVALID_DATA;
    if (!WfpReadFields((BYTE *)Result + Used, (ULONG)Returned - Used, Result->StringBytes,
                       Result->DataBytes, Strings, &Blob))
        return ERROR_INVALID_DATA;

    if (Callout)
    {
        WFP_IOCTL_CALLOUT_RESULT *Wire = (WFP_IOCTL_CALLOUT_RESULT *)Result;
        Object->Callout.calloutKey = Result->Key;
        Object->Callout.flags = Result->Flags;
        Object->Callout.displayData.name = Strings[0];
        Object->Callout.displayData.description = Strings[1];
        Object->Callout.applicableLayer = Wire->Layer;
        Object->Callout.calloutId = Wire->Id;
        if (Result->HasProvider)
            Object->Callout.providerKey = &Result->ProviderKey;
        Data = &Object->Callout.providerData;
    }
    else if (Code == IOCTL_WFP_PROVIDER_GET_KEY)
    {
        Object->Provider.providerKey = Result->Key;
        Object->Provider.flags = Result->Flags;
        Object->Provider.displayData.name = Strings[0];
        Object->Provider.displayData.description = Strings[1];
        Object->Provider.serviceName = Strings[2];
        Data = &Object->Provider.providerData;
    }
    else
    {
        Object->SubLayer.subLayerKey = Result->Key;
        Object->SubLayer.flags = Result->Flags;
        Object->SubLayer.weight = Result->Weight;
        Object->SubLayer.displayData.name = Strings[0];
        Object->SubLayer.displayData.description = Strings[1];
        if (Result->HasProvider)
            Object->SubLayer.providerKey = &Result->ProviderKey;
        Data = &Object->SubLayer.providerData;
    }
    *Data = Blob;
    return ERROR_SUCCESS;
}

static DWORD
WfpUnpackFilter(WFP_IOCTL_FILTER_RESULT *Wire, ULONG_PTR Length, FWPM_FILTER0 *Filter, BYTE *Storage)
{
    WFP_QUERY_OBJECT Metadata = {0};
    ULONG Offset = FIELD_OFFSET(WFP_IOCTL_FILTER_RESULT, Filter);
    ULONG Fixed = FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions);
    FWPM_FILTER_CONDITION0 *Conditions = NULL;
    PWFP_SCRATCH Scratch = NULL;
    DWORD Error;

    if (Length < Offset + Fixed || Length > WFP_QUERY_MAX_BYTES || Wire->FilterBytes < Fixed ||
        Wire->FilterBytes > Length - Offset || (Wire->FilterBytes & 7) || !Wire->Id ||
        Wire->Filter.ConditionCount > (Wire->FilterBytes - Fixed) / sizeof(WFP_IOCTL_CONDITION) ||
        Wire->Filter.WeightType != FWP_UINT64)
        return ERROR_INVALID_DATA;
    Offset += Wire->FilterBytes;
    Error = WfpDecodeObject(IOCTL_WFP_PROVIDER_GET_KEY, (PWFP_IOCTL_QUERY_RESULT)((BYTE *)Wire + Offset),
                            Length - Offset, &Metadata);
    if (Error)
        return Error;
    if (Wire->Filter.ConditionCount)
    {
        Conditions = (FWPM_FILTER_CONDITION0 *)Storage;
        Scratch = (PWFP_SCRATCH)(Conditions + Wire->Filter.ConditionCount);
    }
    if (!NT_SUCCESS(WfpDecodeFilter(&Wire->Filter, Wire->FilterBytes, Conditions, Scratch, Filter)))
        return ERROR_INVALID_DATA;
    Filter->displayData = Metadata.Provider.displayData;
    Filter->providerData = Metadata.Provider.providerData;
    Filter->filterId = Wire->Id;
    Filter->effectiveWeight = Filter->weight;
    return ERROR_SUCCESS;
}

#define WFP_FILTER_STORAGE ((WFP_QUERY_MAX_BYTES / sizeof(WFP_IOCTL_CONDITION)) * \
                            (sizeof(FWPM_FILTER_CONDITION0) + sizeof(WFP_SCRATCH)))

static DWORD
WfpGetFilter(HANDLE Engine, DWORD Code, void *Key, FWPM_FILTER0 **Output)
{
    FWPM_FILTER0 *Filter;
    WFP_IOCTL_FILTER_RESULT *Wire;
    DWORD Error;
    ULONG_PTR Bytes;
    BOOL ById = Code == IOCTL_WFP_FILTER_GET_ID;

    if (!Output)
        return ERROR_INVALID_PARAMETER;
    *Output = NULL;
    if (!Key)
        return ERROR_INVALID_PARAMETER;
    Filter = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Filter) + WFP_QUERY_MAX_BYTES + WFP_FILTER_STORAGE);
    if (!Filter)
        return ERROR_NOT_ENOUGH_MEMORY;
    Wire = (WFP_IOCTL_FILTER_RESULT *)(Filter + 1);
    Error = WfpControlWithSize(Engine, Code, Key, ById ? sizeof(UINT64) : sizeof(GUID),
                               Wire, WFP_QUERY_MAX_BYTES, &Bytes);
    if (!Error)
        Error = WfpUnpackFilter(Wire, Bytes, Filter, (BYTE *)Wire + WFP_QUERY_MAX_BYTES);
    if (!Error && (ById ? Filter->filterId != *(UINT64 *)Key :
                   !InlineIsEqualGUID(&Filter->filterKey, (GUID *)Key)))
        Error = ERROR_INVALID_DATA;
    if (Error)
        HeapFree(GetProcessHeap(), 0, Filter);
    else
        *Output = Filter;
    return Error;
}

static DWORD
WfpQueryObject(HANDLE Engine, DWORD Code, const void *Key, void **Output)
{
    WFP_QUERY_OBJECT *Object;
    PWFP_IOCTL_QUERY_RESULT Result;
    DWORD Error;
    ULONG_PTR Returned;

    if (!Output)
        return ERROR_INVALID_PARAMETER;
    *Output = NULL;
    if (!Key)
        return ERROR_INVALID_PARAMETER;
    Object = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Object) + WFP_QUERY_MAX_BYTES);
    if (!Object)
        return ERROR_NOT_ENOUGH_MEMORY;
    Result = (PWFP_IOCTL_QUERY_RESULT)(Object + 1);
    Error = WfpControlWithSize(Engine, Code, (void *)Key,
                               Code == IOCTL_WFP_CALLOUT_GET_ID ? sizeof(UINT32) : sizeof(GUID),
                               Result, WFP_QUERY_MAX_BYTES, &Returned);
    if (!Error)
        Error = WfpDecodeObject(Code, Result, Returned, Object);
    if (!Error && (Code == IOCTL_WFP_CALLOUT_GET_ID ?
                   Object->Callout.calloutId != *(const UINT32 *)Key :
                   !InlineIsEqualGUID((const GUID *)Key, &Result->Key)))
        Error = ERROR_INVALID_DATA;
    if (!Error)
        *Output = Object;
    else
        HeapFree(GetProcessHeap(), 0, Object);
    return Error;
}

static DWORD
WfpRequestCursor(HANDLE Engine, void *Input, DWORD Size, HANDLE *Handle)
{
    UINT64 Id = 0;
    ULONG_PTR Returned;
    DWORD Error;

    Error = WfpControlWithSize(Engine, IOCTL_WFP_ENUM_OPEN, Input, Size, &Id, sizeof(Id), &Returned);
    if (Error)
        return Error;
    if (Returned != sizeof(Id) || !Id || (UINT64)(ULONG_PTR)Id != Id)
        return ERROR_INVALID_DATA;
    *Handle = (HANDLE)(ULONG_PTR)Id;
    return ERROR_SUCCESS;
}

static DWORD
WfpOpenCursor(HANDLE Engine, DWORD Kind, const GUID *Provider, const GUID *Layer, HANDLE *Handle)
{
    WFP_IOCTL_CALLOUT_OPEN Open = {0};

    if (!Handle)
        return ERROR_INVALID_PARAMETER;
    *Handle = NULL;
    Open.Cursor.Kind = Kind;
    if (Provider)
    {
        Open.Cursor.HasProvider = TRUE;
        Open.Cursor.Provider = *Provider;
    }
    if (Layer)
        Open.Layer = *Layer;
    return WfpRequestCursor(Engine, &Open,
                            Kind == IOCTL_WFP_CALLOUT_GET_KEY ? sizeof(Open) : sizeof(Open.Cursor), Handle);
}

static DWORD
WfpCloseCursor(HANDLE Engine, DWORD Kind, HANDLE Handle)
{
    WFP_IOCTL_CURSOR Cursor = {0};
    Cursor.Kind = Kind;
    Cursor.Id = (ULONG_PTR)Handle;
    return WfpControl(Engine, IOCTL_WFP_ENUM_CLOSE, &Cursor, sizeof(Cursor), NULL, 0);
}

static SIZE_T
WfpFilterStorageBytes(const WFP_IOCTL_FILTER_RESULT *Wire, ULONG Length)
{
    ULONG Fixed = FIELD_OFFSET(WFP_IOCTL_FILTER_RESULT, Filter) + FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions);
    SIZE_T Conditions;

    /* WfpUnpackFilter refuses more conditions than the entry can carry */
    if (Length < Fixed)
        return 0;
    Conditions = min(Wire->Filter.ConditionCount, (Length - Fixed) / sizeof(WFP_IOCTL_CONDITION));
    return (Conditions * (sizeof(FWPM_FILTER_CONDITION0) + sizeof(WFP_SCRATCH)) + 7) & ~(SIZE_T)7;
}

/* The engine hands out at most WFP_ENUM_PAGE_LIMIT entries per
 * IOCTL_WFP_ENUM_NEXT, while callers may ask for any number (0xFFFFFFFF
 * for all of them). Fetch page after page until Requested entries arrived
 * or a page came back short, keeping the raw entries, then decode them
 * all into the one block the caller frees with FwpmFreeMemory0. */
static DWORD
WfpNextObjects(HANDLE Engine, DWORD Kind, HANDLE Handle, UINT32 Requested,
               void ***Entries, UINT32 *Count)
{
    WFP_IOCTL_CURSOR Cursor = {0};
    WFP_IOCTL_PAGE *Page;
    WFP_QUERY_OBJECT *Objects;
    ULONG *Lengths = NULL;
    BYTE *Raw = NULL, *Data, *Storage;
    void **Block = NULL, *Grown;
    SIZE_T RawBytes = 0, StorageBytes = 0, Pointers, Decoded, Bytes;
    UINT32 Received = 0, Ask, Index;
    DWORD Error, Size, Offset, Length;
    ULONG_PTR Returned;
    BOOL Filters = Kind == IOCTL_WFP_FILTER_GET_KEY;

    if (!Count || !Entries)
        return ERROR_INVALID_PARAMETER;
    *Count = 0;
    *Entries = NULL;
    Page = HeapAlloc(GetProcessHeap(), 0, sizeof(*Page) + min(Requested, WFP_ENUM_PAGE_LIMIT) * WFP_QUERY_MAX_BYTES);
    if (!Page)
        return ERROR_NOT_ENOUGH_MEMORY;
    Cursor.Kind = Kind;
    Cursor.Id = (ULONG_PTR)Handle;
    do
    {
        Ask = min(Requested - Received, WFP_ENUM_PAGE_LIMIT);
        Cursor.Requested = Ask;
        Size = sizeof(*Page) + Ask * WFP_QUERY_MAX_BYTES;
        Error = WfpControlWithSize(Engine, IOCTL_WFP_ENUM_NEXT, &Cursor, sizeof(Cursor), Page, Size, &Returned);
        if (Error)
            goto Exit;
        Error = ERROR_INVALID_DATA;
        if (Returned < sizeof(*Page) || Returned > Size || Page->Count > Ask)
            goto Exit;
        Offset = sizeof(*Page);
        for (Index = 0; Index < Page->Count; Index++)
        {
            Length = Page->Length[Index];
            if (!Length || Length > WFP_QUERY_MAX_BYTES || ((Length + 7) & ~7u) > Returned - Offset)
                goto Exit;
            Offset += (Length + 7) & ~7u;
        }
        if (Offset != Returned)
            goto Exit;
        if (!Page->Count)
            break;
        Error = ERROR_NOT_ENOUGH_MEMORY;
        Bytes = (SIZE_T)(Received + Page->Count) * sizeof(*Lengths);
        Grown = Lengths ? HeapReAlloc(GetProcessHeap(), 0, Lengths, Bytes) : HeapAlloc(GetProcessHeap(), 0, Bytes);
        if (!Grown)
            goto Exit;
        Lengths = Grown;
        Bytes = RawBytes + (Returned - sizeof(*Page));
        Grown = Raw ? HeapReAlloc(GetProcessHeap(), 0, Raw, Bytes) : HeapAlloc(GetProcessHeap(), 0, Bytes);
        if (!Grown)
            goto Exit;
        Raw = Grown;
        CopyMemory(Lengths + Received, Page->Length, Page->Count * sizeof(*Lengths));
        CopyMemory(Raw + RawBytes, (BYTE *)Page + sizeof(*Page), Returned - sizeof(*Page));
        RawBytes = Bytes;
        Received += Page->Count;
    } while (Received < Requested && Page->Count == Ask);

    Error = ERROR_SUCCESS;
    if (!Received)
        goto Exit;
    Error = ERROR_NOT_ENOUGH_MEMORY;
    for (Index = 0, Data = Raw; Filters && Index < Received; Data += (Lengths[Index++] + 7) & ~7u)
    {
        Bytes = WfpFilterStorageBytes((WFP_IOCTL_FILTER_RESULT *)Data, Lengths[Index]);
        if (Bytes > MAXSIZE_T - 16 - RawBytes - StorageBytes)
            goto Exit;
        StorageBytes += Bytes;
    }
    if (Received > (MAXSIZE_T - RawBytes - StorageBytes - 16) / (sizeof(*Block) + sizeof(*Objects)))
        goto Exit;
    Pointers = ((SIZE_T)Received * sizeof(*Block) + 7) & ~(SIZE_T)7;
    Decoded = ((SIZE_T)Received * sizeof(*Objects) + 7) & ~(SIZE_T)7;
    Block = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Pointers + Decoded + RawBytes + StorageBytes);
    if (!Block)
        goto Exit;
    Objects = (WFP_QUERY_OBJECT *)((BYTE *)Block + Pointers);
    Data = (BYTE *)Block + Pointers + Decoded;
    Storage = Data + RawBytes;
    CopyMemory(Data, Raw, RawBytes);
    Error = ERROR_INVALID_DATA;
    for (Index = 0; Index < Received; Index++)
    {
        Length = Lengths[Index];
        if (Filters)
        {
            if (WfpUnpackFilter((WFP_IOCTL_FILTER_RESULT *)Data, Length, &Objects[Index].Filter, Storage))
                goto Exit;
            Storage += WfpFilterStorageBytes((WFP_IOCTL_FILTER_RESULT *)Data, Length);
        }
        else if (WfpDecodeObject(Kind, (PWFP_IOCTL_QUERY_RESULT)Data, Length, &Objects[Index]))
            goto Exit;
        Block[Index] = &Objects[Index];
        Data += (Length + 7) & ~7u;
    }
    *Entries = Block;
    *Count = Received;
    Block = NULL;
    Error = ERROR_SUCCESS;
Exit:
    if (Block)
        HeapFree(GetProcessHeap(), 0, Block);
    if (Raw)
        HeapFree(GetProcessHeap(), 0, Raw);
    if (Lengths)
        HeapFree(GetProcessHeap(), 0, Lengths);
    HeapFree(GetProcessHeap(), 0, Page);
    return Error;
}

DWORD WINAPI
FwpmProviderContextAdd0(HANDLE Engine, const FWPM_PROVIDER_CONTEXT0 *Context,
                        PSECURITY_DESCRIPTOR Security, UINT64 *Id)
{
    WFP_CONTEXT_WIRE *Wire;
    ULONG Length;
    ULONG_PTR Returned;
    UINT64 Created;
    DWORD Error;

    if (!Context)
        return ERROR_INVALID_PARAMETER;
    if (Security || Context->flags || Context->type != FWPM_GENERAL_CONTEXT)
        return ERROR_NOT_SUPPORTED;
    if (!Context->dataBuffer)
        return FWP_E_NULL_POINTER;
    Wire = HeapAlloc(GetProcessHeap(), 0, WFP_QUERY_MAX_BYTES);
    if (!Wire)
        return ERROR_NOT_ENOUGH_MEMORY;
    Length = WfpPackContext(Wire, WFP_QUERY_MAX_BYTES, Context);
    if (Length)
        Error = WfpControlWithSize(Engine, IOCTL_WFP_CONTEXT_ADD, Wire, Length,
                                   &Created, sizeof(Created), &Returned);
    else
        Error = ERROR_INVALID_PARAMETER;
    HeapFree(GetProcessHeap(), 0, Wire);
    if (Error)
        return Error;
    if (Returned != sizeof(Created) || !Created)
        return ERROR_INVALID_DATA;
    if (Id)
        *Id = Created;
    return ERROR_SUCCESS;
}

DWORD WINAPI
FwpmProviderContextGetById0(HANDLE Engine, UINT64 Id, FWPM_PROVIDER_CONTEXT0 **Context)
{
    struct
    {
        FWPM_PROVIDER_CONTEXT0 Value;
        FWP_BYTE_BLOB Data;
        WFP_CONTEXT_WIRE Wire;
    } *Block;
    ULONG_PTR Returned;
    DWORD Error;

    if (!Context)
        return ERROR_INVALID_PARAMETER;
    *Context = NULL;
    Block = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Block) + WFP_QUERY_MAX_BYTES);
    if (!Block)
        return ERROR_NOT_ENOUGH_MEMORY;
    Error = WfpControlWithSize(Engine, IOCTL_WFP_CONTEXT_GET_ID, &Id, sizeof(Id),
                               &Block->Wire, WFP_QUERY_MAX_BYTES, &Returned);
    if (!Error && (Returned > WFP_QUERY_MAX_BYTES ||
        !WfpUnpackContext(&Block->Wire, (ULONG)Returned, &Block->Value, &Block->Data) ||
        Block->Value.providerContextId != Id))
        Error = ERROR_INVALID_DATA;
    if (Error)
        HeapFree(GetProcessHeap(), 0, Block);
    else
        *Context = &Block->Value;
    return Error;
}

DWORD WINAPI
FwpmProviderContextDeleteById0(HANDLE Engine, UINT64 Id)
{
    return WfpControl(Engine, IOCTL_WFP_CONTEXT_DELETE_ID, &Id, sizeof(Id), NULL, 0);
}

DWORD WINAPI
FwpmProviderCreateEnumHandle0(HANDLE Engine, const FWPM_PROVIDER_ENUM_TEMPLATE0 *Template, HANDLE *Handle)
{
    UNREFERENCED_PARAMETER(Template);
    return WfpOpenCursor(Engine, IOCTL_WFP_PROVIDER_GET_KEY, NULL, NULL, Handle);
}

DWORD WINAPI
FwpmProviderDestroyEnumHandle0(HANDLE Engine, HANDLE Handle)
{
    return WfpCloseCursor(Engine, IOCTL_WFP_PROVIDER_GET_KEY, Handle);
}

DWORD WINAPI
FwpmProviderEnum0(HANDLE Engine, HANDLE Handle, UINT32 Requested,
                  FWPM_PROVIDER0 ***Entries, UINT32 *Count)
{
    return WfpNextObjects(Engine, IOCTL_WFP_PROVIDER_GET_KEY, Handle, Requested, (void ***)Entries, Count);
}

DWORD WINAPI
FwpmSubLayerCreateEnumHandle0(HANDLE Engine, const FWPM_SUBLAYER_ENUM_TEMPLATE0 *Template, HANDLE *Handle)
{
    return WfpOpenCursor(Engine, IOCTL_WFP_SUBLAYER_GET_KEY, Template ? Template->providerKey : NULL, NULL, Handle);
}

DWORD WINAPI
FwpmSubLayerDestroyEnumHandle0(HANDLE Engine, HANDLE Handle)
{
    return WfpCloseCursor(Engine, IOCTL_WFP_SUBLAYER_GET_KEY, Handle);
}

DWORD WINAPI
FwpmSubLayerEnum0(HANDLE Engine, HANDLE Handle, UINT32 Requested,
                  FWPM_SUBLAYER0 ***Entries, UINT32 *Count)
{
    return WfpNextObjects(Engine, IOCTL_WFP_SUBLAYER_GET_KEY, Handle, Requested, (void ***)Entries, Count);
}

DWORD
WINAPI
FwpmProviderGetByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key,
    _Outptr_ FWPM_PROVIDER0 **provider)
{
    return WfpQueryObject(engineHandle, IOCTL_WFP_PROVIDER_GET_KEY, key, (void **)provider);
}

DWORD
WINAPI
FwpmSubLayerGetByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key,
    _Outptr_ FWPM_SUBLAYER0 **subLayer)
{
    return WfpQueryObject(engineHandle, IOCTL_WFP_SUBLAYER_GET_KEY, key, (void **)subLayer);
}

DWORD WINAPI
FwpmCalloutGetByKey0(HANDLE Engine, const GUID *Key, FWPM_CALLOUT0 **Callout)
{
    return WfpQueryObject(Engine, IOCTL_WFP_CALLOUT_GET_KEY, Key, (void **)Callout);
}

DWORD WINAPI
FwpmCalloutGetById0(HANDLE Engine, UINT32 Id, FWPM_CALLOUT0 **Callout)
{
    return WfpQueryObject(Engine, IOCTL_WFP_CALLOUT_GET_ID, &Id, (void **)Callout);
}

DWORD WINAPI
FwpmCalloutCreateEnumHandle0(HANDLE Engine, const FWPM_CALLOUT_ENUM_TEMPLATE0 *Template, HANDLE *Handle)
{
    return WfpOpenCursor(Engine, IOCTL_WFP_CALLOUT_GET_KEY, Template ? Template->providerKey : NULL,
                         Template ? &Template->layerKey : NULL, Handle);
}

DWORD WINAPI
FwpmCalloutDestroyEnumHandle0(HANDLE Engine, HANDLE Handle)
{
    return WfpCloseCursor(Engine, IOCTL_WFP_CALLOUT_GET_KEY, Handle);
}

DWORD WINAPI
FwpmCalloutEnum0(HANDLE Engine, HANDLE Handle, UINT32 Requested, FWPM_CALLOUT0 ***Entries, UINT32 *Count)
{
    return WfpNextObjects(Engine, IOCTL_WFP_CALLOUT_GET_KEY, Handle, Requested, (void ***)Entries, Count);
}

DWORD
WINAPI
FwpmCalloutAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_CALLOUT0 *callout,
    _In_opt_ PSECURITY_DESCRIPTOR sd,
    _Out_opt_ UINT32 *id)
{
    union
    {
        WFP_IOCTL_OBJECT Object;
        UINT32 Id;
    } Buffer;
    DWORD Error;

    if (sd != NULL)
        return ERROR_NOT_SUPPORTED;

    if (callout == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    WfpEncodeObject(&Buffer.Object, &callout->calloutKey, callout->providerKey, &callout->applicableLayer, callout->flags, 0);
    Error = WfpAddObject(engineHandle, IOCTL_WFP_CALLOUT_ADD, &Buffer, sizeof(Buffer),
                         &callout->displayData, NULL, &callout->providerData, sizeof(UINT32));
    if (Error == ERROR_SUCCESS && id != NULL)
    {
        *id = Buffer.Id;
    }
    return Error;
}

DWORD
WINAPI
FwpmCalloutDeleteById0(
    _In_ HANDLE engineHandle,
    _In_ UINT32 id)
{
    return WfpControl(engineHandle, IOCTL_WFP_CALLOUT_DELETE_ID, &id, sizeof(id), NULL, 0);
}

DWORD
WINAPI
FwpmCalloutDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key)
{
    WFP_IOCTL_OBJECT Object;

    if (key == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    WfpEncodeObject(&Object, key, NULL, NULL, 0, 0);
    return WfpControl(engineHandle, IOCTL_WFP_CALLOUT_DELETE_KEY, &Object, sizeof(Object), NULL, 0);
}

DWORD
WINAPI
FwpmFilterAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_FILTER0 *filter,
    _In_opt_ PSECURITY_DESCRIPTOR sd,
    _Out_opt_ UINT64 *id)
{
    PWFP_IOCTL_FILTER Encoded;
    ULONG Fixed, Offset, Total, Index, Count;
    DWORD Error;

    if (sd != NULL)
        return ERROR_NOT_SUPPORTED;

    if (!filter)
        return ERROR_INVALID_PARAMETER;
    Count = filter->numFilterConditions;
    if (Count > (WFP_MAX_FILTER_BYTES - FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions)) / sizeof(WFP_IOCTL_CONDITION))
        return FWP_E_OUT_OF_BOUNDS;
    if (Count && filter->filterCondition == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }

    Fixed = FIELD_OFFSET(WFP_IOCTL_FILTER, Conditions) + Count * sizeof(WFP_IOCTL_CONDITION);
    Fixed = (Fixed + sizeof(UINT64) - 1) & ~(sizeof(UINT64) - 1);
    Offset = Fixed;
    for (Index = 0; Index < Count; Index++)
    {
        if (!WfpEncodeCondition(&filter->filterCondition[Index], NULL, NULL, &Offset, WFP_MAX_FILTER_BYTES))
        {
            return FWP_E_TYPE_MISMATCH;
        }
    }

    Total = Offset;

    Encoded = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Total);
    if (Encoded == NULL)
    {
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    if (!WfpEncodeFilter(filter, Encoded, Total, &Offset) || Offset != Total)
    {
        HeapFree(GetProcessHeap(), 0, Encoded);
        return FWP_E_TYPE_MISMATCH;
    }

    Error = WfpAddObject(engineHandle, IOCTL_WFP_FILTER_ADD, Encoded, Total,
                         &filter->displayData, NULL, &filter->providerData, sizeof(UINT64));
    if (Error == ERROR_SUCCESS && id != NULL)
    {
        *id = *(UINT64 *)Encoded;
    }
    HeapFree(GetProcessHeap(), 0, Encoded);
    return Error;
}

DWORD
WINAPI
FwpmFilterDeleteById0(
    _In_ HANDLE engineHandle,
    _In_ UINT64 id)
{
    return WfpControl(engineHandle, IOCTL_WFP_FILTER_DELETE_ID, &id, sizeof(id), NULL, 0);
}

DWORD
WINAPI
FwpmFilterDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key)
{
    WFP_IOCTL_OBJECT Object;

    if (key == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    WfpEncodeObject(&Object, key, NULL, NULL, 0, 0);
    return WfpControl(engineHandle, IOCTL_WFP_FILTER_DELETE_KEY, &Object, sizeof(Object), NULL, 0);
}

DWORD WINAPI
FwpmFilterGetById0(HANDLE Engine, UINT64 Id, FWPM_FILTER0 **Filter)
{
    return WfpGetFilter(Engine, IOCTL_WFP_FILTER_GET_ID, &Id, Filter);
}

DWORD WINAPI
FwpmFilterGetByKey0(HANDLE Engine, const GUID *Key, FWPM_FILTER0 **Filter)
{
    return WfpGetFilter(Engine, IOCTL_WFP_FILTER_GET_KEY, (void *)Key, Filter);
}

DWORD WINAPI
FwpmFilterCreateEnumHandle0(HANDLE Engine, const FWPM_FILTER_ENUM_TEMPLATE0 *Template, HANDLE *Handle)
{
    WFP_IOCTL_FILTER_OPEN *Open;
    FWPM_FILTER0 Match = {0};
    ULONG Offset = FIELD_OFFSET(WFP_IOCTL_FILTER_OPEN, Match);
    ULONG Used;
    DWORD Error;

    if (!Handle)
        return ERROR_INVALID_PARAMETER;
    *Handle = NULL;
    if (!Template)
        return WfpOpenCursor(Engine, IOCTL_WFP_FILTER_GET_KEY, NULL, NULL, Handle);
    if (Template->providerContextTemplate)
        return ERROR_NOT_SUPPORTED;
    if (Template->numFilterConditions && !Template->filterCondition)
        return ERROR_INVALID_PARAMETER;
    Open = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, WFP_QUERY_MAX_BYTES);
    if (!Open)
        return ERROR_NOT_ENOUGH_MEMORY;
    Open->Cursor.Kind = IOCTL_WFP_FILTER_GET_KEY;
    if (Template->providerKey)
    {
        Open->Cursor.HasProvider = TRUE;
        Open->Cursor.Provider = *Template->providerKey;
    }
    if (Template->calloutKey)
    {
        Open->HasCallout = TRUE;
        Match.action.calloutKey = *Template->calloutKey;
    }
    Open->ActionMask = Template->actionMask;
    Open->Flags = Template->flags;
    Open->EnumType = Template->enumType;
    Match.layerKey = Template->layerKey;
    Match.numFilterConditions = Template->numFilterConditions;
    Match.filterCondition = Template->filterCondition;
    if (WfpEncodeFilter(&Match, &Open->Match, WFP_QUERY_MAX_BYTES - Offset, &Used))
        Error = WfpRequestCursor(Engine, Open, Offset + Used, Handle);
    else
        Error = FWP_E_TYPE_MISMATCH;
    HeapFree(GetProcessHeap(), 0, Open);
    return Error;
}

DWORD WINAPI
FwpmFilterDestroyEnumHandle0(HANDLE Engine, HANDLE Handle)
{
    return WfpCloseCursor(Engine, IOCTL_WFP_FILTER_GET_KEY, Handle);
}

DWORD WINAPI
FwpmFilterEnum0(HANDLE Engine, HANDLE Handle, UINT32 Requested, FWPM_FILTER0 ***Entries, UINT32 *Count)
{
    return WfpNextObjects(Engine, IOCTL_WFP_FILTER_GET_KEY, Handle, Requested, (void ***)Entries, Count);
}

DWORD WINAPI
IPsecSaContextCreate0(HANDLE Engine, const IPSEC_TRAFFIC0 *Traffic, UINT64 *InboundFilterId, UINT64 *Id)
{
    WFP_IOCTL_SA_TRAFFIC Wire = {0};
    ULONG_PTR Bytes;
    UINT64 Created;
    DWORD Error;

    if (InboundFilterId)
        *InboundFilterId = 0;
    if (!Id)
        return ERROR_INVALID_PARAMETER;
    *Id = 0;
    /* The engine records only the outbound filter of a context and cannot
     * name the inbound one; refuse rather than answer with no filter */
    if (InboundFilterId)
        return ERROR_NOT_SUPPORTED;
    if (!Traffic || !Traffic->ipsecFilterId)
        return ERROR_INVALID_PARAMETER;
    if (Traffic->trafficType != IPSEC_TRAFFIC_TYPE_TRANSPORT)
        return ERROR_NOT_SUPPORTED;
    Wire.FilterId = Traffic->ipsecFilterId;
    Wire.Version = Traffic->ipVersion;
    Wire.RemotePort = Traffic->remotePort;
    if (Wire.Version == FWP_IP_VERSION_V4)
    {
        CopyMemory(Wire.Local, &Traffic->localV4Address, sizeof(UINT32));
        CopyMemory(Wire.Remote, &Traffic->remoteV4Address, sizeof(UINT32));
    }
    else if (Wire.Version == FWP_IP_VERSION_V6)
    {
        CopyMemory(Wire.Local, Traffic->localV6Address, sizeof(Wire.Local));
        CopyMemory(Wire.Remote, Traffic->remoteV6Address, sizeof(Wire.Remote));
    }
    else
        return ERROR_INVALID_PARAMETER;
    Error = WfpControlWithSize(Engine, IOCTL_WFP_SA_CREATE, &Wire, sizeof(Wire),
                               &Created, sizeof(Created), &Bytes);
    if (Error)
        return Error;
    if (Bytes != sizeof(Created) || !Created)
        return ERROR_INVALID_DATA;
    *Id = Created;
    return ERROR_SUCCESS;
}

DWORD WINAPI
IPsecSaContextDeleteById0(HANDLE Engine, UINT64 Id)
{
    if (!Id)
        return ERROR_INVALID_PARAMETER;
    return WfpControl(Engine, IOCTL_WFP_SA_DELETE, &Id, sizeof(Id), NULL, 0);
}

static DWORD
WfpSaSubnet(const FWP_CONDITION_VALUE0 *Value, WFP_IOCTL_SA_SUBNET *Subnet)
{
    UINT32 Mask;
    if (Value->type == FWP_EMPTY)
        return ERROR_SUCCESS;
    if (Value->type == FWP_V4_ADDR_MASK)
    {
        if (!Value->v4AddrMask)
            return ERROR_INVALID_PARAMETER;
        Mask = Value->v4AddrMask->mask;
        if (~Mask & (~Mask + 1U))
            return ERROR_INVALID_PARAMETER;
        Subnet->Family = 4;
        for (; Mask; Mask <<= 1)
            Subnet->Prefix++;
        CopyMemory(Subnet->Address, &Value->v4AddrMask->addr, sizeof(UINT32));
    }
    else if (Value->type == FWP_V6_ADDR_MASK)
    {
        if (!Value->v6AddrMask || Value->v6AddrMask->prefixLength > 128)
            return ERROR_INVALID_PARAMETER;
        Subnet->Family = 6;
        Subnet->Prefix = Value->v6AddrMask->prefixLength;
        CopyMemory(Subnet->Address, Value->v6AddrMask->addr, sizeof(Subnet->Address));
    }
    else
        return ERROR_INVALID_PARAMETER;
    return ERROR_SUCCESS;
}

DWORD WINAPI
IPsecSaContextCreateEnumHandle0(HANDLE Engine, const IPSEC_SA_CONTEXT_ENUM_TEMPLATE0 *Template, HANDLE *Handle)
{
    WFP_IOCTL_SA_OPEN Open = {0};
    DWORD Error;

    if (!Handle)
        return ERROR_INVALID_PARAMETER;
    *Handle = NULL;
    if (!Template || (Template->localSubNet.type == FWP_EMPTY && Template->remoteSubNet.type == FWP_EMPTY))
        return WfpOpenCursor(Engine, IOCTL_WFP_SA_QUERY, NULL, NULL, Handle);
    Open.Cursor.Kind = IOCTL_WFP_SA_QUERY;
    Error = WfpSaSubnet(&Template->localSubNet, &Open.Local);
    if (!Error)
        Error = WfpSaSubnet(&Template->remoteSubNet, &Open.Remote);
    if (Error)
        return Error;
    return WfpRequestCursor(Engine, &Open, sizeof(Open), Handle);
}

DWORD WINAPI
IPsecSaContextDestroyEnumHandle0(HANDLE Engine, HANDLE Handle)
{
    return WfpCloseCursor(Engine, IOCTL_WFP_SA_QUERY, Handle);
}

DWORD WINAPI
IPsecSaContextEnum0(HANDLE Engine, HANDLE Handle, UINT32 Requested,
                    IPSEC_SA_CONTEXT0 ***Entries, UINT32 *Count)
{
    WFP_IOCTL_CURSOR Cursor = {0};
    UINT64 Ids[WFP_SA_SESSION_LIMIT];
    IPSEC_SA_CONTEXT0 **Block, *Values;
    ULONG_PTR Bytes;
    DWORD Error, Index, Offset;

    if (!Entries || !Count)
        return ERROR_INVALID_PARAMETER;
    *Entries = NULL;
    *Count = 0;
    if (!Requested)
        return ERROR_INVALID_PARAMETER;
    Cursor.Kind = IOCTL_WFP_SA_QUERY;
    Cursor.Id = (ULONG_PTR)Handle;
    Cursor.Requested = min(Requested, WFP_SA_SESSION_LIMIT);
    Offset = (Cursor.Requested * sizeof(*Block) + 7) & ~7u;
    Block = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Offset + Cursor.Requested * sizeof(*Values));
    if (!Block)
        return ERROR_NOT_ENOUGH_MEMORY;
    Error = WfpControlWithSize(Engine, IOCTL_WFP_ENUM_NEXT, &Cursor, sizeof(Cursor),
                               Ids, Cursor.Requested * sizeof(UINT64), &Bytes);
    if (!Error && (Bytes % sizeof(UINT64) || Bytes > Cursor.Requested * sizeof(UINT64)))
        Error = ERROR_INVALID_DATA;
    if (Error || !Bytes)
    {
        HeapFree(GetProcessHeap(), 0, Block);
        return Error;
    }
    Values = (IPSEC_SA_CONTEXT0 *)((BYTE *)Block + Offset);
    *Count = (UINT32)(Bytes / sizeof(UINT64));
    for (Index = 0; Index < *Count; Index++)
    {
        Values[Index].saContextId = Ids[Index];
        Block[Index] = &Values[Index];
    }
    *Entries = Block;
    return ERROR_SUCCESS;
}

DWORD WINAPI
IPsecSaContextGetById0(HANDLE Engine, UINT64 Id, IPSEC_SA_CONTEXT0 **Context)
{
    ULONG_PTR Bytes;
    UINT64 Found;
    DWORD Error;

    if (!Context)
        return ERROR_INVALID_PARAMETER;
    *Context = NULL;
    if (!Id)
        return ERROR_INVALID_PARAMETER;
    Error = WfpControlWithSize(Engine, IOCTL_WFP_SA_QUERY, &Id, sizeof(Id),
                               &Found, sizeof(Found), &Bytes);
    if (Error)
        return Error;
    if (Bytes != sizeof(Found) || Found != Id)
        return ERROR_INVALID_DATA;
    *Context = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(**Context));
    if (!*Context)
        return ERROR_NOT_ENOUGH_MEMORY;
    (*Context)->saContextId = Id;
    return ERROR_SUCCESS;
}

DWORD
WINAPI
FwpmGetAppIdFromFileName0(
    _In_ PCWSTR fileName,
    _Outptr_ FWP_BYTE_BLOB **appId)
{
    union
    {
        OBJECT_NAME_INFORMATION Information;
        WCHAR Storage[1024];
    } Name;
    FWP_BYTE_BLOB *Blob;
    HANDLE File;
    NTSTATUS Status;
    PWCHAR Text;
    ULONG Length, Index;

    if (fileName == NULL || appId == NULL)
    {
        return ERROR_INVALID_PARAMETER;
    }
    *appId = NULL;

    File = CreateFileW(fileName,
                       0,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL,
                       OPEN_EXISTING,
                       0,
                       NULL);
    if (File == INVALID_HANDLE_VALUE)
    {
        return GetLastError();
    }

    Status = NtQueryObject(File, ObjectNameInformation, &Name, sizeof(Name), &Length);
    CloseHandle(File);
    if (!NT_SUCCESS(Status))
    {
        return RtlNtStatusToDosError(Status);
    }

    Length = Name.Information.Name.Length;
    Blob = HeapAlloc(GetProcessHeap(), 0, sizeof(*Blob) + Length + sizeof(WCHAR));
    if (Blob == NULL)
    {
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    Text = (PWCHAR)(Blob + 1);
    for (Index = 0; Index < Length / sizeof(WCHAR); Index++)
    {
        Text[Index] = RtlDowncaseUnicodeChar(Name.Information.Name.Buffer[Index]);
    }
    Text[Index] = UNICODE_NULL;
    Blob->size = Length + sizeof(WCHAR);
    Blob->data = (UINT8 *)Text;

    *appId = Blob;
    return ERROR_SUCCESS;
}
