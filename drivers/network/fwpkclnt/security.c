/*
 * PROJECT:     LiberNT WFP kernel client
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Security-descriptor entry points for the object kinds WFP does not keep
 * COPYRIGHT:   Copyright 2027 Ahmed ARIF <arif.ing@outlook.com>
 */

/*
 * The engine keeps a security descriptor for the objects it stores - the engine itself,
 * providers, sublayers, callouts, filters and provider contexts - and those entry points
 * live in netio beside that store.
 *
 * The object kinds below are different: the engine has nowhere to keep a descriptor for
 * them, because it does not keep the objects either. Connections and ALE endpoints are
 * state the data path owns, layers are built in and carry no per-object descriptor, and
 * the vSwitch event surface has no implementation at all. Answering a query about a
 * descriptor that does not exist would mean inventing one, so each of these refuses.
 *
 * The refusal is the point of this file. Without it these exports are generated stubs
 * that raise, and a raise at DISPATCH_LEVEL - where a callout may well be running - is a
 * bug check, not an error a caller can handle. STATUS_NOT_SUPPORTED lets a third-party
 * filter discover at run time that the object kind has no descriptor and carry on.
 *
 * The query side clears every output before returning. A caller that ignores the status
 * and frees what it was handed would otherwise free a pointer nobody wrote.
 */

#include <ntifs.h>
#include <ndis.h>
#include <fwpsk.h>
#include <fwpmk.h>

static
VOID
FwpkClearSecurityOutputs(
    _Out_opt_ PSID *SidOwner,
    _Out_opt_ PSID *SidGroup,
    _Out_opt_ PACL *Dacl,
    _Out_opt_ PACL *Sacl,
    _Out_opt_ PSECURITY_DESCRIPTOR *SecurityDescriptor)
{
    if (SidOwner != NULL) *SidOwner = NULL;
    if (SidGroup != NULL) *SidGroup = NULL;
    if (Dacl != NULL) *Dacl = NULL;
    if (Sacl != NULL) *Sacl = NULL;
    if (SecurityDescriptor != NULL) *SecurityDescriptor = NULL;
}

#define FWPK_REFUSE_GET(Name)                                     \
    NTSTATUS NTAPI Name(                                          \
        _In_ HANDLE engineHandle,                                 \
        _In_ SECURITY_INFORMATION securityInfo,                   \
        _Outptr_result_maybenull_ PSID *sidOwner,                 \
        _Outptr_result_maybenull_ PSID *sidGroup,                 \
        _Outptr_result_maybenull_ PACL *dacl,                     \
        _Outptr_result_maybenull_ PACL *sacl,                     \
        _Outptr_ PSECURITY_DESCRIPTOR *securityDescriptor)        \
    {                                                             \
        UNREFERENCED_PARAMETER(engineHandle);                     \
        UNREFERENCED_PARAMETER(securityInfo);                     \
        FwpkClearSecurityOutputs(sidOwner, sidGroup, dacl, sacl,  \
                                 securityDescriptor);             \
        return STATUS_NOT_SUPPORTED;                              \
    }

#define FWPK_REFUSE_SET(Name)                                     \
    NTSTATUS NTAPI Name(                                          \
        _In_ HANDLE engineHandle,                                 \
        _In_ SECURITY_INFORMATION securityInfo,                   \
        _In_opt_ const SID *sidOwner,                             \
        _In_opt_ const SID *sidGroup,                             \
        _In_opt_ const ACL *dacl,                                 \
        _In_opt_ const ACL *sacl)                                 \
    {                                                             \
        UNREFERENCED_PARAMETER(engineHandle);                     \
        UNREFERENCED_PARAMETER(securityInfo);                     \
        UNREFERENCED_PARAMETER(sidOwner);                         \
        UNREFERENCED_PARAMETER(sidGroup);                         \
        UNREFERENCED_PARAMETER(dacl);                             \
        UNREFERENCED_PARAMETER(sacl);                             \
        return STATUS_NOT_SUPPORTED;                              \
    }

/* Connection state belongs to the data path, which keeps no descriptor for it. */
FWPK_REFUSE_GET(FwpmConnectionGetSecurityInfo0)
FWPK_REFUSE_SET(FwpmConnectionSetSecurityInfo0)

/* The ALE endpoint table is data-path state as well. */
FWPK_REFUSE_GET(FwpsAleEndpointGetSecurityInfo0)
FWPK_REFUSE_SET(FwpsAleEndpointSetSecurityInfo0)

/* There is no vSwitch event surface to secure. */
FWPK_REFUSE_GET(FwpmvSwitchEventsGetSecurityInfo0)
FWPK_REFUSE_SET(FwpmvSwitchEventsSetSecurityInfo0)

/*
 * Layers are built in: the set of layers is fixed at compile time and a layer carries no
 * descriptor of its own, so there is nothing to read or write per key.
 */
NTSTATUS
NTAPI
FwpmLayerGetSecurityInfoByKey0(
    _In_ HANDLE engineHandle,
    _In_opt_ const GUID *key,
    _In_ SECURITY_INFORMATION securityInfo,
    _Outptr_result_maybenull_ PSID *sidOwner,
    _Outptr_result_maybenull_ PSID *sidGroup,
    _Outptr_result_maybenull_ PACL *dacl,
    _Outptr_result_maybenull_ PACL *sacl,
    _Outptr_ PSECURITY_DESCRIPTOR *securityDescriptor)
{
    UNREFERENCED_PARAMETER(engineHandle);
    UNREFERENCED_PARAMETER(key);
    UNREFERENCED_PARAMETER(securityInfo);

    FwpkClearSecurityOutputs(sidOwner, sidGroup, dacl, sacl, securityDescriptor);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
FwpmLayerSetSecurityInfoByKey0(
    _In_ HANDLE engineHandle,
    _In_opt_ const GUID *key,
    _In_ SECURITY_INFORMATION securityInfo,
    _In_opt_ const SID *sidOwner,
    _In_opt_ const SID *sidGroup,
    _In_opt_ const ACL *dacl,
    _In_opt_ const ACL *sacl)
{
    UNREFERENCED_PARAMETER(engineHandle);
    UNREFERENCED_PARAMETER(key);
    UNREFERENCED_PARAMETER(securityInfo);
    UNREFERENCED_PARAMETER(sidOwner);
    UNREFERENCED_PARAMETER(sidGroup);
    UNREFERENCED_PARAMETER(dacl);
    UNREFERENCED_PARAMETER(sacl);

    return STATUS_NOT_SUPPORTED;
}
