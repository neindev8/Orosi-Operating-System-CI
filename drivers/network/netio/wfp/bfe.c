/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     BFE owner lifetime and callout driver state subscriptions
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include "wfp.h"

#define BFE_MAX_SUBSCRIPTIONS 64

typedef struct _BFE_SUBSCRIPTION
{
    EX_RUNDOWN_REF Rundown;
    HANDLE Id;
    PDEVICE_OBJECT Device;
    FWPM_SERVICE_STATE_CHANGE_CALLBACK0 Callback;
    PVOID Context;
} BFE_SUBSCRIPTION;

static BFE_SUBSCRIPTION *Subscribers[BFE_MAX_SUBSCRIPTIONS];
static FAST_MUTEX SubscriberLock;
static ULONG_PTR LastId;
static PVOID volatile Owner;
static PVOID volatile NotifyingThread;
static volatile LONG State = FWPM_SERVICE_STOPPED;

VOID
WfpBfeInitialize(VOID)
{
    ExInitializeFastMutex(&SubscriberLock);
}

FWPM_SERVICE_STATE NTAPI
FwpmBfeStateGet0(VOID)
{
    return (FWPM_SERVICE_STATE)InterlockedCompareExchange(&State, 0, 0);
}

static VOID
WfpBfePublish(FWPM_SERVICE_STATE Next)
{
    BFE_SUBSCRIPTION *Notify[BFE_MAX_SUBSCRIPTIONS];
    ULONG Index, Count = 0;

    ExAcquireFastMutex(&SubscriberLock);
    InterlockedExchange(&State, Next);
    for (Index = 0; Index < RTL_NUMBER_OF(Subscribers); Index++)
    {
        BFE_SUBSCRIPTION *Entry = Subscribers[Index];
        if (Entry && ExAcquireRundownProtection(&Entry->Rundown))
            Notify[Count++] = Entry;
    }
    ExReleaseFastMutex(&SubscriberLock);
    InterlockedExchangePointer(&NotifyingThread, PsGetCurrentThread());
    for (Index = 0; Index < Count; Index++)
    {
        BFE_SUBSCRIPTION *Entry = Notify[Index];
        Entry->Callback(Entry->Context, Next);
        ExReleaseRundownProtection(&Entry->Rundown);
    }
    InterlockedExchangePointer(&NotifyingThread, NULL);
}

BOOLEAN
WfpBfeOwner(PVOID File)
{
    return File && InterlockedCompareExchangePointer(&Owner, NULL, NULL) == File;
}

NTSTATUS
WfpBfeRegister(PVOID File, PACCESS_TOKEN Token, BOOLEAN Ready)
{
    if (!WfpTokenIsSystem(Token))
        return STATUS_ACCESS_DENIED;
    if (!Ready)
    {
        if (InterlockedCompareExchangePointer(&Owner, File, NULL))
            return STATUS_DEVICE_BUSY;
        WfpBfePublish(FWPM_SERVICE_START_PENDING);
    }
    else
    {
        if (!WfpBfeOwner(File))
            return STATUS_ACCESS_DENIED;
        if (FwpmBfeStateGet0() != FWPM_SERVICE_START_PENDING)
            return STATUS_INVALID_DEVICE_STATE;
        WfpBfePublish(FWPM_SERVICE_RUNNING);
    }
    return STATUS_SUCCESS;
}

VOID
WfpBfeDisconnect(PVOID File)
{
    if (WfpBfeOwner(File))
    {
        WfpBfePublish(FWPM_SERVICE_STOP_PENDING);
        WfpBfePublish(FWPM_SERVICE_STOPPED);
        InterlockedExchangePointer(&Owner, NULL);
    }
}

NTSTATUS NTAPI
FwpmBfeStateSubscribeChanges0(PVOID Device, FWPM_SERVICE_STATE_CHANGE_CALLBACK0 Callback,
                              PVOID Context, HANDLE *Handle)
{
    ULONG Index;
    BFE_SUBSCRIPTION *Entry;

    if (!Handle)
        return STATUS_INVALID_PARAMETER;
    *Handle = NULL;
    if (!Device || !Callback)
        return STATUS_INVALID_PARAMETER;
    Entry = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Entry), WFP_TAG);
    if (!Entry)
        return STATUS_INSUFFICIENT_RESOURCES;
    Entry->Device = Device;
    Entry->Callback = Callback;
    Entry->Context = Context;
    ExInitializeRundownProtection(&Entry->Rundown);
    ExAcquireFastMutex(&SubscriberLock);
    for (Index = 0; Index < RTL_NUMBER_OF(Subscribers); Index++)
    {
        if (!Subscribers[Index] && LastId != MAXULONG_PTR)
        {
            ObReferenceObject(Device);
            Entry->Id = (HANDLE)++LastId;
            Subscribers[Index] = Entry;
            *Handle = Entry->Id;
            ExReleaseFastMutex(&SubscriberLock);
            return STATUS_SUCCESS;
        }
    }
    ExReleaseFastMutex(&SubscriberLock);
    ExFreePoolWithTag(Entry, WFP_TAG);
    return STATUS_QUOTA_EXCEEDED;
}

NTSTATUS NTAPI
FwpmBfeStateUnsubscribeChanges0(HANDLE Handle)
{
    ULONG Index;
    BFE_SUBSCRIPTION *Entry = NULL;

    if (InterlockedCompareExchangePointer(&NotifyingThread, NULL, NULL) == PsGetCurrentThread())
        return STATUS_INVALID_DEVICE_STATE;
    ExAcquireFastMutex(&SubscriberLock);
    for (Index = 0; Index < RTL_NUMBER_OF(Subscribers); Index++)
    {
        if (Subscribers[Index] && Subscribers[Index]->Id == Handle)
        {
            Entry = Subscribers[Index];
            Subscribers[Index] = NULL;
            break;
        }
    }
    ExReleaseFastMutex(&SubscriberLock);
    if (!Entry)
        return STATUS_INVALID_HANDLE;
    ExWaitForRundownProtectionRelease(&Entry->Rundown);
    ObDereferenceObject(Entry->Device);
    ExFreePoolWithTag(Entry, WFP_TAG);
    return STATUS_SUCCESS;
}
