/*
 * PROJECT:     LiberNT PSDK headers
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform user-mode management API
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#pragma once
#define _FWPMU_

#ifdef _KRPCENV_
#define FWPMU_KRPCENV_DEFINED
#endif

#ifdef GUID_DEFS_ONLY
#include <fwpmk.h>
#else
#define GUID_DEFS_ONLY
#include <fwpmk.h>
#undef GUID_DEFS_ONLY
#endif

#ifndef FWPMU_KRPCENV_DEFINED
#undef _KRPCENV_
#endif
#undef FWPMU_KRPCENV_DEFINED

#ifndef GUID_DEFS_ONLY

#ifdef __cplusplus
extern "C" {
#endif

#define FWPM_TXN_READ_ONLY (0x00000001)

void
WINAPI
FwpmFreeMemory0(
    _Inout_ void **p);

DWORD
WINAPI
FwpmEngineOpen0(
    _In_opt_ const wchar_t *serverName,
    _In_ UINT32 authnService,
    _In_opt_ SEC_WINNT_AUTH_IDENTITY_W *authIdentity,
    _In_opt_ const FWPM_SESSION0 *session,
    _Out_ HANDLE *engineHandle);

DWORD
WINAPI
FwpmEngineClose0(
    _Inout_ HANDLE engineHandle);

DWORD
WINAPI
FwpmTransactionBegin0(
    _In_ HANDLE engineHandle,
    _In_ UINT32 flags);

DWORD
WINAPI
FwpmTransactionCommit0(
    _In_ HANDLE engineHandle);

DWORD
WINAPI
FwpmTransactionAbort0(
    _In_ HANDLE engineHandle);

DWORD
WINAPI
FwpmProviderAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_PROVIDER0 *provider,
    _In_opt_ PSECURITY_DESCRIPTOR sd);

DWORD WINAPI
FwpmProviderContextAdd0(HANDLE Engine, const FWPM_PROVIDER_CONTEXT0 *Context,
                        PSECURITY_DESCRIPTOR Security, UINT64 *Id);

DWORD WINAPI
FwpmProviderContextGetById0(HANDLE Engine, UINT64 Id, FWPM_PROVIDER_CONTEXT0 **Context);

DWORD WINAPI
FwpmProviderContextDeleteById0(HANDLE Engine, UINT64 Id);

DWORD WINAPI
FwpmProviderCreateEnumHandle0(HANDLE Engine, const FWPM_PROVIDER_ENUM_TEMPLATE0 *Template, HANDLE *Handle);

DWORD WINAPI
FwpmProviderDestroyEnumHandle0(HANDLE Engine, HANDLE Handle);

DWORD WINAPI
FwpmProviderEnum0(HANDLE Engine, HANDLE Handle, UINT32 Requested,
                  FWPM_PROVIDER0 ***Entries, UINT32 *Count);

DWORD WINAPI
FwpmSubLayerCreateEnumHandle0(HANDLE Engine, const FWPM_SUBLAYER_ENUM_TEMPLATE0 *Template, HANDLE *Handle);

DWORD WINAPI
FwpmSubLayerDestroyEnumHandle0(HANDLE Engine, HANDLE Handle);

DWORD WINAPI
FwpmSubLayerEnum0(HANDLE Engine, HANDLE Handle, UINT32 Requested,
                  FWPM_SUBLAYER0 ***Entries, UINT32 *Count);

DWORD
WINAPI
FwpmProviderGetByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key,
    _Outptr_ FWPM_PROVIDER0 **provider);

DWORD
WINAPI
FwpmProviderDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key);

DWORD
WINAPI
FwpmSubLayerAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_SUBLAYER0 *subLayer,
    _In_opt_ PSECURITY_DESCRIPTOR sd);

DWORD
WINAPI
FwpmSubLayerDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key);

DWORD
WINAPI
FwpmSubLayerGetByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key,
    _Outptr_ FWPM_SUBLAYER0 **subLayer);

DWORD WINAPI FwpmCalloutCreateEnumHandle0(HANDLE, const FWPM_CALLOUT_ENUM_TEMPLATE0 *, HANDLE *);
DWORD WINAPI FwpmCalloutDestroyEnumHandle0(HANDLE, HANDLE);
DWORD WINAPI FwpmCalloutEnum0(HANDLE, HANDLE, UINT32, FWPM_CALLOUT0 ***, UINT32 *);
DWORD WINAPI FwpmCalloutGetByKey0(HANDLE, const GUID *, FWPM_CALLOUT0 **);
DWORD WINAPI FwpmCalloutGetById0(HANDLE, UINT32, FWPM_CALLOUT0 **);

DWORD
WINAPI
FwpmCalloutAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_CALLOUT0 *callout,
    _In_opt_ PSECURITY_DESCRIPTOR sd,
    _Out_opt_ UINT32 *id);

DWORD
WINAPI
FwpmCalloutDeleteById0(
    _In_ HANDLE engineHandle,
    _In_ UINT32 id);

DWORD
WINAPI
FwpmCalloutDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key);

DWORD WINAPI FwpmFilterGetById0(HANDLE, UINT64, FWPM_FILTER0 **);
DWORD WINAPI FwpmFilterGetByKey0(HANDLE, const GUID *, FWPM_FILTER0 **);
DWORD WINAPI FwpmFilterCreateEnumHandle0(HANDLE, const FWPM_FILTER_ENUM_TEMPLATE0 *, HANDLE *);
DWORD WINAPI FwpmFilterDestroyEnumHandle0(HANDLE, HANDLE);
DWORD WINAPI FwpmFilterEnum0(HANDLE, HANDLE, UINT32, FWPM_FILTER0 ***, UINT32 *);

DWORD
WINAPI
FwpmFilterAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_FILTER0 *filter,
    _In_opt_ PSECURITY_DESCRIPTOR sd,
    _Out_opt_ UINT64 *id);

DWORD
WINAPI
FwpmFilterDeleteById0(
    _In_ HANDLE engineHandle,
    _In_ UINT64 id);

DWORD
WINAPI
FwpmFilterDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key);

DWORD WINAPI
IPsecSaContextCreate0(HANDLE Engine, const IPSEC_TRAFFIC0 *Traffic, UINT64 *InboundFilterId, UINT64 *Id);

DWORD WINAPI
IPsecSaContextDeleteById0(HANDLE Engine, UINT64 Id);

DWORD WINAPI IPsecSaContextCreateEnumHandle0(HANDLE, const IPSEC_SA_CONTEXT_ENUM_TEMPLATE0 *, HANDLE *);
DWORD WINAPI IPsecSaContextDestroyEnumHandle0(HANDLE, HANDLE);
DWORD WINAPI IPsecSaContextEnum0(HANDLE, HANDLE, UINT32, IPSEC_SA_CONTEXT0 ***, UINT32 *);

DWORD WINAPI
IPsecSaContextGetById0(HANDLE Engine, UINT64 Id, IPSEC_SA_CONTEXT0 **Context);

DWORD
WINAPI
FwpmGetAppIdFromFileName0(
    _In_ PCWSTR fileName,
    _Outptr_ FWP_BYTE_BLOB **appId);

#ifdef __cplusplus
}
#endif

#endif
