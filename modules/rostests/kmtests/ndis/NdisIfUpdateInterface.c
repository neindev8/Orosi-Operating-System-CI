/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     What NdisIfUpdateInterface answers about an interface, a stranger's
 *              interface, and an index nobody registered
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#define NDIS60 1
#include <kmt_test.h>
#include <ndis.h>
#include "NdisTestExport.h"

#define TEST_IF_TYPE IF_TYPE_PROP_VIRTUAL

/* Windows does not document this export: it is in no public ndis.h, in no function index and
 * in no IRQL rule page. The contract below was read off ndis.sys on 26100.10251. TWO
 * arguments - the provider handle in rcx and a NET_IFINDEX in edx. There is no
 * NET_IF_INFORMATION argument: r8 and r9 are never read before the first call clobbers them.
 * So an update is a provider saying "this interface of mine changed", not a caller handing
 * over new values, and wanarp.sys - the one driver that imports it - uses it that way. */
typedef NDIS_STATUS (NTAPI *PFN_IF_UPDATE_INTERFACE)(NDIS_HANDLE, NET_IFINDEX);

typedef NDIS_STATUS (NTAPI *PFN_IF_REGISTER_PROVIDER)(PNDIS_IF_PROVIDER_CHARACTERISTICS, NDIS_HANDLE, PNDIS_HANDLE);
typedef VOID (NTAPI *PFN_IF_DEREGISTER_PROVIDER)(NDIS_HANDLE);
typedef NDIS_STATUS (NTAPI *PFN_IF_ALLOCATE_LUID_INDEX)(NET_IFTYPE, PUINT32);
typedef NDIS_STATUS (NTAPI *PFN_IF_FREE_LUID_INDEX)(NET_IFTYPE, UINT32);
typedef NDIS_STATUS (NTAPI *PFN_IF_REGISTER_INTERFACE)(NDIS_HANDLE, NET_LUID, NDIS_HANDLE, PNET_IF_INFORMATION, PNET_IFINDEX);
typedef VOID (NTAPI *PFN_IF_DEREGISTER_INTERFACE)(NET_IFINDEX);

static LONG QueryObjectCalls = 0;

static
NDIS_STATUS
TestQueryObject(
    _In_ NDIS_HANDLE ProviderIfContext,
    _In_ NET_IF_OBJECT_ID ObjectId,
    _Inout_ PULONG OutputBufferLength,
    _Out_ PVOID OutputBuffer)
{
    UNREFERENCED_PARAMETER(ProviderIfContext);
    UNREFERENCED_PARAMETER(OutputBuffer);
    InterlockedIncrement(&QueryObjectCalls);
    trace("query object %lx length %lu\n", ObjectId, *OutputBufferLength);
    return NDIS_STATUS_NOT_SUPPORTED;
}

static
NDIS_STATUS
TestSetObject(
    _In_ NDIS_HANDLE ProviderIfContext,
    _In_ NET_IF_OBJECT_ID ObjectId,
    _In_ ULONG InputBufferLength,
    _In_ PVOID InputBuffer)
{
    UNREFERENCED_PARAMETER(ProviderIfContext);
    UNREFERENCED_PARAMETER(InputBuffer);
    trace("set object %lx length %lu\n", ObjectId, InputBufferLength);
    return NDIS_STATUS_NOT_SUPPORTED;
}

static
VOID
FillCharacteristics(
    _Out_ PNDIS_IF_PROVIDER_CHARACTERISTICS Characteristics)
{
    RtlZeroMemory(Characteristics, sizeof(*Characteristics));
    Characteristics->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Characteristics->Header.Revision = 1;
    Characteristics->Header.Size = NDIS_SIZEOF_IF_PROVIDER_CHARACTERISTICS_REVISION_1;
    Characteristics->QueryObjectHandler = TestQueryObject;
    Characteristics->SetObjectHandler = TestSetObject;
}

START_TEST(NdisIfUpdateInterface)
{
    PFN_IF_UPDATE_INTERFACE pUpdate = NdisTestFindExport("NdisIfUpdateInterface");
    PFN_IF_REGISTER_PROVIDER pRegisterProvider = NdisTestFindExport("NdisIfRegisterProvider");
    PFN_IF_DEREGISTER_PROVIDER pDeregisterProvider = NdisTestFindExport("NdisIfDeregisterProvider");
    PFN_IF_ALLOCATE_LUID_INDEX pAllocate = NdisTestFindExport("NdisIfAllocateNetLuidIndex");
    PFN_IF_FREE_LUID_INDEX pFree = NdisTestFindExport("NdisIfFreeNetLuidIndex");
    PFN_IF_REGISTER_INTERFACE pRegisterInterface = NdisTestFindExport("NdisIfRegisterInterface");
    PFN_IF_DEREGISTER_INTERFACE pDeregisterInterface = NdisTestFindExport("NdisIfDeregisterInterface");
    NDIS_IF_PROVIDER_CHARACTERISTICS Characteristics;
    NET_IF_INFORMATION Info;
    NDIS_HANDLE Provider = NULL, Stranger = NULL;
    NET_IFINDEX IfIndex = 0;
    NET_LUID Luid;
    UINT32 LuidIndex = 0;
    NDIS_STATUS Status;
    LONG QueriesBefore;

    if (!pRegisterProvider || !pDeregisterProvider || !pAllocate || !pFree ||
        !pRegisterInterface || !pDeregisterInterface)
    {
        skip(FALSE, "NDIS interface provider exports not available\n");
        return;
    }

    /* Not a skip: ndis.sys exports this on Windows and wanarp.sys imports it, so its absence
     * here is the defect under test, not a platform difference to step around. */
    ok(pUpdate != NULL, "ndis.sys does not export NdisIfUpdateInterface\n");

    Status = pAllocate(TEST_IF_TYPE, &LuidIndex);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    if (Status != NDIS_STATUS_SUCCESS)
        return;

    FillCharacteristics(&Characteristics);
    Status = pRegisterProvider(&Characteristics, (NDIS_HANDLE)0x1234, &Provider);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    if (Status != NDIS_STATUS_SUCCESS)
        goto FreeIndex;

    FillCharacteristics(&Characteristics);
    Status = pRegisterProvider(&Characteristics, (NDIS_HANDLE)0x4321, &Stranger);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);

    RtlZeroMemory(&Info, sizeof(Info));
    Info.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Info.Header.Revision = 1;
    Info.Header.Size = NDIS_SIZEOF_NET_IF_INFORMATION_REVISION_1;
    Info.AccessType = NET_IF_ACCESS_BROADCAST;
    Info.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    Info.ConnectionType = NET_IF_CONNECTION_DEDICATED;
    Info.MediaType = NdisMedium802_3;
    Info.PhysicalMediumType = NdisPhysicalMediumUnspecified;

    Luid.Value = 0;
    Luid.Info.IfType = TEST_IF_TYPE;
    Luid.Info.NetLuidIndex = LuidIndex;
    Status = pRegisterInterface(Provider, Luid, (NDIS_HANDLE)0x5678, &Info, &IfIndex);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
    ok(IfIndex != 0, "IfIndex = %lu\n", IfIndex);

    if (pUpdate && Status == NDIS_STATUS_SUCCESS)
    {
        QueriesBefore = QueryObjectCalls;

        /* The provider's own interface: accepted. */
        Status = pUpdate(Provider, IfIndex);
        ok_eq_hex(Status, NDIS_STATUS_SUCCESS);

        /* Twice in a row is still accepted: on Windows the work item is queued once and a
         * second call with one already pending also returns success. */
        Status = pUpdate(Provider, IfIndex);
        ok_eq_hex(Status, NDIS_STATUS_SUCCESS);

        /* An index nobody registered. */
        Status = pUpdate(Provider, 0x00FFFFF0);
        ok_eq_hex(Status, NDIS_STATUS_INTERFACE_NOT_FOUND);

        /* Someone else's interface: refused, and refused DIFFERENTLY from an unknown index.
         * A provider must not be able to poke an interface it does not own. */
        if (Stranger)
        {
            Status = pUpdate(Stranger, IfIndex);
            ok_eq_hex(Status, (NDIS_STATUS)STATUS_INVALID_PARAMETER);
        }

        /* NOT TESTED ON PURPOSE: pUpdate(NULL, IfIndex). On 26100 a handle matching neither
         * NULL nor the two provider sentinels takes a bugcheck-style path, so testing it
         * would take the machine down and report nothing at all.
         *
         * NOT ASSERTED, only traced: whether the queued update re-queries the provider. The
         * work item was observed; what it does was not. Asserting an effect nobody has
         * measured is how a test starts lying, so the count is evidence for the next
         * measurement rather than a contract this test enforces. */
        trace("QueryObject calls across the updates: %ld\n", QueryObjectCalls - QueriesBefore);

        pDeregisterInterface(IfIndex);

        /* After deregistration the same index is no longer anybody's. */
        Status = pUpdate(Provider, IfIndex);
        ok_eq_hex(Status, NDIS_STATUS_INTERFACE_NOT_FOUND);
    }
    else if (Status == NDIS_STATUS_SUCCESS)
    {
        pDeregisterInterface(IfIndex);
    }

    if (Stranger)
        pDeregisterProvider(Stranger);
    pDeregisterProvider(Provider);

FreeIndex:
    Status = pFree(TEST_IF_TYPE, LuidIndex);
    ok_eq_hex(Status, NDIS_STATUS_SUCCESS);
}
