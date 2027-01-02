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
    return WfpControl(engineHandle, IOCTL_WFP_PROVIDER_ADD, &Object, sizeof(Object), NULL, 0);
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
    return WfpControl(engineHandle, IOCTL_WFP_SUBLAYER_ADD, &Object, sizeof(Object), NULL, 0);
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
} WFP_QUERY_OBJECT;

static DWORD
WfpDecodeObject(DWORD Code, PWFP_IOCTL_QUERY_RESULT Result, ULONG_PTR Returned,
                WFP_QUERY_OBJECT *Object)
{
    FWP_BYTE_BLOB *Data;
    PWSTR Strings[3] = {NULL};
    BOOL Callout = Code == IOCTL_WFP_CALLOUT_GET_KEY || Code == IOCTL_WFP_CALLOUT_GET_ID;
    DWORD Index, Used = Callout ? sizeof(WFP_IOCTL_CALLOUT_RESULT) : sizeof(*Result);

    if (Returned < Used || Returned > WFP_QUERY_MAX_BYTES || Result->HasProvider > 1)
        return ERROR_INVALID_DATA;
    for (Index = 0; Index < ARRAYSIZE(Strings); Index++)
    {
        DWORD Bytes = Result->StringBytes[Index];
        if (!Bytes)
            continue;
        if (Bytes % sizeof(WCHAR) || Bytes > Returned - Used)
            return ERROR_INVALID_DATA;
        Strings[Index] = (PWSTR)((BYTE *)Result + Used);
        if (Strings[Index][Bytes / sizeof(WCHAR) - 1])
            return ERROR_INVALID_DATA;
        Used += Bytes;
    }
    if (Result->DataBytes != Returned - Used)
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
    Data->size = Result->DataBytes;
    if (Data->size)
        Data->data = (BYTE *)Result + Used;
    return ERROR_SUCCESS;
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
WfpOpenCursor(HANDLE Engine, DWORD Kind, const GUID *Provider, const GUID *Layer, HANDLE *Handle)
{
    WFP_IOCTL_CALLOUT_OPEN Open = {0};
    UINT64 Id = 0;
    ULONG_PTR Returned;
    DWORD Error;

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
    Error = WfpControlWithSize(Engine, IOCTL_WFP_ENUM_OPEN, &Open,
                               Kind == IOCTL_WFP_CALLOUT_GET_KEY ? sizeof(Open) : sizeof(Open.Cursor),
                               &Id, sizeof(Id), &Returned);
    if (Error)
        return Error;
    if (Returned != sizeof(Id) || !Id || (UINT64)(ULONG_PTR)Id != Id)
        return ERROR_INVALID_DATA;
    *Handle = (HANDLE)(ULONG_PTR)Id;
    return ERROR_SUCCESS;
}

static DWORD
WfpCloseCursor(HANDLE Engine, DWORD Kind, HANDLE Handle)
{
    WFP_IOCTL_CURSOR Cursor = {0};
    Cursor.Kind = Kind;
    Cursor.Id = (ULONG_PTR)Handle;
    return WfpControl(Engine, IOCTL_WFP_ENUM_CLOSE, &Cursor, sizeof(Cursor), NULL, 0);
}

static DWORD
WfpNextObjects(HANDLE Engine, DWORD Kind, HANDLE Handle, UINT32 Requested,
               void ***Entries, UINT32 *Count)
{
    WFP_IOCTL_CURSOR Cursor = {0};
    WFP_IOCTL_PAGE *Page;
    WFP_QUERY_OBJECT *Objects;
    void **Block;
    DWORD Error, Size, Index, Offset;
    ULONG_PTR Returned;

    if (!Count || !Entries)
        return ERROR_INVALID_PARAMETER;
    *Count = 0;
    *Entries = NULL;
    if (Requested > WFP_ENUM_PAGE_LIMIT)
        return ERROR_NOT_SUPPORTED;
    Cursor.Kind = Kind;
    Cursor.Id = (ULONG_PTR)Handle;
    Cursor.Requested = Requested;
    Size = sizeof(*Page) + Requested * WFP_QUERY_MAX_BYTES;
    Offset = (Requested * sizeof(*Block) + 7) & ~7u;
    Block = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Offset + Requested * sizeof(*Objects) + Size);
    if (!Block)
        return ERROR_NOT_ENOUGH_MEMORY;
    Objects = (WFP_QUERY_OBJECT *)((BYTE *)Block + Offset);
    Page = (WFP_IOCTL_PAGE *)(Objects + Requested);
    Error = WfpControlWithSize(Engine, IOCTL_WFP_ENUM_NEXT, &Cursor, sizeof(Cursor), Page, Size, &Returned);
    if (Error)
        goto Exit;
    Error = ERROR_INVALID_DATA;
    if (Returned < sizeof(*Page) || Returned > Size || Page->Count > Requested)
        goto Exit;
    Offset = sizeof(*Page);
    for (Index = 0; Index < Page->Count; Index++)
    {
        DWORD Length = Page->Length[Index];
        if (Length > WFP_QUERY_MAX_BYTES || ((Length + 7) & ~7u) > Returned - Offset ||
            WfpDecodeObject(Kind, (PWFP_IOCTL_QUERY_RESULT)((BYTE *)Page + Offset),
                            Length, &Objects[Index]))
            goto Exit;
        Block[Index] = &Objects[Index];
        Offset += (Length + 7) & ~7u;
    }
    if (Offset != Returned)
        goto Exit;
    Error = ERROR_SUCCESS;
    if (Page->Count)
    {
        *Entries = Block;
        *Count = Page->Count;
        return ERROR_SUCCESS;
    }
Exit:
    HeapFree(GetProcessHeap(), 0, Block);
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
    Error = WfpControl(engineHandle, IOCTL_WFP_CALLOUT_ADD, &Buffer, sizeof(Buffer), &Buffer, sizeof(Buffer));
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

static
BOOL
WfpEncodeValue(
    _In_ const FWP_CONDITION_VALUE0 *Value,
    _Out_opt_ PWFP_IOCTL_VALUE Encoded,
    _In_opt_ PUCHAR Base,
    _Inout_ PULONG Offset,
    _In_ ULONG Capacity)
{
    const VOID *Data = NULL;
    ULONG Size = 0, Aligned;
    ULONG64 Number = 0;

    switch (Value->type)
    {
        case FWP_EMPTY:
            break;

        case FWP_UINT8:
            Number = Value->uint8;
            break;

        case FWP_UINT16:
            Number = Value->uint16;
            break;

        case FWP_UINT32:
            Number = Value->uint32;
            break;

        case FWP_UINT64:
            if (Value->uint64 == NULL)
            {
                return FALSE;
            }
            Number = *Value->uint64;
            break;

        case FWP_BYTE_ARRAY16_TYPE:
            Data = Value->byteArray16;
            Size = sizeof(FWP_BYTE_ARRAY16);
            break;

        case FWP_BYTE_ARRAY6_TYPE:
            Data = Value->byteArray6;
            Size = sizeof(FWP_BYTE_ARRAY6);
            break;

        case FWP_BYTE_BLOB_TYPE:
        case FWP_SECURITY_DESCRIPTOR_TYPE:
        case FWP_TOKEN_ACCESS_INFORMATION_TYPE:
            if (Value->byteBlob == NULL)
            {
                return FALSE;
            }
            Data = Value->byteBlob->data;
            Size = Value->byteBlob->size;
            break;

        case FWP_SID:
            if (Value->sid == NULL || !IsValidSid(Value->sid))
            {
                return FALSE;
            }
            Data = Value->sid;
            Size = GetLengthSid(Value->sid);
            break;

        case FWP_UNICODE_STRING_TYPE:
            if (Value->unicodeString == NULL)
            {
                return FALSE;
            }
            Data = Value->unicodeString;
            while (Size < Capacity / sizeof(WCHAR) && Value->unicodeString[Size])
                Size++;
            if (Size == Capacity / sizeof(WCHAR))
                return FALSE;
            Size = (Size + 1) * sizeof(WCHAR);
            break;

        case FWP_V4_ADDR_MASK:
            Data = Value->v4AddrMask;
            Size = sizeof(FWP_V4_ADDR_AND_MASK);
            break;

        case FWP_V6_ADDR_MASK:
            Data = Value->v6AddrMask;
            Size = sizeof(FWP_V6_ADDR_AND_MASK);
            break;

        default:
            return FALSE;
    }

    if ((Size != 0 && Data == NULL) || Size > Capacity)
    {
        return FALSE;
    }

    Aligned = (Size + sizeof(UINT64) - 1) & ~(sizeof(UINT64) - 1);
    if (*Offset > Capacity || Aligned > Capacity - *Offset)
        return FALSE;

    if (Encoded != NULL)
    {
        Encoded->Type = Value->type;
        Encoded->Size = Size;
        Encoded->Offset = Size != 0 ? *Offset : 0;
        Encoded->Number = Number;
        if (Size != 0)
        {
            CopyMemory(Base + *Offset, Data, Size);
        }
    }
    *Offset += Aligned;
    return TRUE;
}

static
BOOL
WfpEncodeCondition(
    _In_ const FWPM_FILTER_CONDITION0 *Condition,
    _Out_opt_ PWFP_IOCTL_CONDITION Encoded,
    _In_opt_ PUCHAR Base,
    _Inout_ PULONG Offset,
    _In_ ULONG Capacity)
{
    const FWP_RANGE0 *Range;

    if (Encoded != NULL)
    {
        ZeroMemory(Encoded, sizeof(*Encoded));
        Encoded->FieldKey = Condition->fieldKey;
        Encoded->MatchType = Condition->matchType;
    }

    if (Condition->conditionValue.type != FWP_RANGE_TYPE)
    {
        return WfpEncodeValue(&Condition->conditionValue, Encoded != NULL ? &Encoded->Value : NULL, Base, Offset, Capacity);
    }

    Range = Condition->conditionValue.rangeValue;
    if (Range == NULL || Range->valueHigh.type == FWP_EMPTY)
    {
        return FALSE;
    }
    return WfpEncodeValue((const FWP_CONDITION_VALUE0 *)&Range->valueLow,
                          Encoded != NULL ? &Encoded->Value : NULL,
                          Base,
                          Offset, Capacity) &&
           WfpEncodeValue((const FWP_CONDITION_VALUE0 *)&Range->valueHigh,
                          Encoded != NULL ? &Encoded->High : NULL,
                          Base,
                          Offset, Capacity);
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

    Encoded->FilterKey = filter->filterKey;
    Encoded->Flags = filter->flags;
    if (filter->providerKey != NULL)
    {
        Encoded->HasProvider = TRUE;
        Encoded->ProviderKey = *filter->providerKey;
    }
    Encoded->LayerKey = filter->layerKey;
    Encoded->SubLayerKey = filter->subLayerKey;
    Encoded->ActionKey = filter->action.calloutKey;
    Encoded->ActionType = filter->action.type;
    Encoded->WeightType = filter->weight.type;
    if (filter->weight.type == FWP_UINT8)
    {
        Encoded->Weight = filter->weight.uint8;
    }
    else if (filter->weight.type == FWP_UINT64 && filter->weight.uint64 != NULL)
    {
        Encoded->Weight = *filter->weight.uint64;
    }
    Encoded->RawContext = filter->rawContext;
    Encoded->ConditionCount = Count;

    Offset = Fixed;
    for (Index = 0; Index < Count; Index++)
    {
        if (!WfpEncodeCondition(&filter->filterCondition[Index], &Encoded->Conditions[Index],
                                (PUCHAR)Encoded, &Offset, Total))
        {
            HeapFree(GetProcessHeap(), 0, Encoded);
            return FWP_E_TYPE_MISMATCH;
        }
    }

    Error = WfpControl(engineHandle, IOCTL_WFP_FILTER_ADD, Encoded, Total, Encoded, sizeof(UINT64));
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

DWORD
WINAPI
FwpmFilterCreateEnumHandle0(
    _In_ HANDLE engineHandle,
    _In_opt_ const void *enumTemplate,
    _Out_ HANDLE *enumHandle)
{
    UNREFERENCED_PARAMETER(engineHandle);
    UNREFERENCED_PARAMETER(enumTemplate);

    *enumHandle = NULL;
    return RPC_S_CANNOT_SUPPORT;
}

DWORD
WINAPI
FwpmFilterDestroyEnumHandle0(
    _In_ HANDLE engineHandle,
    _Inout_ HANDLE enumHandle)
{
    UNREFERENCED_PARAMETER(engineHandle);
    UNREFERENCED_PARAMETER(enumHandle);

    return RPC_S_CANNOT_SUPPORT;
}

DWORD
WINAPI
FwpmFilterEnum0(
    _In_ HANDLE engineHandle,
    _In_ HANDLE enumHandle,
    _In_ UINT32 numEntriesRequested,
    _Outptr_ FWPM_FILTER0 ***entries,
    _Out_ UINT32 *numEntriesReturned)
{
    UNREFERENCED_PARAMETER(engineHandle);
    UNREFERENCED_PARAMETER(enumHandle);
    UNREFERENCED_PARAMETER(numEntriesRequested);

    *entries = NULL;
    *numEntriesReturned = 0;
    return RPC_S_CANNOT_SUPPORT;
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

DWORD WINAPI
IPsecSaContextCreateEnumHandle0(HANDLE Engine, const IPSEC_SA_CONTEXT_ENUM_TEMPLATE0 *Template, HANDLE *Handle)
{
    if (!Handle)
        return ERROR_INVALID_PARAMETER;
    *Handle = NULL;
    if (Template && (Template->localSubNet.type != FWP_EMPTY || Template->remoteSubNet.type != FWP_EMPTY))
        return ERROR_NOT_SUPPORTED;
    return WfpOpenCursor(Engine, IOCTL_WFP_SA_QUERY, NULL, NULL, Handle);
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
