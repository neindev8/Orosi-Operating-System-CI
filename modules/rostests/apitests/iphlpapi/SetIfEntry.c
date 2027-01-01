/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     What SetIfEntry changes, and what it leaves alone
 */

#include <apitest.h>
#include <iphlpapi.h>
#include <netioapi.h>

/* Every answer below was measured on Win11 26100.1742 (job j116, filed as
 * net/win11-26100-setifentry-adminstatus.txt) against an e1000e adapter. */
#define BOGUS_INDEX 0xFFFFFFF0
/* Not a valid MIB_IF_ADMIN_STATUS. Windows stores it anyway. */
#define NOT_A_STATUS 7

static BOOLEAN
FirstEthernet(_Out_ PMIB_IFROW Row)
{
    PMIB_IFTABLE Table;
    DWORD Size = 0, Error, i;
    BOOLEAN Found = FALSE;

    ZeroMemory(Row, sizeof(*Row));
    if (GetIfTable(NULL, &Size, FALSE) != ERROR_INSUFFICIENT_BUFFER)
        return FALSE;
    Table = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (!Table)
        return FALSE;
    Error = GetIfTable(Table, &Size, FALSE);
    if (Error == NO_ERROR)
    {
        for (i = 0; i < Table->dwNumEntries && !Found; ++i)
        {
            if (Table->table[i].dwType != MIB_IF_TYPE_ETHERNET)
                continue;
            if (Table->table[i].dwOperStatus != MIB_IF_OPER_STATUS_OPERATIONAL)
                continue;
            *Row = Table->table[i];
            Found = TRUE;
        }
    }
    HeapFree(GetProcessHeap(), 0, Table);
    return Found;
}

static DWORD
SetAdminStatus(_In_ DWORD Index, _In_ DWORD AdminStatus, _In_ DWORD Mtu)
{
    MIB_IFROW Row;

    /* Only the index and the administrative status are read. The MTU is passed deliberately:
     * on Windows a value here changes nothing, which is how we know the rest of the row is
     * ignored rather than applied. */
    ZeroMemory(&Row, sizeof(Row));
    Row.dwIndex = Index;
    Row.dwAdminStatus = AdminStatus;
    Row.dwMtu = Mtu;
    return SetIfEntry(&Row);
}

static DWORD
ReadAdminStatus(_In_ DWORD Index, _Out_ PMIB_IFROW Row)
{
    ZeroMemory(Row, sizeof(*Row));
    Row->dwIndex = Index;
    return GetIfEntry(Row);
}


/* A token with Administrators deny-only, which is what a non-elevated caller has.
 *
 * Nothing in the set path asks whether the caller is an administrator. The NSI device's ACL
 * does it instead - D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GR;;;AU), so Authenticated Users may open it
 * for reading only - and the write control code demands write access. That ACL is load-bearing
 * and a test that only ever runs elevated would not notice it being widened. */
static BOOLEAN
FilteredToken(_Out_ PHANDLE Filtered)
{
    SID_IDENTIFIER_AUTHORITY NtAuthority = { SECURITY_NT_AUTHORITY };
    SID_AND_ATTRIBUTES Deny;
    HANDLE Self;
    BOOL Ok;

    *Filtered = NULL;
    Deny.Attributes = 0;
    if (!AllocateAndInitializeSid(&NtAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                  DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &Deny.Sid))
        return FALSE;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_IMPERSONATE,
                          &Self))
    {
        FreeSid(Deny.Sid);
        return FALSE;
    }
    Ok = CreateRestrictedToken(Self, DISABLE_MAX_PRIVILEGE, 1, &Deny, 0, NULL, 0, NULL, Filtered);
    CloseHandle(Self);
    FreeSid(Deny.Sid);
    return Ok != FALSE;
}

START_TEST(SetIfEntry)
{
    MIB_IFROW Ethernet, Read;
    MIB_IF_ROW2 Read2;
    HANDLE Filtered;
    DWORD Error, BaselineAdmin, BaselineMtu, BaselineOper;

    Error = SetIfEntry(NULL);
    ok(Error == ERROR_INVALID_PARAMETER, "a row of NULL gave %lu\n", Error);

    Error = SetAdminStatus(BOGUS_INDEX, MIB_IF_ADMIN_STATUS_DOWN, 0);
    ok(Error == ERROR_FILE_NOT_FOUND, "an index nothing answers to gave %lu\n", Error);

    if (!FirstEthernet(&Ethernet))
    {
        skip("No operational Ethernet interface to set\n");
        return;
    }
    BaselineAdmin = Ethernet.dwAdminStatus;
    BaselineMtu = Ethernet.dwMtu;
    BaselineOper = Ethernet.dwOperStatus;
    ok(BaselineAdmin == MIB_IF_ADMIN_STATUS_UP, "an operational interface starts at %lu\n",
       BaselineAdmin);

    /* DOWN is stored, and that is all it does. */
    Error = SetAdminStatus(Ethernet.dwIndex, MIB_IF_ADMIN_STATUS_DOWN, 1);
    ok(Error == NO_ERROR, "setting it down gave %lu\n", Error);

    Error = ReadAdminStatus(Ethernet.dwIndex, &Read);
    ok(Error == NO_ERROR, "reading it back gave %lu\n", Error);
    ok(Read.dwAdminStatus == MIB_IF_ADMIN_STATUS_DOWN,
       "it was set down and reads %lu\n", Read.dwAdminStatus);
    ok(Read.dwOperStatus == BaselineOper,
       "the interface was taken down by an administrative status: operational %lu, was %lu\n",
       (ULONG)Read.dwOperStatus, BaselineOper);
    ok(Read.dwMtu == BaselineMtu,
       "the MTU in the row was applied: %lu, was %lu\n", Read.dwMtu, BaselineMtu);

    ZeroMemory(&Read2, sizeof(Read2));
    Read2.InterfaceIndex = Ethernet.dwIndex;
    Error = GetIfEntry2(&Read2);
    ok(Error == NO_ERROR, "GetIfEntry2 gave %lu\n", Error);
    if (Error == NO_ERROR)
    {
        ok(Read2.AdminStatus == MIB_IF_ADMIN_STATUS_DOWN,
           "the two views disagree: GetIfEntry2 says %d\n", (int)Read2.AdminStatus);
        ok(Read2.OperStatus == IfOperStatusUp,
           "the interface stopped being up: OperStatus %d\n", (int)Read2.OperStatus);
    }

    /* Not range-checked: a value that is not a status is kept and reported. */
    Error = SetAdminStatus(Ethernet.dwIndex, NOT_A_STATUS, 0);
    ok(Error == NO_ERROR, "a status of %u gave %lu\n", NOT_A_STATUS, Error);
    Error = ReadAdminStatus(Ethernet.dwIndex, &Read);
    ok(Error == NO_ERROR, "reading back %u gave %lu\n", NOT_A_STATUS, Error);
    ok(Read.dwAdminStatus == NOT_A_STATUS,
       "a status of %u came back as %lu\n", NOT_A_STATUS, Read.dwAdminStatus);

    /* Up again, and saying it twice is not an error. */
    Error = SetAdminStatus(Ethernet.dwIndex, MIB_IF_ADMIN_STATUS_UP, 0);
    ok(Error == NO_ERROR, "setting it up gave %lu\n", Error);
    Error = SetAdminStatus(Ethernet.dwIndex, MIB_IF_ADMIN_STATUS_UP, 0);
    ok(Error == NO_ERROR, "setting it up twice gave %lu\n", Error);
    Error = ReadAdminStatus(Ethernet.dwIndex, &Read);
    ok(Error == NO_ERROR, "reading it back gave %lu\n", Error);
    ok(Read.dwAdminStatus == MIB_IF_ADMIN_STATUS_UP,
       "it was set up and reads %lu\n", Read.dwAdminStatus);
    ok(Read.dwOperStatus == BaselineOper,
       "the interface did not survive the test: operational %lu, was %lu\n",
       (ULONG)Read.dwOperStatus, BaselineOper);

    /* Without administrative rights the write is refused and the read is not. Measured: DOWN and
     * UP both give ERROR_ACCESS_DENIED from a filtered token and nothing changes, while GET
     * works. The refusal comes from the device's ACL, so this is the only check that would
     * notice that ACL being widened. */
    if (!FilteredToken(&Filtered))
    {
        skip("Cannot build a filtered token: %lu\n", GetLastError());
    }
    else
    {
        if (!ImpersonateLoggedOnUser(Filtered))
        {
            skip("Cannot impersonate a filtered token: %lu\n", GetLastError());
        }
        else
        {
            Error = SetAdminStatus(Ethernet.dwIndex, MIB_IF_ADMIN_STATUS_DOWN, 0);
            ok(Error == ERROR_ACCESS_DENIED,
               "a caller without administrative rights set it down, and got %lu\n", Error);
            Error = ReadAdminStatus(Ethernet.dwIndex, &Read);
            ok(Error == NO_ERROR, "a read needs no rights, yet gave %lu\n", Error);
            ok(Read.dwAdminStatus == MIB_IF_ADMIN_STATUS_UP,
               "a refused write changed the stored status to %lu\n", Read.dwAdminStatus);
            RevertToSelf();
        }
        CloseHandle(Filtered);
    }

    /* Whatever happened above, leave it as it was found. */
    if (BaselineAdmin != MIB_IF_ADMIN_STATUS_UP)
        SetAdminStatus(Ethernet.dwIndex, BaselineAdmin, 0);
}
