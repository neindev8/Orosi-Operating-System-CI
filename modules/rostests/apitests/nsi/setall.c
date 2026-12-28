/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Writing the IP interface MTU through NSI and through SetIpInterfaceEntry
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <apitest.h>
#include <winsock2.h>
#include <winternl.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <netiodef.h>
#include <wine/nsi.h>
#include <pseh/pseh2.h>

typedef DWORD (WINAPI *NSI_SET_ALL_PARAMETERS)(DWORD, DWORD, const NPI_MODULEID *, DWORD, const void *, DWORD,
                                               const void *, DWORD);

/* NsiSetAllParameters, reporting an exception (an unimplemented export) as a failure code. It is
   looked up at run time, so the test also builds and runs where nsi.dll only has a stub for it. */
static DWORD
SetRw(const NPI_MODULEID *Module, DWORD Table, const void *Key, DWORD KeySize, const void *Rw, DWORD RwSize)
{
    NSI_SET_ALL_PARAMETERS SetAll;
    DWORD Error = 0xdeadbeef;

    SetAll = (NSI_SET_ALL_PARAMETERS)GetProcAddress(GetModuleHandleW(L"nsi.dll"), "NsiSetAllParameters");
    ok(SetAll != NULL, "nsi.dll has no NsiSetAllParameters export\n");
    if (!SetAll)
        return Error;
    _SEH2_TRY
    {
        Error = SetAll(1, 0, Module, Table, Key, KeySize, Rw, RwSize);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        ok(0, "NsiSetAllParameters raised 0x%08lx\n", _SEH2_GetExceptionCode());
        Error = 0xdeadbeef;
    }
    _SEH2_END;
    return Error;
}

static ULONG
ReadMtu(const NPI_MODULEID *Module, const struct nsi_ip_interface_key *Key)
{
    struct nsi_ip_interface_rw Rw;
    DWORD Error;

    Error = NsiGetAllParameters(1, Module, NSI_IP_INTERFACE_TABLE, Key, sizeof(*Key), &Rw, sizeof(Rw), NULL, 0, NULL, 0);
    ok(Error == ERROR_SUCCESS, "NsiGetAllParameters: %lu\n", Error);
    return Error ? 0 : Rw.mtu;
}

static ULONG
ReadNlMtu(USHORT Family, NET_LUID Luid)
{
    MIB_IPINTERFACE_ROW Row;
    DWORD Error;

    InitializeIpInterfaceEntry(&Row);
    Row.Family = Family;
    Row.InterfaceLuid = Luid;
    Error = GetIpInterfaceEntry(&Row);
    ok(Error == ERROR_SUCCESS, "GetIpInterfaceEntry: %lu\n", Error);
    return Error ? 0 : Row.NlMtu;
}

static DWORD
SetNlMtu(USHORT Family, NET_LUID Luid, ULONG Mtu)
{
    MIB_IPINTERFACE_ROW Row;

    InitializeIpInterfaceEntry(&Row);
    Row.Family = Family;
    Row.InterfaceLuid = Luid;
    Row.NlMtu = Mtu;
    return SetIpInterfaceEntry(&Row);
}

static void
TestFamily(USHORT Family, const NPI_MODULEID *Module, const char *Name, ULONG Minimum)
{
    struct nsi_ip_interface_key *Keys = NULL, Key;
    struct nsi_ip_interface_rw *Rws = NULL, Rw;
    MIB_IPINTERFACE_ROW Row;
    MIB_IF_ROW2 IfRow;
    DWORD Count = 0, Error, i;
    ULONG Original, Target;
    BOOL Found = FALSE;

    Error = NsiAllocateAndGetTable(1, Module, NSI_IP_INTERFACE_TABLE, (void **)&Keys, sizeof(*Keys),
                                   (void **)&Rws, sizeof(*Rws), NULL, 0, NULL, 0, &Count, 0);
    ok(Error == ERROR_SUCCESS, "%s: NsiAllocateAndGetTable: %lu\n", Name, Error);
    if (Error)
        return;
    /* A non-loopback interface with room below its MTU */
    for (i = 0; i < Count; i++)
    {
        if (Rws[i].mtu != ~0u && Rws[i].mtu >= Minimum + 16)
        {
            Key = Keys[i];
            Rw = Rws[i];
            Found = TRUE;
            break;
        }
    }
    NsiFreeTable(Keys, Rws, NULL, NULL);
    if (!Found)
    {
        skip("%s: no interface to write\n", Name);
        return;
    }
    Original = Rw.mtu;
    Target = Original - 8;
    trace("%s: luid %I64x, mtu %lu -> %lu\n", Name, Key.luid.Value, Original, Target);

    /* The read-write section, written back with only the MTU changed */
    Rw.mtu = Target;
    Error = SetRw(Module, NSI_IP_INTERFACE_TABLE, &Key, sizeof(Key), &Rw, sizeof(Rw));
    ok(Error == ERROR_SUCCESS, "%s: NsiSetAllParameters(mtu %lu): %lu\n", Name, Target, Error);
    ok(ReadMtu(Module, &Key) == Target, "%s: NSI mtu not %lu after the write\n", Name, Target);
    ok(ReadNlMtu(Family, Key.luid) == Target, "%s: NlMtu not %lu after the NSI write\n", Name, Target);

    /* Sizes other than the row's are refused */
    Error = SetRw(Module, NSI_IP_INTERFACE_TABLE, &Key, sizeof(Key), &Rw, sizeof(Rw) - 4);
    ok(Error == ERROR_INVALID_PARAMETER, "%s: short rw: %lu\n", Name, Error);
    Error = SetRw(Module, NSI_IP_INTERFACE_TABLE, &Key, sizeof(Key) - 1, &Rw, sizeof(Rw));
    ok(Error == ERROR_INVALID_PARAMETER, "%s: short key: %lu\n", Name, Error);

    /* SetIpInterfaceEntry from a row that names only the MTU */
    InitializeIpInterfaceEntry(&Row);
    Row.Family = Family;
    Row.InterfaceLuid = Key.luid;
    Row.NlMtu = Original;
    Error = SetIpInterfaceEntry(&Row);
    ok(Error == ERROR_SUCCESS, "%s: SetIpInterfaceEntry(NlMtu %lu): %lu\n", Name, Original, Error);
    ok(ReadMtu(Module, &Key) == Original, "%s: NSI mtu not restored to %lu\n", Name, Original);
    ok(ReadNlMtu(Family, Key.luid) == Original, "%s: NlMtu not restored to %lu\n", Name, Original);

    /* The protocol minimum itself is accepted */
    Error = SetNlMtu(Family, Key.luid, Minimum);
    ok(Error == ERROR_SUCCESS, "%s: SetIpInterfaceEntry(NlMtu %lu): %lu\n", Name, Minimum, Error);
    ok(ReadNlMtu(Family, Key.luid) == Minimum, "%s: NlMtu not %lu\n", Name, Minimum);

    /* Above the link MTU the write succeeds and the value is capped at the link MTU */
    RtlZeroMemory(&IfRow, sizeof(IfRow));
    IfRow.InterfaceLuid = Key.luid;
    Error = GetIfEntry2(&IfRow);
    ok(Error == ERROR_SUCCESS, "%s: GetIfEntry2: %lu\n", Name, Error);
    if (Error == ERROR_SUCCESS && IfRow.Mtu >= Minimum && IfRow.Mtu < 9000)
    {
        Error = SetNlMtu(Family, Key.luid, 9000);
        ok(Error == ERROR_SUCCESS, "%s: SetIpInterfaceEntry(NlMtu 9000): %lu\n", Name, Error);
        Target = ReadNlMtu(Family, Key.luid);
        ok(Target == IfRow.Mtu, "%s: NlMtu %lu after writing 9000, link mtu %lu\n", Name, Target, IfRow.Mtu);
    }
    else
        skip("%s: link mtu %lu leaves no room above it\n", Name, IfRow.Mtu);

    Error = SetNlMtu(Family, Key.luid, Original);
    ok(Error == ERROR_SUCCESS, "%s: restoring NlMtu %lu: %lu\n", Name, Original, Error);

    /* Below the protocol minimum is refused and changes nothing */
    InitializeIpInterfaceEntry(&Row);
    Row.Family = Family;
    Row.InterfaceLuid = Key.luid;
    Row.NlMtu = Minimum - 1;
    Error = SetIpInterfaceEntry(&Row);
    ok(Error == ERROR_INVALID_PARAMETER, "%s: SetIpInterfaceEntry(NlMtu %lu): %lu\n", Name, Minimum - 1, Error);
    ok(ReadNlMtu(Family, Key.luid) == Original, "%s: NlMtu changed by a refused write\n", Name);
}

START_TEST(setall)
{
    struct nsi_ip_interface_key Key;
    struct nsi_ip_interface_rw Rw;
    DWORD Error;

    TestFamily(AF_INET, &NPI_MS_IPV4_MODULEID, "ipv4", 576);
    TestFamily(AF_INET6, &NPI_MS_IPV6_MODULEID, "ipv6", 1280);

    /* A table without a write path */
    memset(&Key, 0, sizeof(Key));
    memset(&Rw, 0, sizeof(Rw));
    Error = SetRw(&NPI_MS_IPV4_MODULEID, NSI_IP_FORWARD_TABLE, &Key, sizeof(Key), &Rw, sizeof(Rw));
    ok(Error == ERROR_NOT_SUPPORTED, "ipv4.forward: %lu\n", Error);
}
