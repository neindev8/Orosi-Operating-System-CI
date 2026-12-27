/*
 * PROJECT:     NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Interface identifier conversions (index, LUID, GUID, alias) read from the network store
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Built apart from iphlp.c because the row layouts come from sdk/include/wine/nsi.h,
 * a user-mode header; the typedefs below give it the Win32 names it uses, the same
 * way the tcpip producer of these tables does. The rows are read through the
 * store's Km entry points, so the user-mode Nsi* prototypes of that header are
 * never called here.
 */

#include <ntifs.h>
#include <ndis.h>
#include <netiodef.h>
#include <ws2def.h>
#include <ws2ipdef.h>
#include <ipifcons.h>
#include <nsikm.h>
#include <tcpip_undoc.h>

typedef UCHAR BYTE;
typedef ULONG DWORD;
typedef struct _OVERLAPPED OVERLAPPED;
#include <tcpmib.h>
#define WINAPI NTAPI
#define _WINIOCTL_
#include <wine/nsi.h>

#define NETIO_CONV_TAG 'vCeN'
#define NETIO_CONV_MAX_ROWS 4096

/* The store's own value for the active store, as the user-mode callers pass it */
#define NSI_ACTIVE_STORE 1

/* The tables are read from pageable provider code: callers above APC_LEVEL
 * get STATUS_NOT_SUPPORTED, as from the store calls of nsi.c */
#define NETIO_CONV_CHECK_IRQL() \
    do { if (KeGetCurrentIrql() > APC_LEVEL) return STATUS_NOT_SUPPORTED; } while (0)

static NTSTATUS
NetioGetIfInfoStatic(
    _In_ const NET_LUID *Luid,
    _Out_ struct nsi_ndis_ifinfo_static *Static)
{
    NSI_ROW_SIZES Sizes = { sizeof(NET_LUID), 0, 0, sizeof(*Static) };

    RtlZeroMemory(Static, sizeof(*Static));
    NETIO_CONV_CHECK_IRQL();
    return NsiGetAllParametersKm(&NPI_MS_NDIS_MODULEID, NSI_NDIS_IFINFO_TABLE, &Sizes, NSI_ACTIVE_STORE,
                                 Luid, sizeof(*Luid), NULL, NULL, Static);
}

NTSTATUS
NTAPI
ConvertInterfaceIndexToLuid(
    _In_ NET_IFINDEX InterfaceIndex,
    _Out_ PNET_LUID InterfaceLuid)
{
    NTSTATUS Status;

    if (InterfaceLuid == NULL)
        return STATUS_INVALID_PARAMETER;
    InterfaceLuid->Value = 0;
    NETIO_CONV_CHECK_IRQL();
    Status = NsiGetParameterKm(&NPI_MS_NDIS_MODULEID, NSI_NDIS_INDEX_LUID_TABLE, NSI_ACTIVE_STORE,
                               &InterfaceIndex, sizeof(InterfaceIndex), NSI_PARAM_STATIC, 0,
                               InterfaceLuid, sizeof(*InterfaceLuid));
    if (!NT_SUCCESS(Status))
        InterfaceLuid->Value = 0;
    return Status;
}

NTSTATUS
NTAPI
ConvertInterfaceLuidToIndex(
    _In_ const NET_LUID *InterfaceLuid,
    _Out_ PNET_IFINDEX InterfaceIndex)
{
    struct nsi_ndis_ifinfo_static Static;
    NTSTATUS Status;

    if (InterfaceLuid == NULL || InterfaceIndex == NULL)
        return STATUS_INVALID_PARAMETER;
    *InterfaceIndex = NET_IFINDEX_UNSPECIFIED;
    Status = NetioGetIfInfoStatic(InterfaceLuid, &Static);
    if (NT_SUCCESS(Status))
        *InterfaceIndex = Static.if_index;
    return Status;
}

NTSTATUS
NTAPI
ConvertInterfaceLuidToGuid(
    _In_ const NET_LUID *InterfaceLuid,
    _Out_ GUID *InterfaceGuid)
{
    struct nsi_ndis_ifinfo_static Static;
    NTSTATUS Status;

    if (InterfaceLuid == NULL || InterfaceGuid == NULL)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(InterfaceGuid, sizeof(*InterfaceGuid));
    Status = NetioGetIfInfoStatic(InterfaceLuid, &Static);
    if (NT_SUCCESS(Status))
        *InterfaceGuid = Static.if_guid;
    return Status;
}

NTSTATUS
NTAPI
ConvertInterfaceGuidToLuid(
    _In_ const GUID *InterfaceGuid,
    _Out_ PNET_LUID InterfaceLuid)
{
    NSI_ROW_SIZES Sizes = { sizeof(NET_LUID), 0, 0, sizeof(struct nsi_ndis_ifinfo_static) };
    NSI_ENUMERATE_REQUEST Request;
    struct nsi_ndis_ifinfo_static *Statics = NULL;
    NET_LUID *Luids = NULL;
    ULONG Rows, i;
    NTSTATUS Status;

    if (InterfaceGuid == NULL || InterfaceLuid == NULL)
        return STATUS_INVALID_PARAMETER;
    InterfaceLuid->Value = 0;
    NETIO_CONV_CHECK_IRQL();

    RtlZeroMemory(&Request, sizeof(Request));
    Request.FirstArg = NSI_ACTIVE_STORE;
    Status = NsiEnumerateAllParametersKm(&NPI_MS_NDIS_MODULEID, NSI_NDIS_IFINFO_TABLE, &Sizes, &Request);
    if (Status != STATUS_SUCCESS && Status != STATUS_BUFFER_OVERFLOW)
        return Status;
    if (Request.Count == 0)
        return STATUS_NOT_FOUND;
    Rows = min(Request.Count + 8, NETIO_CONV_MAX_ROWS);

    Luids = ExAllocatePoolWithTag(NonPagedPool, Rows * sizeof(*Luids), NETIO_CONV_TAG);
    Statics = ExAllocatePoolWithTag(NonPagedPool, Rows * sizeof(*Statics), NETIO_CONV_TAG);
    if (Luids == NULL || Statics == NULL)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }
    RtlZeroMemory(&Request, sizeof(Request));
    Request.FirstArg = NSI_ACTIVE_STORE;
    Request.KeyData = Luids;
    Request.StaticData = Statics;
    Request.Count = Rows;
    Status = NsiEnumerateAllParametersKm(&NPI_MS_NDIS_MODULEID, NSI_NDIS_IFINFO_TABLE, &Sizes, &Request);
    if (Status != STATUS_SUCCESS && Status != STATUS_BUFFER_OVERFLOW)
        goto Done;
    Status = STATUS_NOT_FOUND;
    for (i = 0; i < min(Request.Count, Rows); i++)
    {
        if (RtlEqualMemory(&Statics[i].if_guid, InterfaceGuid, sizeof(GUID)))
        {
            *InterfaceLuid = Luids[i];
            Status = STATUS_SUCCESS;
            break;
        }
    }

Done:
    if (Luids != NULL)
        ExFreePoolWithTag(Luids, NETIO_CONV_TAG);
    if (Statics != NULL)
        ExFreePoolWithTag(Statics, NETIO_CONV_TAG);
    return Status;
}

NTSTATUS
NTAPI
ConvertInterfaceLuidToAlias(
    _In_ const NET_LUID *InterfaceLuid,
    _Out_writes_(Length) PWSTR InterfaceAlias,
    _In_ SIZE_T Length)
{
    IF_COUNTED_STRING Alias;
    NTSTATUS Status;

    if (InterfaceLuid == NULL || InterfaceAlias == NULL || Length == 0)
        return STATUS_INVALID_PARAMETER;
    InterfaceAlias[0] = UNICODE_NULL;
    NETIO_CONV_CHECK_IRQL();
    Status = NsiGetParameterKm(&NPI_MS_NDIS_MODULEID, NSI_NDIS_IFINFO_TABLE, NSI_ACTIVE_STORE,
                               InterfaceLuid, sizeof(*InterfaceLuid), NSI_PARAM_RW,
                               FIELD_OFFSET(struct nsi_ndis_ifinfo_rw, alias), &Alias, sizeof(Alias));
    if (!NT_SUCCESS(Status))
        return Status;
    if (Alias.Length > sizeof(Alias.String) - sizeof(WCHAR))
        Alias.Length = sizeof(Alias.String) - sizeof(WCHAR);
    if (Length <= Alias.Length / sizeof(WCHAR))
        return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(InterfaceAlias, Alias.String, Alias.Length);
    InterfaceAlias[Alias.Length / sizeof(WCHAR)] = UNICODE_NULL;
    return STATUS_SUCCESS;
}
