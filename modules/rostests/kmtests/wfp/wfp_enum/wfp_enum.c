/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform management enumeration test (FwpmProvider/SubLayer
 *              GetByKey0, FwpmProvider/SubLayer/Callout/Filter*EnumHandle0 and *Enum0),
 *              kernel side
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_enum.h"

DEFINE_GUID(WFPENUM_PROVIDER,  0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x01);
DEFINE_GUID(WFPENUM_SUBLAYER1, 0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x02);
DEFINE_GUID(WFPENUM_SUBLAYER2, 0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x03);
DEFINE_GUID(WFPENUM_CALLOUT1,  0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x04);
DEFINE_GUID(WFPENUM_CALLOUT2,  0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x05);
DEFINE_GUID(WFPENUM_FILTER1,   0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x06);
DEFINE_GUID(WFPENUM_FILTER2,   0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x07);
DEFINE_GUID(WFPENUM_FILTER3,   0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x08);
DEFINE_GUID(WFPENUM_UNKNOWN,   0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x09);
DEFINE_GUID(WFPENUM_HUGE,      0x6a0c5e31, 0x2b8d, 0x4c1e, 0x9f, 0x47, 0x03, 0xd2, 0x5a, 0x71, 0xe8, 0x0a);

#define WFPENUM_PORT 47400

static KMT_MESSAGE_HANDLER TestMessageHandler;

static UINT32 CalloutId[2];

static
VOID
NTAPI
Classify(
    _In_ const FWPS_INCOMING_VALUES0 *Values,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _Inout_opt_ PVOID LayerData,
    _In_opt_ const void *ClassifyContext,
    _In_ const FWPS_FILTER3 *Filter,
    _In_ UINT64 FlowContext,
    _Inout_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    UNREFERENCED_PARAMETER(Values);
    UNREFERENCED_PARAMETER(Metadata);
    UNREFERENCED_PARAMETER(LayerData);
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    ClassifyOut->actionType = FWP_ACTION_CONTINUE;
}

static
NTSTATUS
NTAPI
Notify(
    _In_ FWPS_CALLOUT_NOTIFY_TYPE NotifyType,
    _In_ const GUID *FilterKey,
    _Inout_ FWPS_FILTER3 *Filter)
{
    UNREFERENCED_PARAMETER(NotifyType);
    UNREFERENCED_PARAMETER(FilterKey);
    UNREFERENCED_PARAMETER(Filter);
    return STATUS_SUCCESS;
}

/* What one enumeration returned of this test's objects */
typedef struct _SEEN
{
    ULONG Total;
    ULONG Ours[3];      /* by index of the key in the list given */
    ULONG Calls;
} SEEN;

static
VOID
CountKeys(
    _Inout_ SEEN *Seen,
    _In_ const GUID *Key,
    _In_reads_(3) const GUID *Keys[3])
{
    ULONG Index;

    Seen->Total++;
    for (Index = 0; Index < 3; Index++)
    {
        if (Keys[Index] != NULL && IsEqualGUID(Key, Keys[Index]))
        {
            Seen->Ours[Index]++;
        }
    }
}

static
BOOLEAN
SameString(
    _In_opt_ PCWSTR A,
    _In_ PCWSTR B)
{
    return A != NULL && wcscmp(A, B) == 0;
}

static
NTSTATUS
AddObjects(
    _In_ HANDLE Engine)
{
    static UINT8 Data[4] = { 'a', 'b', 'c', 'd' };
    FWPM_PROVIDER0 Provider;
    FWPM_SUBLAYER0 SubLayer;
    FWPM_CALLOUT0 Callout;
    FWPM_FILTER0 Filter;
    FWPM_FILTER_CONDITION0 Condition;
    FWP_RANGE0 Range;
    GUID ProviderKey = WFPENUM_PROVIDER;
    NTSTATUS Status;

    RtlZeroMemory(&Provider, sizeof(Provider));
    Provider.providerKey = WFPENUM_PROVIDER;
    Provider.displayData.name = L"WfpEnum provider";
    Provider.displayData.description = L"the one the other objects point at";
    Provider.providerData.size = sizeof(Data);
    Provider.providerData.data = Data;
    Provider.serviceName = L"WfpEnumSvc";
    Status = FwpmProviderAdd0(Engine, &Provider, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    RtlZeroMemory(&SubLayer, sizeof(SubLayer));
    SubLayer.subLayerKey = WFPENUM_SUBLAYER1;
    SubLayer.displayData.name = L"WfpEnum sublayer one";
    SubLayer.displayData.description = L"the first";
    SubLayer.providerKey = &ProviderKey;
    SubLayer.providerData.size = sizeof(Data);
    SubLayer.providerData.data = Data;
    SubLayer.weight = 0x4321;
    Status = FwpmSubLayerAdd0(Engine, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    RtlZeroMemory(&SubLayer, sizeof(SubLayer));
    SubLayer.subLayerKey = WFPENUM_SUBLAYER2;
    SubLayer.displayData.name = L"WfpEnum sublayer two";
    SubLayer.weight = 0x4322;
    Status = FwpmSubLayerAdd0(Engine, &SubLayer, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = WFPENUM_CALLOUT1;
    Callout.displayData.name = L"WfpEnum callout one";
    Callout.providerKey = &ProviderKey;
    Callout.applicableLayer = FWPM_LAYER_ALE_AUTH_CONNECT_V4;
    Status = FwpmCalloutAdd0(Engine, &Callout, NULL, &CalloutId[0]);
    ok_eq_hex(Status, STATUS_SUCCESS);

    RtlZeroMemory(&Callout, sizeof(Callout));
    Callout.calloutKey = WFPENUM_CALLOUT2;
    Callout.displayData.name = L"WfpEnum callout two";
    Callout.applicableLayer = FWPM_LAYER_STREAM_V4;
    Status = FwpmCalloutAdd0(Engine, &Callout, NULL, &CalloutId[1]);
    ok_eq_hex(Status, STATUS_SUCCESS);

    /* F1: BLOCK remote port 47400, provider, in sublayer one */
    RtlZeroMemory(&Filter, sizeof(Filter));
    RtlZeroMemory(&Condition, sizeof(Condition));
    Condition.fieldKey = FWPM_CONDITION_IP_REMOTE_PORT;
    Condition.matchType = FWP_MATCH_EQUAL;
    Condition.conditionValue.type = FWP_UINT16;
    Condition.conditionValue.uint16 = WFPENUM_PORT;
    Filter.filterKey = WFPENUM_FILTER1;
    Filter.displayData.name = L"WfpEnum filter one";
    Filter.providerKey = &ProviderKey;
    Filter.layerKey = FWPM_LAYER_ALE_AUTH_CONNECT_V4;
    Filter.subLayerKey = WFPENUM_SUBLAYER1;
    Filter.weight.type = FWP_EMPTY;
    Filter.action.type = FWP_ACTION_BLOCK;
    Filter.numFilterConditions = 1;
    Filter.filterCondition = &Condition;
    Status = FwpmFilterAdd0(Engine, &Filter, NULL, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    /* F2: callout one for remote ports 47000-48000 */
    RtlZeroMemory(&Range, sizeof(Range));
    Range.valueLow.type = FWP_UINT16;
    Range.valueLow.uint16 = 47000;
    Range.valueHigh.type = FWP_UINT16;
    Range.valueHigh.uint16 = 48000;
    Condition.matchType = FWP_MATCH_RANGE;
    Condition.conditionValue.type = FWP_RANGE_TYPE;
    Condition.conditionValue.rangeValue = &Range;
    Filter.filterKey = WFPENUM_FILTER2;
    Filter.displayData.name = L"WfpEnum filter two";
    Filter.providerKey = NULL;
    Filter.action.type = FWP_ACTION_CALLOUT_TERMINATING;
    Filter.action.calloutKey = WFPENUM_CALLOUT1;
    Status = FwpmFilterAdd0(Engine, &Filter, NULL, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);

    /* F3: callout two at the stream layer, no conditions, sublayer two */
    Filter.filterKey = WFPENUM_FILTER3;
    Filter.displayData.name = L"WfpEnum filter three";
    Filter.layerKey = FWPM_LAYER_STREAM_V4;
    Filter.subLayerKey = WFPENUM_SUBLAYER2;
    Filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    Filter.action.calloutKey = WFPENUM_CALLOUT2;
    Filter.numFilterConditions = 0;
    Filter.filterCondition = NULL;
    Status = FwpmFilterAdd0(Engine, &Filter, NULL, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return Status;
}

static
VOID
TestProviderGet(
    _In_ HANDLE Engine)
{
    FWPM_PROVIDER0 *Provider = NULL;
    NTSTATUS Status;

    Status = FwpmProviderGetByKey0(Engine, &WFPENUM_PROVIDER, &Provider);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (Provider != NULL)
    {
        ok(IsEqualGUID(&Provider->providerKey, &WFPENUM_PROVIDER), "wrong provider key\n");
        ok(SameString(Provider->displayData.name, L"WfpEnum provider"),
           "name %S\n", Provider->displayData.name);
        ok(SameString(Provider->displayData.description, L"the one the other objects point at"),
           "description %S\n", Provider->displayData.description);
        ok(SameString(Provider->serviceName, L"WfpEnumSvc"), "serviceName %S\n", Provider->serviceName);
        ok_eq_ulong(Provider->providerData.size, 4UL);
        ok(Provider->providerData.data != NULL && !memcmp(Provider->providerData.data, "abcd", 4),
           "wrong provider data\n");
        ok_eq_ulong(Provider->flags, 0UL);
        FwpmFreeMemory0((PVOID *)&Provider);
        ok(Provider == NULL, "not cleared\n");
    }

    Provider = (PVOID)1;
    Status = FwpmProviderGetByKey0(Engine, &WFPENUM_UNKNOWN, &Provider);
    ok_eq_hex(Status, STATUS_FWP_PROVIDER_NOT_FOUND);
    ok(Provider == NULL, "output not cleared: %p\n", Provider);
    Status = FwpmProviderGetByKey0(Engine, NULL, &Provider);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);
    Status = FwpmProviderGetByKey0(Engine, &WFPENUM_PROVIDER, NULL);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);
}

/* Several at a time, unlike the sublayers above: a batch must not lose or repeat one. */
static
VOID
TestProviderEnum(
    _In_ HANDLE Engine)
{
    const GUID *Keys[3] = { &WFPENUM_PROVIDER, NULL, NULL };
    FWPM_PROVIDER_ENUM_TEMPLATE0 Template;
    FWPM_PROVIDER0 **Entries;
    HANDLE Enum = NULL;
    UINT32 Returned, Index;
    NTSTATUS Status;
    SEEN Seen;

    RtlZeroMemory(&Seen, sizeof(Seen));
    RtlZeroMemory(&Template, sizeof(Template));
    /* The template holds one reserved field: given or not, every provider comes back. */
    Status = FwpmProviderCreateEnumHandle0(Engine, &Template, &Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return;
    }
    for (Seen.Calls = 0; Seen.Calls < 1000; Seen.Calls++)
    {
        Entries = NULL;
        Returned = 0xFFFF;
        Status = FwpmProviderEnum0(Engine, Enum, 4, &Entries, &Returned);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status) || Returned == 0)
        {
            ok(Returned == 0, "Returned %u\n", Returned);
            break;
        }
        ok(Returned <= 4, "Returned %u for four asked\n", Returned);
        for (Index = 0; Index < Returned; Index++)
        {
            ok(Entries != NULL && Entries[Index] != NULL &&
               Entries[Index]->displayData.name != NULL, "no entry or name\n");
            if (Entries == NULL || Entries[Index] == NULL)
            {
                continue;
            }
            CountKeys(&Seen, &Entries[Index]->providerKey, Keys);
            if (IsEqualGUID(&Entries[Index]->providerKey, &WFPENUM_PROVIDER))
            {
                ok(SameString(Entries[Index]->displayData.name, L"WfpEnum provider"),
                   "name %S\n", Entries[Index]->displayData.name);
                ok(SameString(Entries[Index]->serviceName, L"WfpEnumSvc"),
                   "serviceName %S\n", Entries[Index]->serviceName);
            }
        }
        if (Entries != NULL)
        {
            FwpmFreeMemory0((PVOID *)&Entries);
        }
    }
    /* Exactly once, however the batches fell. */
    ok_eq_ulong(Seen.Ours[0], 1UL);

    Status = FwpmProviderDestroyEnumHandle0(Engine, Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = FwpmProviderDestroyEnumHandle0(Engine, Enum);
    ok_eq_hex(Status, STATUS_INVALID_HANDLE);
}

static
VOID
TestSubLayerGet(
    _In_ HANDLE Engine)
{
    FWPM_SUBLAYER0 *SubLayer = NULL;
    FWPM_FILTER0 *Filter = NULL;
    NTSTATUS Status;

    Status = FwpmSubLayerGetByKey0(Engine, &WFPENUM_SUBLAYER1, &SubLayer);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (SubLayer != NULL)
    {
        ok(IsEqualGUID(&SubLayer->subLayerKey, &WFPENUM_SUBLAYER1), "wrong sublayer key\n");
        ok(SameString(SubLayer->displayData.name, L"WfpEnum sublayer one"), "name %S\n", SubLayer->displayData.name);
        ok(SameString(SubLayer->displayData.description, L"the first"), "description %S\n", SubLayer->displayData.description);
        ok_eq_uint(SubLayer->weight, 0x4321);
        ok(SubLayer->providerKey != NULL && IsEqualGUID(SubLayer->providerKey, &WFPENUM_PROVIDER), "wrong provider\n");
        ok_eq_ulong(SubLayer->providerData.size, 4UL);
        ok(SubLayer->providerData.data != NULL && !memcmp(SubLayer->providerData.data, "abcd", 4), "wrong provider data\n");
        FwpmFreeMemory0((PVOID *)&SubLayer);
        ok(SubLayer == NULL, "not cleared\n");
    }

    SubLayer = (PVOID)1;
    Status = FwpmSubLayerGetByKey0(Engine, &WFPENUM_UNKNOWN, &SubLayer);
    ok_eq_hex(Status, STATUS_FWP_SUBLAYER_NOT_FOUND);
    ok(SubLayer == NULL, "output not cleared: %p\n", SubLayer);
    Status = FwpmSubLayerGetByKey0(Engine, NULL, &SubLayer);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);

    /* the filter's management data comes back too */
    Status = FwpmFilterGetByKey0(Engine, &WFPENUM_FILTER1, &Filter);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (Filter != NULL)
    {
        ok(SameString(Filter->displayData.name, L"WfpEnum filter one"), "name %S\n", Filter->displayData.name);
        ok(Filter->providerKey != NULL && IsEqualGUID(Filter->providerKey, &WFPENUM_PROVIDER), "wrong provider\n");
        ok_eq_ulong(Filter->numFilterConditions, 1UL);
        FwpmFreeMemory0((PVOID *)&Filter);
    }
}

/* Enumerates sublayers one at a time to the end */
static
SEEN
EnumSubLayers(
    _In_ HANDLE Engine,
    _In_opt_ const FWPM_SUBLAYER_ENUM_TEMPLATE0 *Template)
{
    const GUID *Keys[3] = { &WFPENUM_SUBLAYER1, &WFPENUM_SUBLAYER2, NULL };
    FWPM_SUBLAYER0 **Entries;
    HANDLE Enum = NULL;
    UINT32 Returned;
    NTSTATUS Status;
    SEEN Seen;

    RtlZeroMemory(&Seen, sizeof(Seen));
    Status = FwpmSubLayerCreateEnumHandle0(Engine, Template, &Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return Seen;
    }
    for (Seen.Calls = 0; Seen.Calls < 1000; Seen.Calls++)
    {
        Entries = NULL;
        Returned = 0xFFFF;
        Status = FwpmSubLayerEnum0(Engine, Enum, 1, &Entries, &Returned);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status) || Returned == 0)
        {
            ok(Returned == 0, "Returned %u\n", Returned);
            break;
        }
        ok_eq_ulong(Returned, 1UL);
        ok(Entries != NULL && Entries[0] != NULL && Entries[0]->displayData.name != NULL, "no entry or name\n");
        if (Entries != NULL && Entries[0] != NULL)
        {
            CountKeys(&Seen, &Entries[0]->subLayerKey, Keys);
            if (IsEqualGUID(&Entries[0]->subLayerKey, &WFPENUM_SUBLAYER2))
            {
                ok(SameString(Entries[0]->displayData.name, L"WfpEnum sublayer two"), "name %S\n", Entries[0]->displayData.name);
                ok(Entries[0]->providerKey == NULL, "unexpected provider\n");
                ok_eq_uint(Entries[0]->weight, 0x4322);
            }
            FwpmFreeMemory0((PVOID *)&Entries);
        }
    }
    Status = FwpmSubLayerDestroyEnumHandle0(Engine, Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return Seen;
}

static
VOID
TestSubLayerEnum(
    _In_ HANDLE Engine)
{
    FWPM_SUBLAYER_ENUM_TEMPLATE0 Template;
    GUID ProviderKey = WFPENUM_PROVIDER;
    FWPM_SUBLAYER0 **Entries = NULL;
    HANDLE Enum = NULL;
    UINT32 Returned = 0;
    NTSTATUS Status;
    SEEN Seen;

    Seen = EnumSubLayers(Engine, NULL);
    ok_eq_ulong(Seen.Ours[0], 1UL);
    ok_eq_ulong(Seen.Ours[1], 1UL);
    /* the built-in universal sublayer is there too */
    ok(Seen.Total >= 3, "Total %lu\n", Seen.Total);

    RtlZeroMemory(&Template, sizeof(Template));
    Template.providerKey = &ProviderKey;
    Seen = EnumSubLayers(Engine, &Template);
    ok_eq_ulong(Seen.Ours[0], 1UL);
    ok_eq_ulong(Seen.Ours[1], 0UL);
    ok_eq_ulong(Seen.Total, 1UL);

    /* all at once: one allocation, the array then the entries */
    Status = FwpmSubLayerCreateEnumHandle0(Engine, NULL, &Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = FwpmSubLayerEnum0(Engine, Enum, 0xFFFFFFFF, &Entries, &Returned);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Returned >= 3 && Entries != NULL, "Returned %u\n", Returned);
    if (Entries != NULL)
    {
        FwpmFreeMemory0((PVOID *)&Entries);
    }
    Status = FwpmSubLayerEnum0(Engine, Enum, 10, &Entries, &Returned);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Returned, 0UL);
    ok(Entries == NULL, "Entries %p\n", Entries);

    /* a handle is of one kind, and gone once destroyed */
    Status = FwpmFilterEnum0(Engine, Enum, 1, (FWPM_FILTER0 ***)&Entries, &Returned);
    ok_eq_hex(Status, STATUS_INVALID_HANDLE);
    Status = FwpmFilterDestroyEnumHandle0(Engine, Enum);
    ok_eq_hex(Status, STATUS_INVALID_HANDLE);
    Status = FwpmSubLayerDestroyEnumHandle0(Engine, Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = FwpmSubLayerDestroyEnumHandle0(Engine, Enum);
    ok_eq_hex(Status, STATUS_INVALID_HANDLE);
    Status = FwpmSubLayerEnum0(Engine, Enum, 1, &Entries, &Returned);
    ok_eq_hex(Status, STATUS_INVALID_HANDLE);
    Status = FwpmSubLayerCreateEnumHandle0(Engine, NULL, NULL);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);
}

static
SEEN
EnumCallouts(
    _In_ HANDLE Engine,
    _In_opt_ const FWPM_CALLOUT_ENUM_TEMPLATE0 *Template,
    _Out_opt_ UINT32 *Flags2)
{
    const GUID *Keys[3] = { &WFPENUM_CALLOUT1, &WFPENUM_CALLOUT2, NULL };
    FWPM_CALLOUT0 **Entries = NULL;
    HANDLE Enum = NULL;
    UINT32 Returned = 0, Index;
    NTSTATUS Status;
    SEEN Seen;

    RtlZeroMemory(&Seen, sizeof(Seen));
    if (Flags2 != NULL)
    {
        *Flags2 = 0xFFFFFFFF;
    }
    Status = FwpmCalloutCreateEnumHandle0(Engine, Template, &Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return Seen;
    }
    Status = FwpmCalloutEnum0(Engine, Enum, 1000, &Entries, &Returned);
    ok_eq_hex(Status, STATUS_SUCCESS);
    for (Index = 0; Entries != NULL && Index < Returned; Index++)
    {
        CountKeys(&Seen, &Entries[Index]->calloutKey, Keys);
        if (IsEqualGUID(&Entries[Index]->calloutKey, &WFPENUM_CALLOUT1))
        {
            ok_eq_ulong(Entries[Index]->calloutId, CalloutId[0]);
            ok(IsEqualGUID(&Entries[Index]->applicableLayer, &FWPM_LAYER_ALE_AUTH_CONNECT_V4), "wrong layer\n");
            ok(SameString(Entries[Index]->displayData.name, L"WfpEnum callout one"), "name %S\n", Entries[Index]->displayData.name);
            ok(Entries[Index]->providerKey != NULL && IsEqualGUID(Entries[Index]->providerKey, &WFPENUM_PROVIDER), "wrong provider\n");
        }
        if (IsEqualGUID(&Entries[Index]->calloutKey, &WFPENUM_CALLOUT2))
        {
            ok_eq_ulong(Entries[Index]->calloutId, CalloutId[1]);
            if (Flags2 != NULL)
            {
                *Flags2 = Entries[Index]->flags;
            }
        }
    }
    if (Entries != NULL)
    {
        FwpmFreeMemory0((PVOID *)&Entries);
    }
    Status = FwpmCalloutDestroyEnumHandle0(Engine, Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return Seen;
}

static
VOID
TestCalloutEnum(
    _In_ HANDLE Engine,
    _In_ PDEVICE_OBJECT DeviceObject)
{
    FWPM_CALLOUT_ENUM_TEMPLATE0 Template;
    GUID ProviderKey = WFPENUM_PROVIDER;
    FWPS_CALLOUT3 Registration;
    UINT32 Flags, Id = 0;
    HANDLE Enum;
    NTSTATUS Status;
    SEEN Seen;

    Seen = EnumCallouts(Engine, NULL, &Flags);
    ok_eq_ulong(Seen.Ours[0], 1UL);
    ok_eq_ulong(Seen.Ours[1], 1UL);
    ok(!(Flags & FWPM_CALLOUT_FLAG_REGISTERED), "flags 0x%x before registration\n", Flags);

    RtlZeroMemory(&Template, sizeof(Template));
    Template.layerKey = FWPM_LAYER_STREAM_V4;
    Seen = EnumCallouts(Engine, &Template, NULL);
    ok_eq_ulong(Seen.Ours[0], 0UL);
    ok_eq_ulong(Seen.Ours[1], 1UL);

    RtlZeroMemory(&Template, sizeof(Template));
    Template.providerKey = &ProviderKey;
    Seen = EnumCallouts(Engine, &Template, NULL);
    ok_eq_ulong(Seen.Ours[0], 1UL);
    ok_eq_ulong(Seen.Ours[1], 0UL);
    ok_eq_ulong(Seen.Total, 1UL);

    /* a registered callout says so */
    RtlZeroMemory(&Registration, sizeof(Registration));
    Registration.calloutKey = WFPENUM_CALLOUT2;
    Registration.classifyFn = Classify;
    Registration.notifyFn = Notify;
    Status = FwpsCalloutRegister3(DeviceObject, &Registration, &Id);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Id, CalloutId[1]);
    Seen = EnumCallouts(Engine, NULL, &Flags);
    ok(Flags != 0xFFFFFFFF && (Flags & FWPM_CALLOUT_FLAG_REGISTERED), "flags 0x%x after registration\n", Flags);
    if (NT_SUCCESS(Status))
    {
        Status = FwpsCalloutUnregisterById0(Id);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }

    RtlZeroMemory(&Template, sizeof(Template));
    Template.layerKey = WFPENUM_UNKNOWN;
    Status = FwpmCalloutCreateEnumHandle0(Engine, &Template, &Enum);
    ok_eq_hex(Status, STATUS_FWP_LAYER_NOT_FOUND);
}

static
SEEN
EnumFilters(
    _In_ HANDLE Engine,
    _In_ const FWPM_FILTER_ENUM_TEMPLATE0 *Template)
{
    const GUID *Keys[3] = { &WFPENUM_FILTER1, &WFPENUM_FILTER2, &WFPENUM_FILTER3 };
    FWPM_FILTER0 **Entries;
    HANDLE Enum = NULL;
    UINT32 Returned, Index;
    NTSTATUS Status;
    SEEN Seen;

    RtlZeroMemory(&Seen, sizeof(Seen));
    Status = FwpmFilterCreateEnumHandle0(Engine, Template, &Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return Seen;
    }
    /* two at a time */
    for (Seen.Calls = 0; Seen.Calls < 1000; Seen.Calls++)
    {
        Entries = NULL;
        Returned = 0;
        Status = FwpmFilterEnum0(Engine, Enum, 2, &Entries, &Returned);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status) || Returned == 0)
        {
            break;
        }
        ok(Returned <= 2, "Returned %u\n", Returned);
        for (Index = 0; Entries != NULL && Index < Returned; Index++)
        {
            CountKeys(&Seen, &Entries[Index]->filterKey, Keys);
            ok(Entries[Index]->displayData.name != NULL, "no name\n");
            if (IsEqualGUID(&Entries[Index]->filterKey, &WFPENUM_FILTER2))
            {
                ok(SameString(Entries[Index]->displayData.name, L"WfpEnum filter two"), "name %S\n", Entries[Index]->displayData.name);
                ok(IsEqualGUID(&Entries[Index]->action.calloutKey, &WFPENUM_CALLOUT1), "wrong callout\n");
                ok(IsEqualGUID(&Entries[Index]->subLayerKey, &WFPENUM_SUBLAYER1), "wrong sublayer\n");
                ok(Entries[Index]->numFilterConditions == 1 && Entries[Index]->filterCondition != NULL &&
                   Entries[Index]->filterCondition[0].conditionValue.type == FWP_RANGE_TYPE, "wrong condition\n");
            }
        }
        if (Entries != NULL)
        {
            FwpmFreeMemory0((PVOID *)&Entries);
        }
    }
    Status = FwpmFilterDestroyEnumHandle0(Engine, Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return Seen;
}

#define ok_seen(Seen, A, B, C) \
    ok((Seen).Ours[0] == (A) && (Seen).Ours[1] == (B) && (Seen).Ours[2] == (C), \
       "saw %lu %lu %lu of ours, expected %u %u %u\n", (Seen).Ours[0], (Seen).Ours[1], (Seen).Ours[2], A, B, C)

static
VOID
TestFilterEnum(
    _In_ HANDLE Engine)
{
    FWPM_FILTER_ENUM_TEMPLATE0 Template;
    FWPM_FILTER_CONDITION0 Condition;
    GUID ProviderKey = WFPENUM_PROVIDER, CalloutKey = WFPENUM_CALLOUT1;
    FWPM_FILTER0 **Entries = NULL;
    FWP_RANGE0 Range;
    HANDLE Enum = NULL;
    UINT32 Returned = 0;
    NTSTATUS Status;
    SEEN Seen;

    /* everything */
    Seen = EnumFilters(Engine, NULL);
    ok_seen(Seen, 1, 1, 1);

    /* a layer, no conditions: every filter there is inside the template */
    RtlZeroMemory(&Template, sizeof(Template));
    Template.layerKey = FWPM_LAYER_ALE_AUTH_CONNECT_V4;
    Template.enumType = FWP_FILTER_ENUM_FULLY_CONTAINED;
    Template.actionMask = 0xFFFFFFFF;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 1, 1, 0);
    Template.enumType = FWP_FILTER_ENUM_OVERLAPPING;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 1, 1, 0);

    /* provider */
    Template.providerKey = &ProviderKey;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 1, 0, 0);
    ok_eq_ulong(Seen.Total, 1UL);
    Template.providerKey = NULL;

    /* ASSUMPTION (not measured): actionMask selects a filter when (action.type & actionMask) != 0 */
    Template.actionMask = FWP_ACTION_FLAG_CALLOUT;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 0, 1, 0);
    Template.actionMask = 0xFFFFFFFF;
    Template.calloutKey = &CalloutKey;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 0, 1, 0);
    ok_eq_ulong(Seen.Total, 1UL);
    Template.calloutKey = NULL;

    /* ASSUMPTION (Learn wording, Win11 26100 not yet measured): FULLY_CONTAINED selects a filter
       whose traffic set lies inside the template's, so remote port 47300-47500 holds F1's 47400 and
       not F2's 47000-48000. If Win11 reads it the other way, the expectation becomes 0, 1, 0. */
    RtlZeroMemory(&Condition, sizeof(Condition));
    RtlZeroMemory(&Range, sizeof(Range));
    Range.valueLow.type = FWP_UINT16;
    Range.valueLow.uint16 = 47300;
    Range.valueHigh.type = FWP_UINT16;
    Range.valueHigh.uint16 = 47500;
    Condition.fieldKey = FWPM_CONDITION_IP_REMOTE_PORT;
    Condition.matchType = FWP_MATCH_RANGE;
    Condition.conditionValue.type = FWP_RANGE_TYPE;
    Condition.conditionValue.rangeValue = &Range;
    Template.numFilterConditions = 1;
    Template.filterCondition = &Condition;
    Template.enumType = FWP_FILTER_ENUM_FULLY_CONTAINED;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 1, 0, 0);
    /* both meet it */
    Template.enumType = FWP_FILTER_ENUM_OVERLAPPING;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 1, 1, 0);

    /* remote port 47999: only F2's range meets it */
    Condition.matchType = FWP_MATCH_EQUAL;
    Condition.conditionValue.type = FWP_UINT16;
    Condition.conditionValue.uint16 = 47999;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 0, 1, 0);
    /* remote port above 48000: neither */
    Condition.matchType = FWP_MATCH_GREATER;
    Condition.conditionValue.uint16 = 48000;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 0, 0, 0);

    /* ASSUMPTION (not measured): BEST_TERMINATING_MATCH returns only the highest-precedence
       terminating filter that the template selects */
    Template.numFilterConditions = 0;
    Template.filterCondition = NULL;
    Template.providerKey = &ProviderKey;
    Template.flags = FWP_FILTER_ENUM_FLAG_BEST_TERMINATING_MATCH;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 1, 0, 0);
    ok_eq_ulong(Seen.Total, 1UL);
    Template.flags = FWP_FILTER_ENUM_FLAG_SORTED;
    Seen = EnumFilters(Engine, &Template);
    ok_seen(Seen, 1, 0, 0);
    Template.flags = 0;
    Template.providerKey = NULL;

    /* bad templates */
    Template.enumType = FWP_FILTER_ENUM_TYPE_MAX;
    Status = FwpmFilterCreateEnumHandle0(Engine, &Template, &Enum);
    ok_eq_hex(Status, STATUS_FWP_INVALID_ENUMERATOR);
    Template.enumType = FWP_FILTER_ENUM_OVERLAPPING;
    Template.flags = 0x80000000;
    Status = FwpmFilterCreateEnumHandle0(Engine, &Template, &Enum);
    ok_eq_hex(Status, STATUS_FWP_INVALID_FLAGS);
    Template.flags = 0;
    Template.layerKey = WFPENUM_UNKNOWN;
    Status = FwpmFilterCreateEnumHandle0(Engine, &Template, &Enum);
    ok_eq_hex(Status, STATUS_FWP_LAYER_NOT_FOUND);
    Template.layerKey = FWPM_LAYER_ALE_AUTH_CONNECT_V4;
    Condition.fieldKey = WFPENUM_UNKNOWN;
    Template.numFilterConditions = 1;
    Template.filterCondition = &Condition;
    Status = FwpmFilterCreateEnumHandle0(Engine, &Template, &Enum);
    ok_eq_hex(Status, STATUS_FWP_CONDITION_NOT_FOUND);
    Template.numFilterConditions = 0;
    Template.filterCondition = NULL;

    /* ASSUMPTION (not measured): a handle holds what matched when it was made; a filter deleted
       since is skipped rather than returned */
    Template.layerKey = FWPM_LAYER_STREAM_V4;
    Status = FwpmFilterCreateEnumHandle0(Engine, &Template, &Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = FwpmFilterDeleteByKey0(Engine, &WFPENUM_FILTER3);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (Enum != NULL)
    {
        Seen.Ours[2] = 0;
        do
        {
            Entries = NULL;
            Status = FwpmFilterEnum0(Engine, Enum, 1, &Entries, &Returned);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (Entries != NULL)
            {
                if (IsEqualGUID(&Entries[0]->filterKey, &WFPENUM_FILTER3))
                {
                    Seen.Ours[2]++;
                }
                FwpmFreeMemory0((PVOID *)&Entries);
            }
        } while (NT_SUCCESS(Status) && Returned != 0);
        ok_eq_ulong(Seen.Ours[2], 0UL);
        FwpmFilterDestroyEnumHandle0(Engine, Enum);
    }
}

static
VOID
TestProviderHugeBlob(
    _In_ HANDLE Engine)
{
    static const UINT8 Data[4] = { 'a', 'b', 'c', 'd' };
    FWPM_PROVIDER0 Provider;
    NTSTATUS Status;

    /* A provider data size the caller chooses, close to MAXULONG, with a real but tiny buffer
     * behind it. WfpMgmtSize bounds that figure only at MAXULONG, and the add then has a header
     * and a service name added to it before the allocation, so on a 32-bit kernel the sum wraps
     * and the copies that follow run off the end of the block.
     * The refusal is asserted, not which refusal: a 32-bit kernel rejects the arithmetic, while a
     * 64-bit one computes the sum correctly and simply cannot satisfy a four-gigabyte nonpaged
     * request. Both are refusals. Only a success - or a machine that does not come back - is
     * wrong, and a machine that does not come back is the thing this case exists to notice.
     * On a 64-bit lane the refusal comes from the allocation, so it depends on the pool not
     * having four gigabytes to spare. A lane with more nonpaged pool than that would allocate
     * the block, and the copy would then read four gigabytes out of a four-byte buffer and
     * fault. Windows faults there too, so that is the answer and not a regression of ours -
     * worth knowing before anyone reads such a fault as one. */
    RtlZeroMemory(&Provider, sizeof(Provider));
    Provider.providerKey = WFPENUM_HUGE;
    Provider.displayData.name = L"WfpEnum oversized provider";
    Provider.displayData.description = L"refused, never allocated";
    Provider.providerData.size = 0xFFFFFF00;
    Provider.providerData.data = (UINT8 *)Data;
    Provider.serviceName = L"WfpEnumSvc";
    Status = FwpmProviderAdd0(Engine, &Provider, NULL);
    ok(!NT_SUCCESS(Status), "a provider blob of 0x%lx bytes was accepted: 0x%08lx\n",
       (ULONG)Provider.providerData.size, Status);
}

static
VOID
TestSessions(
    _In_ HANDLE Engine)
{
    FWPM_SESSION0 Session;
    HANDLE Other = NULL, Enum = NULL;
    FWPM_SUBLAYER0 **Entries = NULL;
    UINT32 Returned = 0;
    NTSTATUS Status;

    RtlZeroMemory(&Session, sizeof(Session));
    Status = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &Session, &Other);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return;
    }
    Status = FwpmSubLayerCreateEnumHandle0(Other, NULL, &Enum);
    ok_eq_hex(Status, STATUS_SUCCESS);
    /* an enumeration handle belongs to its session */
    Status = FwpmSubLayerEnum0(Engine, Enum, 1, &Entries, &Returned);
    ok_eq_hex(Status, STATUS_INVALID_HANDLE);
    /* and closes with it */
    Status = FwpmEngineClose0(Other);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = FwpmSubLayerDestroyEnumHandle0(Other, Enum);
    ok_eq_hex(Status, STATUS_INVALID_HANDLE);
    Status = FwpmSubLayerEnum0((HANDLE)0x7FFFFFFF, Enum, 1, &Entries, &Returned);
    ok_eq_hex(Status, STATUS_INVALID_HANDLE);
}

static
VOID
RunTests(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    FWPM_SESSION0 Session;
    HANDLE Engine = NULL;
    NTSTATUS Status;

    RtlZeroMemory(&Session, sizeof(Session));
    Session.flags = FWPM_SESSION_FLAG_DYNAMIC;
    Status = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &Session, &Engine);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return;
    }

    if (NT_SUCCESS(AddObjects(Engine)))
    {
        TestProviderGet(Engine);
        TestProviderEnum(Engine);
        TestSubLayerGet(Engine);
        TestSubLayerEnum(Engine);
        TestCalloutEnum(Engine, DeviceObject);
        TestFilterEnum(Engine);
        TestSessions(Engine);
    }

    /* Outside the AddObjects guard on purpose: this case adds its own provider under its
     * own key and depends on none of the objects above, so it should still run - and still
     * be able to report - on a run where building those objects went wrong. */
    TestProviderHugeBlob(Engine);

    /* a dynamic session: its objects go with it */
    Status = FwpmEngineClose0(Engine);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

NTSTATUS
TestEntry(
    IN PDRIVER_OBJECT DriverObject,
    IN PCUNICODE_STRING RegistryPath,
    OUT PCWSTR *DeviceName,
    IN OUT INT *Flags)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);
    UNREFERENCED_PARAMETER(Flags);

    *DeviceName = L"WfpEnum";
    KmtRegisterMessageHandler(0, NULL, TestMessageHandler);
    return STATUS_SUCCESS;
}

VOID
TestUnload(
    IN PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);
}

static
NTSTATUS
TestMessageHandler(
    IN PDEVICE_OBJECT DeviceObject,
    IN ULONG ControlCode,
    IN PVOID Buffer OPTIONAL,
    IN SIZE_T InLength,
    IN OUT PSIZE_T OutLength)
{
    UNREFERENCED_PARAMETER(Buffer);
    UNREFERENCED_PARAMETER(InLength);

    if (ControlCode != IOCTL_WFPENUM_RUN)
    {
        return STATUS_NOT_SUPPORTED;
    }
    RunTests(DeviceObject);
    *OutLength = 0;
    return STATUS_SUCCESS;
}
