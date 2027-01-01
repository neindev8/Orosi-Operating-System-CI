/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Session-owned transport IPsec negotiation contexts
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include "wfp.h"

#define WFP_SA_SESSION_LIMIT 64
#define WFP_SA_GLOBAL_LIMIT 4096

typedef struct _WFP_SA_CONTEXT
{
    LIST_ENTRY Link;
    UINT64 Id;
    WFP_IOCTL_SA_TRAFFIC Traffic;
} WFP_SA_CONTEXT;

static LONG WfpSaCount;
static DECLSPEC_ALIGN(8) LONG64 WfpSaLastId;

static VOID
WfpSaFree(WFP_SA_CONTEXT *Context)
{
    RemoveEntryList(&Context->Link);
    ExFreePoolWithTag(Context, WFP_TAG);
    InterlockedDecrement(&WfpSaCount);
}

VOID
WfpSaCleanup(PLIST_ENTRY Contexts)
{
    while (!IsListEmpty(Contexts))
        WfpSaFree(CONTAINING_RECORD(Contexts->Flink, WFP_SA_CONTEXT, Link));
}

static NTSTATUS
WfpSaValidateFilter(HANDLE Session, const WFP_IOCTL_SA_TRAFFIC *Traffic)
{
    FWPM_FILTER0 *Filter;
    const GUID *Layer, *Callout;
    NTSTATUS Status;

    if (!Traffic->FilterId || Traffic->Reserved)
        return STATUS_INVALID_PARAMETER;
    if (Traffic->Version == FWP_IP_VERSION_V4)
    {
        Layer = &FWPM_LAYER_OUTBOUND_TRANSPORT_V4;
        Callout = &FWPM_CALLOUT_IPSEC_OUTBOUND_TRANSPORT_V4;
    }
    else if (Traffic->Version == FWP_IP_VERSION_V6)
    {
        Layer = &FWPM_LAYER_OUTBOUND_TRANSPORT_V6;
        Callout = &FWPM_CALLOUT_IPSEC_OUTBOUND_TRANSPORT_V6;
    }
    else
        return STATUS_INVALID_PARAMETER;
    Status = FwpmFilterGetById0(Session, Traffic->FilterId, &Filter);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!IsEqualGUID(&Filter->layerKey, Layer) ||
        !(Filter->action.type & FWP_ACTION_FLAG_CALLOUT) ||
        !IsEqualGUID(&Filter->action.calloutKey, Callout))
        Status = STATUS_FWP_INCOMPATIBLE_LAYER;
    FwpmFreeMemory0((void **)&Filter);
    return Status;
}

NTSTATUS
WfpSaControl(HANDLE Session, PLIST_ENTRY Contexts, ULONG Code, PVOID Buffer,
             ULONG InputLength, ULONG OutputLength, PULONG_PTR Information)
{
    PLIST_ENTRY Link;
    WFP_SA_CONTEXT *Context;
    ULONG Count = 0;
    NTSTATUS Status;

    *Information = 0;
    if (Code != IOCTL_WFP_SA_CREATE && Code != IOCTL_WFP_SA_DELETE && Code != IOCTL_WFP_SA_QUERY)
        return STATUS_INVALID_DEVICE_REQUEST;
    if (InputLength != (Code == IOCTL_WFP_SA_CREATE ? sizeof(WFP_IOCTL_SA_TRAFFIC) : sizeof(UINT64)))
        return STATUS_INVALID_PARAMETER;
    if (Code != IOCTL_WFP_SA_DELETE && OutputLength < sizeof(UINT64))
        return STATUS_BUFFER_TOO_SMALL;
    for (Link = Contexts->Flink; Link != Contexts; Link = Link->Flink)
    {
        Context = CONTAINING_RECORD(Link, WFP_SA_CONTEXT, Link);
        Count++;
        if (Code == IOCTL_WFP_SA_CREATE || Context->Id != *(PUINT64)Buffer)
            continue;
        if (Code == IOCTL_WFP_SA_DELETE)
            WfpSaFree(Context);
        else
        {
            Status = WfpSaValidateFilter(Session, &Context->Traffic);
            if (!NT_SUCCESS(Status))
                return Status;
            *(PUINT64)Buffer = Context->Id;
            *Information = sizeof(UINT64);
        }
        return STATUS_SUCCESS;
    }
    if (Code != IOCTL_WFP_SA_CREATE)
        return STATUS_FWP_NOT_FOUND;
    if (Count >= WFP_SA_SESSION_LIMIT)
        return STATUS_QUOTA_EXCEEDED;
    Status = WfpSaValidateFilter(Session, Buffer);
    if (!NT_SUCCESS(Status))
        return Status;
    if (InterlockedIncrement(&WfpSaCount) > WFP_SA_GLOBAL_LIMIT)
    {
        InterlockedDecrement(&WfpSaCount);
        return STATUS_QUOTA_EXCEEDED;
    }
    Context = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Context), WFP_TAG);
    if (!Context)
    {
        InterlockedDecrement(&WfpSaCount);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Context->Traffic = *(WFP_IOCTL_SA_TRAFFIC *)Buffer;
    Context->Id = InterlockedIncrement64(&WfpSaLastId);
    InsertTailList(Contexts, &Context->Link);
    *(PUINT64)Buffer = Context->Id;
    *Information = sizeof(UINT64);
    return STATUS_SUCCESS;
}
