/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     The PacketMon NMR client that NetAdapterCx registers
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * NetAdapterCx registers a PacketMon NMR client at DriverEntry, whether or
 * not PktMon.sys is loaded. The test registers its own provider on the
 * PacketMon NPI and checks the client that attaches: its registration
 * instance and the header of the dispatch it hands over. The provider then
 * refuses the attach, so the client never calls into the test's dispatch
 * (its layout is not part of this test). A second provider then accepts
 * the attach with a recording dispatch laid out as Windows 11 26100 measured
 * it, and checks what the client registers for its adapters: a NetCx
 * component, the ifIndex/NdisMedium/MAC properties and one "Lower" edge.
 * ndis.sys has a PacketMon client too on Windows; it is told apart by its
 * module id.
 */

#include <kmt_test.h>
#include <netioddk.h>

#define TEST_TAG 'mNkP'

/* {2227E815-8D8B-11D4-ABAD-009027719E09} */
static const NPIID PktMonNpiId =
    { 0x2227e815, 0x8d8b, 0x11d4, { 0xab, 0xad, 0x00, 0x90, 0x27, 0x71, 0x9e, 0x09 } };

/* NPI_MS_NDIS_MODULEID: {EB004A14-9B1A-11D4-9123-0050047759BC} */
static const GUID NdisModuleGuid =
    { 0xeb004a14, 0x9b1a, 0x11d4, { 0x91, 0x23, 0x00, 0x50, 0x04, 0x77, 0x59, 0xbc } };

/* The test's own provider module id (random, not a Windows one). */
static const NPI_MODULEID TestModuleId =
{
    sizeof(NPI_MODULEID), MIT_GUID,
    { { 0x5c1e7a40, 0x3b2d, 0x4e61, { 0x9a, 0x7f, 0x2d, 0x84, 0x10, 0xc3, 0x6e, 0x55 } } }
};

typedef struct _SEEN_CLIENT
{
    BOOLEAN Seen;
    USHORT Version;
    USHORT Size;
    ULONG Number;
    BOOLEAN NpiIdMatches;
    BOOLEAN HasModuleId;
    USHORT ModuleIdLength;
    ULONG ModuleIdType;
    BOOLEAN NpiSpecificIsNull;
    BOOLEAN HasDispatch;
    USHORT DispatchVersion;
    USHORT DispatchSize;
    PVOID DispatchSlots[3];
} SEEN_CLIENT;

static SEEN_CLIENT CxClient;
static LONG OtherClients;
static LONG NdisClients;
static KEVENT AttachEvent;

static NTSTATUS NTAPI
TestAttachClient(
    HANDLE NmrBindingHandle,
    PVOID ProviderContext,
    PNPI_REGISTRATION_INSTANCE ClientRegistrationInstance,
    PVOID ClientBindingContext,
    CONST VOID *ClientDispatch,
    PVOID *ProviderBindingContext,
    CONST VOID **ProviderDispatch)
{
    PNPI_REGISTRATION_INSTANCE Reg = ClientRegistrationInstance;
    CONST USHORT *Header = ClientDispatch;

    UNREFERENCED_PARAMETER(NmrBindingHandle);
    UNREFERENCED_PARAMETER(ProviderContext);
    UNREFERENCED_PARAMETER(ClientBindingContext);
    *ProviderBindingContext = NULL;
    *ProviderDispatch = NULL;

    if (Reg->ModuleId != NULL && Reg->ModuleId->Type == MIT_GUID &&
        RtlEqualMemory(&Reg->ModuleId->Guid, &NdisModuleGuid, sizeof(GUID)))
    {
        InterlockedIncrement(&NdisClients);
        return STATUS_NOINTERFACE;
    }

    if (CxClient.Seen)
    {
        InterlockedIncrement(&OtherClients);
        return STATUS_NOINTERFACE;
    }

    CxClient.Version = Reg->Version;
    CxClient.Size = Reg->Size;
    CxClient.Number = Reg->Number;
    CxClient.NpiIdMatches = Reg->NpiId != NULL && RtlEqualMemory(Reg->NpiId, &PktMonNpiId, sizeof(NPIID));
    CxClient.HasModuleId = Reg->ModuleId != NULL;
    if (Reg->ModuleId != NULL)
    {
        CxClient.ModuleIdLength = Reg->ModuleId->Length;
        CxClient.ModuleIdType = Reg->ModuleId->Type;
    }
    CxClient.NpiSpecificIsNull = Reg->NpiSpecificCharacteristics == NULL;
    CxClient.HasDispatch = ClientDispatch != NULL;
    if (Header != NULL)
    {
        CxClient.DispatchVersion = Header[0];
        CxClient.DispatchSize = Header[1];
        if (Header[1] >= 0x20)
            RtlCopyMemory(CxClient.DispatchSlots, (PUCHAR)ClientDispatch + 8, sizeof(CxClient.DispatchSlots));
    }
    CxClient.Seen = TRUE;
    KeSetEvent(&AttachEvent, IO_NO_INCREMENT, FALSE);

    /* Refuse: the client must not call into a dispatch this test does not define. */
    return STATUS_NOINTERFACE;
}

static NTSTATUS NTAPI
TestDetachClient(PVOID ProviderBindingContext)
{
    UNREFERENCED_PARAMETER(ProviderBindingContext);
    return STATUS_SUCCESS;
}

static BOOLEAN
IsDriverLoaded(PCSTR Name)
{
    PRTL_PROCESS_MODULES Modules;
    ULONG Length = 0, i;
    BOOLEAN Found = FALSE;
    NTSTATUS Status;

    Status = ZwQuerySystemInformation(SystemModuleInformation, NULL, 0, &Length);
    if (Status != STATUS_INFO_LENGTH_MISMATCH)
        return FALSE;
    Length += 4096;
    Modules = ExAllocatePoolWithTag(PagedPool, Length, TEST_TAG);
    if (Modules == NULL)
        return FALSE;
    Status = ZwQuerySystemInformation(SystemModuleInformation, Modules, Length, &Length);
    if (NT_SUCCESS(Status))
    {
        for (i = 0; i < Modules->NumberOfModules && !Found; i++)
        {
            PRTL_PROCESS_MODULE_INFORMATION M = &Modules->Modules[i];
            Found = _stricmp((PCSTR)M->FullPathName + M->OffsetToFileName, Name) == 0;
        }
    }
    ExFreePoolWithTag(Modules, TEST_TAG);
    return Found;
}


/* ---- accepting provider: records what the NetAdapterCx client registers ---- */

typedef struct _REC_COMPONENT
{
    ULONG Size, Type, TagIn, TagOut;
    BOOLEAN HasContext;
    WCHAR Driver[32];
} REC_COMPONENT;

static struct
{
    LONG Components, Properties, Edges, Unregisters, Logs;
    REC_COMPONENT First;
    ULONG PropSize[3], PropId[3], PropLen[3];
    ULONG EdgeSize, EdgeTagIn, EdgeTagOut;
    BOOLEAN EdgeIsLower;
    BOOLEAN ClientEnableOk;
    KEVENT EdgeEvent;
} Rec;

typedef struct _BLOCK_HEAD { ULONG Size; ULONG Pad; PVOID P1; } BLOCK_HEAD;

static NTSTATUS NTAPI RecRegister(PVOID Binding, PVOID In, PVOID *Handle)
{
    PUCHAR B = In;
    LONG N = InterlockedIncrement(&Rec.Components);
    UNREFERENCED_PARAMETER(Binding);
    if (N == 1)
    {
        PCUNICODE_STRING Drv = *(PCUNICODE_STRING *)(B + 0x10);
        Rec.First.Size = *(PULONG)B;
        Rec.First.HasContext = *(PVOID *)(B + 8) != NULL;
        Rec.First.Type = *(PULONG)(B + 0x20);
        Rec.First.TagIn = *(PULONG)(B + 0x24);
        Rec.First.TagOut = *(PULONG)(B + 0x28);
        if (Drv && Drv->Buffer)
            RtlCopyMemory(Rec.First.Driver, Drv->Buffer, min(Drv->Length, sizeof(Rec.First.Driver) - sizeof(WCHAR)));
    }
    *Handle = (PVOID)(ULONG_PTR)(0x1000 + N);
    return STATUS_SUCCESS;
}

static VOID NTAPI RecUnregister(PVOID Binding, PVOID Handle)
{
    UNREFERENCED_PARAMETER(Binding);
    UNREFERENCED_PARAMETER(Handle);
    InterlockedIncrement(&Rec.Unregisters);
}

static NTSTATUS NTAPI RecSetProperty(PVOID Binding, PVOID Handle, PVOID In)
{
    PUCHAR B = In;
    LONG N = InterlockedIncrement(&Rec.Properties) - 1;
    UNREFERENCED_PARAMETER(Binding);
    if (Handle == (PVOID)0x1001 && N < 3)
    {
        Rec.PropSize[N] = *(PULONG)B;
        Rec.PropId[N] = *(PULONG)(B + 4);
        Rec.PropLen[N] = *(PULONG)(B + 0x10);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI RecAddEdge(PVOID Binding, PVOID Handle, PVOID In, PVOID *Edge)
{
    static const UNICODE_STRING Lower = RTL_CONSTANT_STRING(L"Lower");
    PUCHAR B = In;
    LONG N = InterlockedIncrement(&Rec.Edges);
    UNREFERENCED_PARAMETER(Binding);
    if (N == 1 && Handle == (PVOID)0x1001)
    {
        PCUNICODE_STRING Name = *(PCUNICODE_STRING *)(B + 8);
        Rec.EdgeSize = *(PULONG)B;
        Rec.EdgeIsLower = Name != NULL && RtlEqualUnicodeString(Name, &Lower, FALSE);
        Rec.EdgeTagIn = *(PULONG)(B + 0x10);
        Rec.EdgeTagOut = *(PULONG)(B + 0x14);
        KeSetEvent(&Rec.EdgeEvent, IO_NO_INCREMENT, FALSE);
    }
    *Edge = (PVOID)(ULONG_PTR)(0x2000 + N);
    return STATUS_SUCCESS;
}

static VOID NTAPI RecLog(PVOID Binding, PVOID Edge, PVOID In, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Binding); UNREFERENCED_PARAMETER(Edge); UNREFERENCED_PARAMETER(In); UNREFERENCED_PARAMETER(Ctx);
    InterlockedIncrement(&Rec.Logs);
}

static VOID NTAPI RecDrop(PVOID Binding, PVOID Comp, PVOID In, PVOID Drop, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Binding); UNREFERENCED_PARAMETER(Comp); UNREFERENCED_PARAMETER(In);
    UNREFERENCED_PARAMETER(Drop); UNREFERENCED_PARAMETER(Ctx);
}

static const struct
{
    USHORT Version, Size;
    PVOID Slots[6];
} RecDispatch = { 0, 0x38, { (PVOID)RecRegister, (PVOID)RecUnregister, (PVOID)RecSetProperty,
                             (PVOID)RecAddEdge, (PVOID)RecLog, (PVOID)RecDrop } };

typedef VOID (NTAPI *CLIENT_ENABLE_FN)(BOOLEAN);

static NTSTATUS NTAPI
AcceptAttachClient(
    HANDLE NmrBindingHandle,
    PVOID ProviderContext,
    PNPI_REGISTRATION_INSTANCE ClientRegistrationInstance,
    PVOID ClientBindingContext,
    CONST VOID *ClientDispatch,
    PVOID *ProviderBindingContext,
    CONST VOID **ProviderDispatch)
{
    PNPI_REGISTRATION_INSTANCE Reg = ClientRegistrationInstance;

    UNREFERENCED_PARAMETER(NmrBindingHandle);
    UNREFERENCED_PARAMETER(ProviderContext);
    UNREFERENCED_PARAMETER(ClientBindingContext);

    if (Reg->ModuleId != NULL && Reg->ModuleId->Type == MIT_GUID &&
        RtlEqualMemory(&Reg->ModuleId->Guid, &NdisModuleGuid, sizeof(GUID)))
        return STATUS_NOINTERFACE;
    if (ClientDispatch == NULL || ((CONST USHORT *)ClientDispatch)[1] < 0x20)
        return STATUS_NOINTERFACE;

    /* Windows pushes its configuration inside the attach: logging off. */
    (*(CLIENT_ENABLE_FN *)((PUCHAR)ClientDispatch + 8))(FALSE);
    Rec.ClientEnableOk = TRUE;

    *ProviderBindingContext = (PVOID)&Rec;
    *ProviderDispatch = &RecDispatch;
    return STATUS_SUCCESS;
}

static VOID
TestAcceptingProvider(VOID)
{
    NPI_PROVIDER_CHARACTERISTICS Chars;
    HANDLE Handle = NULL;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    UNICODE_STRING Driver;

    RtlZeroMemory(&Rec, sizeof(Rec));
    KeInitializeEvent(&Rec.EdgeEvent, NotificationEvent, FALSE);

    RtlZeroMemory(&Chars, sizeof(Chars));
    Chars.Length = sizeof(Chars);
    Chars.ProviderAttachClient = AcceptAttachClient;
    Chars.ProviderDetachClient = TestDetachClient;
    Chars.ProviderRegistrationInstance.Size = sizeof(NPI_REGISTRATION_INSTANCE);
    Chars.ProviderRegistrationInstance.NpiId = &PktMonNpiId;
    Chars.ProviderRegistrationInstance.ModuleId = &TestModuleId;

    Status = NmrRegisterProvider(&Chars, NULL, &Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Timeout.QuadPart = -5LL * 10 * 1000 * 1000;
    Status = KeWaitForSingleObject(&Rec.EdgeEvent, Executive, KernelMode, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "The client registered no component with an edge within 5 s (wait 0x%lx)\n", Status);
    ok(Rec.ClientEnableOk, "Attach did not reach the client\n");
    ok(Rec.Components >= 1, "No component registered\n");
    ok_eq_ulong(Rec.First.Size, 0x30);
    ok(Rec.First.HasContext, "COMPONENT_IN has no client component context\n");
    ok_eq_ulong(Rec.First.Type, 14);
    ok_eq_ulong(Rec.First.TagIn, 3);
    ok_eq_ulong(Rec.First.TagOut, 4);
    RtlInitUnicodeString(&Driver, Rec.First.Driver);
    ok(Driver.Length > 4 * sizeof(WCHAR) && Driver.Buffer[Driver.Length / sizeof(WCHAR) - 4] == L'.',
       "Driver name '%wZ' is not an image name\n", &Driver);
    ok_eq_ulong(Rec.PropSize[0], 0x18);
    ok_eq_ulong(Rec.PropId[0], 1);
    ok_eq_ulong(Rec.PropLen[0], 4);
    ok_eq_ulong(Rec.PropId[1], 5);
    ok_eq_ulong(Rec.PropLen[1], 4);
    ok_eq_ulong(Rec.PropId[2], 6);
    ok_eq_ulong(Rec.PropLen[2], 6);
    ok_eq_ulong(Rec.EdgeSize, 0x18);
    ok(Rec.EdgeIsLower, "Edge is not named Lower\n");
    ok_eq_ulong(Rec.EdgeTagIn, 3);
    ok_eq_ulong(Rec.EdgeTagOut, 4);
    ok_eq_long(Rec.Logs, 0);
    trace("components %ld properties %ld edges %ld\n", Rec.Components, Rec.Properties, Rec.Edges);

    Status = NmrDeregisterProvider(Handle);
    ok(Status == STATUS_SUCCESS || Status == STATUS_PENDING, "NmrDeregisterProvider 0x%lx\n", Status);
    if (Status == STATUS_PENDING)
        Status = NmrWaitForProviderDeregisterComplete(Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
}

START_TEST(NetioPktMonNmr)
{
    NPI_PROVIDER_CHARACTERISTICS Chars;
    HANDLE Handle = NULL;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    if (!IsDriverLoaded("netadaptercx.sys"))
    {
        skip(FALSE, "netadaptercx.sys is not loaded (no NetAdapterCx adapter on this machine)\n");
        return;
    }
    if (IsDriverLoaded("pktmon.sys"))
        trace("PktMon.sys is loaded; the client attaches to the test provider as well\n");

    RtlZeroMemory(&CxClient, sizeof(CxClient));
    OtherClients = NdisClients = 0;
    KeInitializeEvent(&AttachEvent, NotificationEvent, FALSE);

    RtlZeroMemory(&Chars, sizeof(Chars));
    Chars.Version = 0;
    Chars.Length = sizeof(Chars);
    Chars.ProviderAttachClient = TestAttachClient;
    Chars.ProviderDetachClient = TestDetachClient;
    Chars.ProviderRegistrationInstance.Version = 0;
    Chars.ProviderRegistrationInstance.Size = sizeof(NPI_REGISTRATION_INSTANCE);
    Chars.ProviderRegistrationInstance.NpiId = &PktMonNpiId;
    Chars.ProviderRegistrationInstance.ModuleId = &TestModuleId;

    Status = NmrRegisterProvider(&Chars, NULL, &Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    Timeout.QuadPart = -5LL * 10 * 1000 * 1000;
    Status = KeWaitForSingleObject(&AttachEvent, Executive, KernelMode, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "No NetAdapterCx PacketMon client attached within 5 s (wait 0x%lx)\n", Status);

    if (CxClient.Seen)
    {
        ok(CxClient.NpiIdMatches, "Client NpiId is not the PacketMon NPI\n");
        ok_eq_uint(CxClient.Version, 0);
        ok_eq_uint(CxClient.Size, 0x28);
        ok_eq_ulong(CxClient.Number, 0);
        ok(CxClient.HasModuleId, "Client has no module id\n");
        ok_eq_uint(CxClient.ModuleIdLength, 0x18);
        ok_eq_ulong(CxClient.ModuleIdType, MIT_GUID);
        ok(CxClient.NpiSpecificIsNull, "Client NpiSpecificCharacteristics is not NULL\n");
        ok(CxClient.HasDispatch, "Client handed no dispatch\n");
        ok_eq_uint(CxClient.DispatchVersion, 0);
        ok_eq_uint(CxClient.DispatchSize, 0x20);
        ok(CxClient.DispatchSlots[0] != NULL, "ClientEnable slot is NULL\n");
        ok(CxClient.DispatchSlots[1] != NULL, "ComponentEnable slot is NULL\n");
        ok(CxClient.DispatchSlots[2] != NULL, "ComponentClose slot is NULL\n");
    }
    ok_eq_long(OtherClients, 0);
    trace("ndis PacketMon clients seen: %ld\n", NdisClients);

    Status = NmrDeregisterProvider(Handle);
    ok(Status == STATUS_SUCCESS || Status == STATUS_PENDING, "NmrDeregisterProvider 0x%lx\n", Status);
    if (Status == STATUS_PENDING)
        Status = NmrWaitForProviderDeregisterComplete(Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);

    TestAcceptingProvider();
}
