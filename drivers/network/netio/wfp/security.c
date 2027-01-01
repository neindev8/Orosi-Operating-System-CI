/*
 * PROJECT:     LiberNT WFP engine
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     The engine's own security descriptor and the entry points that read and write it
 * COPYRIGHT:   Copyright 2027 Ahmed ARIF <arif.ing@outlook.com>
 */

/*
 * The descriptor itself is laid out by the Rust side (wfp/pend-rs, sdbuild.rs) from the masks and
 * aces measured on Windows 11 26100. This file owns its memory and its lifetime, and asks the
 * kernel - never Rust, and never itself - whether a caller may read or write it.
 *
 * It is built once, in WfpInitialize, rather than at the first query. Built lazily, two callers
 * arriving together would either race to allocate it or need a second lock to stop them, and the
 * descriptor cannot change between boot and first use anyway.
 *
 * It is never freed, because netio has no unload path to free it from - the net buffer list pool
 * beside it is not freed either. That is the existing shape of the driver's one-time state rather
 * than an oversight here; when an unload path appears this allocation belongs in it.
 *
 * ON WHO IS ACTUALLY CHECKED. A kernel-mode caller of these exports is a driver, and
 * SeAccessCheck grants a KernelMode caller everything - which is right, and is what Windows does.
 * The access check here therefore bites on the user-mode path, which arrives through the WFP
 * device's ioctl with PreviousMode UserMode, and that is the path measured on Windows: a standard
 * user opening the engine SUCCEEDS (the engine grants Everyone the classify and open rights) and
 * then gets access denied from everything else. We report STATUS_ACCESS_DENIED, which is the
 * Win32 ERROR_ACCESS_DENIED that the measurement saw - NOT an FWP_E_ code, which is what a reader
 * of the FWP error list would reach for first.
 */

#include "wfp.h"
#include <reactos/debug.h>

/* sdbuild.rs */
NTSTATUS __cdecl WfpSdBuildEngineDescriptor(PUCHAR Out, ULONG OutCap, PULONG OutLen);
ULONG __cdecl WfpSdEngineDescriptorBytes(VOID);

/*
 * The engine descriptor. Allocated once and never reallocated in place: a Set swaps a whole new
 * allocation in under WfpLock and frees the old one afterwards, so a reader that already has the
 * pointer is never looking at memory being rewritten under it.
 */
static PUCHAR WfpEngineSd;
static ULONG WfpEngineSdBytes;

/*
 * WFP rights are specific, not generic: nothing in a descriptor built here carries a GENERIC_ bit.
 * A caller may still ask with one, so the mapping exists - and it maps generic-all to the full
 * measured administrator mask rather than to GENERIC_ALL, so that asking generically cannot
 * obtain more than the most privileged measured ace grants.
 */
#define WFP_ACTRL_ALL        0x000007FF
#define WFP_ACTRL_READ_ALL   0x000003F4
static const GENERIC_MAPPING WfpGenericMapping =
{
    STANDARD_RIGHTS_READ | WFP_ACTRL_READ_ALL,
    STANDARD_RIGHTS_WRITE | WFP_ACTRL_ALL,
    STANDARD_RIGHTS_EXECUTE,
    STANDARD_RIGHTS_ALL | WFP_ACTRL_ALL
};

/*
 * Builds the engine descriptor. Called from WfpInitialize, once, before anything can query it.
 * A failure here is not fatal to the engine: every query then reports that there is no descriptor,
 * which is honest, rather than the engine refusing to start.
 */
VOID
WfpSecurityInitialize(VOID)
{
    ULONG Bytes = WfpSdEngineDescriptorBytes();
    ULONG Written = 0;
    PUCHAR Sd;
    NTSTATUS Status;

    Sd = ExAllocatePoolZero(NonPagedPoolNx, Bytes, WFP_TAG);
    if (Sd == NULL)
    {
        DbgPrint("WFP: no memory for the engine security descriptor\n");
        return;
    }

    Status = WfpSdBuildEngineDescriptor(Sd, Bytes, &Written);
    if (!NT_SUCCESS(Status) || Written == 0)
    {
        DbgPrint("WFP: the engine security descriptor could not be built: %lx\n", Status);
        ExFreePoolWithTag(Sd, WFP_TAG);
        return;
    }

    WfpEngineSd = Sd;
    WfpEngineSdBytes = Written;
}

/*
 * Asks the kernel whether the calling subject holds Desired against Sd.
 *
 * The decision is SeAccessCheck's alone. A KernelMode caller is granted everything by it, which is
 * deliberate: these are kernel exports and a driver calling them is already privileged.
 */
static
NTSTATUS
WfpSecurityCheck(
    _In_ PSECURITY_DESCRIPTOR Sd,
    _In_ ACCESS_MASK Desired)
{
    SECURITY_SUBJECT_CONTEXT Subject;
    ACCESS_MASK Granted = 0;
    NTSTATUS Status = STATUS_ACCESS_DENIED;
    BOOLEAN Allowed;

    PAGED_CODE();

    SeCaptureSubjectContext(&Subject);
    SeLockSubjectContext(&Subject);

    Allowed = SeAccessCheck(Sd,
                            &Subject,
                            TRUE,
                            Desired,
                            0,
                            NULL,
                            (PGENERIC_MAPPING)&WfpGenericMapping,
                            ExGetPreviousMode(),
                            &Granted,
                            &Status);

    SeUnlockSubjectContext(&Subject);
    SeReleaseSubjectContext(&Subject);

    /* SeAccessCheck reports the reason in Status; do not invent a different one. */
    return Allowed ? STATUS_SUCCESS : Status;
}

/*
 * Hands back a copy of Sd, with the parts the caller asked for pointed into that copy.
 *
 * The caller frees the copy with FwpmFreeMemory0 and nothing else: the SID and ACL pointers are
 * interior to it, exactly as the documented contract says, so freeing any of them would be
 * freeing the middle of an allocation.
 */
static
NTSTATUS
WfpSecurityCopyOut(
    _In_reads_bytes_(Bytes) PUCHAR Sd,
    _In_ ULONG Bytes,
    _In_ SECURITY_INFORMATION Information,
    _Outptr_result_maybenull_ PSID *SidOwner,
    _Outptr_result_maybenull_ PSID *SidGroup,
    _Outptr_result_maybenull_ PACL *Dacl,
    _Outptr_result_maybenull_ PACL *Sacl,
    _Outptr_ PSECURITY_DESCRIPTOR *SecurityDescriptor)
{
    PISECURITY_DESCRIPTOR_RELATIVE Copy;

    Copy = ExAllocatePoolWithTag(NonPagedPoolNx, Bytes, WFP_TAG);
    if (Copy == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyMemory(Copy, Sd, Bytes);

    *SecurityDescriptor = Copy;

    /* Only what was asked for is pointed at; the rest stay NULL even though the copy holds them. */
    if (SidOwner != NULL && (Information & OWNER_SECURITY_INFORMATION) && Copy->Owner != 0)
    {
        *SidOwner = (PSID)((PUCHAR)Copy + Copy->Owner);
    }
    if (SidGroup != NULL && (Information & GROUP_SECURITY_INFORMATION) && Copy->Group != 0)
    {
        *SidGroup = (PSID)((PUCHAR)Copy + Copy->Group);
    }
    if (Dacl != NULL && (Information & DACL_SECURITY_INFORMATION) && Copy->Dacl != 0)
    {
        *Dacl = (PACL)((PUCHAR)Copy + Copy->Dacl);
    }
    if (Sacl != NULL && (Information & SACL_SECURITY_INFORMATION) && Copy->Sacl != 0)
    {
        *Sacl = (PACL)((PUCHAR)Copy + Copy->Sacl);
    }
    return STATUS_SUCCESS;
}

/* The access a query needs, by what it asks to see. Reading a SACL is the audit policy and needs
   the privilege rather than a right, which we do not grant at all yet - so asking for one is
   refused outright instead of quietly returning a descriptor without it. */
static
NTSTATUS
WfpSecurityQueryAccess(
    _In_ SECURITY_INFORMATION Information,
    _Out_ PACCESS_MASK Desired)
{
    if (Information & SACL_SECURITY_INFORMATION)
    {
        return STATUS_PRIVILEGE_NOT_HELD;
    }
    if ((Information & (OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION |
                        DACL_SECURITY_INFORMATION)) == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *Desired = READ_CONTROL;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
FwpmEngineGetSecurityInfo0(
    _In_ HANDLE engineHandle,
    _In_ SECURITY_INFORMATION securityInfo,
    _Outptr_result_maybenull_ PSID *sidOwner,
    _Outptr_result_maybenull_ PSID *sidGroup,
    _Outptr_result_maybenull_ PACL *dacl,
    _Outptr_result_maybenull_ PACL *sacl,
    _Outptr_ PSECURITY_DESCRIPTOR *securityDescriptor)
{
    ACCESS_MASK Desired = 0;
    NTSTATUS Status;
    KIRQL OldIrql;
    PUCHAR Sd;
    ULONG Bytes;

    PAGED_CODE();

    if (securityDescriptor == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Cleared first: a caller that ignores the status must not be left holding stale pointers. */
    *securityDescriptor = NULL;
    if (sidOwner != NULL) *sidOwner = NULL;
    if (sidGroup != NULL) *sidGroup = NULL;
    if (dacl != NULL) *dacl = NULL;
    if (sacl != NULL) *sacl = NULL;

    Status = WfpSecurityQueryAccess(securityInfo, &Desired);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    WfpInitialize();

    /*
     * The handle check and taking the descriptor happen under the one lock, as every other entry
     * point here does it. The lock is then dropped before the access check, because SeAccessCheck
     * must run at PASSIVE_LEVEL and a spin lock raises to DISPATCH_LEVEL.
     *
     * Holding this pointer with the lock dropped is safe for ONE reason only: WfpEngineSd is
     * published once at initialisation and is never freed, so there is nothing to race with. It
     * is NOT safe merely because a writer would swap the pointer rather than rewrite the bytes -
     * a writer that swapped the pointer and freed the old descriptor would leave this reader on
     * freed memory, which is a use-after-free that this comment would otherwise appear to bless.
     * Anything that ever makes this descriptor replaceable needs a reference count or a rundown
     * protection around the read, or must deliberately leak the old descriptor.
     */
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (!WfpSessionExistsLocked(engineHandle))
    {
        KeReleaseSpinLock(&WfpLock, OldIrql);
        return STATUS_INVALID_HANDLE;
    }
    Sd = WfpEngineSd;
    Bytes = WfpEngineSdBytes;
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (Sd == NULL)
    {
        return STATUS_NOT_FOUND;
    }

    Status = WfpSecurityCheck(Sd, Desired);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    return WfpSecurityCopyOut(Sd, Bytes, securityInfo, sidOwner, sidGroup, dacl, sacl,
                              securityDescriptor);
}

/*
 * Writing the engine descriptor is not implemented, and this refuses rather than reporting a
 * success it did not perform.
 *
 * It deliberately refuses BEFORE any access check. Checking first and refusing afterwards would
 * answer a different question than it appears to: a caller could tell WRITE_DAC from its absence
 * by whether it got access-denied or not-supported, which is an oracle for the engine's own
 * descriptor. Applying a new descriptor means composing it from the caller's parts, validating it,
 * swapping it under WfpLock and freeing the old one once no reader can hold it; that arrives with
 * the per-object store, and the check belongs with it.
 */
NTSTATUS
NTAPI
FwpmEngineSetSecurityInfo0(
    _In_ HANDLE engineHandle,
    _In_ SECURITY_INFORMATION securityInfo,
    _In_opt_ const SID *sidOwner,
    _In_opt_ const SID *sidGroup,
    _In_opt_ const ACL *dacl,
    _In_opt_ const ACL *sacl)
{
    UNREFERENCED_PARAMETER(engineHandle);
    UNREFERENCED_PARAMETER(securityInfo);
    UNREFERENCED_PARAMETER(sidOwner);
    UNREFERENCED_PARAMETER(sidGroup);
    UNREFERENCED_PARAMETER(dacl);
    UNREFERENCED_PARAMETER(sacl);

    return STATUS_NOT_SUPPORTED;
}
