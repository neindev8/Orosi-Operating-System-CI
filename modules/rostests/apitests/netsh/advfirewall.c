/*
 * PROJECT:     LiberNT
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests for the netsh advfirewall context, netsh command
 *              errors, and the interface ip context
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <apitest.h>

#define COBJMACROS
#include <windows.h>
#include <ole2.h>
#include <netfw.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <string.h>

#define OUTPUT_SIZE 16384

/* Runs netsh.exe with the given arguments; its stdout and stderr, with CR removed */
static
BOOL
RunNetsh(
    _In_ PCWSTR Arguments,
    _Out_writes_(Size) char *Output,
    _In_ DWORD Size,
    _Out_ DWORD *ExitCode)
{
    SECURITY_ATTRIBUTES Security = { sizeof(Security), NULL, TRUE };
    PROCESS_INFORMATION Process;
    STARTUPINFOW Startup;
    HANDLE Read, Write;
    WCHAR Command[512];
    DWORD Total = 0, Count, i, j;

    Output[0] = 0;
    *ExitCode = 0xFFFFFFFF;
    if (!CreatePipe(&Read, &Write, &Security, 0))
        return FALSE;
    SetHandleInformation(Read, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&Startup, sizeof(Startup));
    Startup.cb = sizeof(Startup);
    Startup.dwFlags = STARTF_USESTDHANDLES;
    Startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    Startup.hStdOutput = Write;
    Startup.hStdError = Write;
    _snwprintf(Command, ARRAYSIZE(Command) - 1, L"netsh.exe %ls", Arguments);
    Command[ARRAYSIZE(Command) - 1] = UNICODE_NULL;
    if (!CreateProcessW(NULL, Command, NULL, NULL, TRUE, 0, NULL, NULL, &Startup, &Process))
    {
        CloseHandle(Read);
        CloseHandle(Write);
        return FALSE;
    }
    CloseHandle(Write);

    while (Total < Size - 1 && ReadFile(Read, Output + Total, Size - 1 - Total, &Count, NULL) && Count != 0)
        Total += Count;
    Output[Total] = 0;
    CloseHandle(Read);

    ok(WaitForSingleObject(Process.hProcess, 30000) == WAIT_OBJECT_0, "netsh %ls did not end\n", Arguments);
    GetExitCodeProcess(Process.hProcess, ExitCode);
    CloseHandle(Process.hProcess);
    CloseHandle(Process.hThread);

    for (i = 0, j = 0; Output[i] != 0; i++)
    {
        if (Output[i] != '\r')
            Output[j++] = Output[i];
    }
    Output[j] = 0;
    return TRUE;
}

static const struct
{
    NET_FW_PROFILE_TYPE2 Type;
    const char *Name;
} Profiles[] =
{
    { NET_FW_PROFILE2_DOMAIN, "Domain" },
    { NET_FW_PROFILE2_PRIVATE, "Private" },
    { NET_FW_PROFILE2_PUBLIC, "Public" },
};

/* What "show <profiles> state" prints on Windows 11 26100 for these profiles */
static
BOOL
ExpectedState(
    _In_ INetFwPolicy2 *Policy,
    _In_ LONG Mask,
    _Out_writes_(Size) char *Expected,
    _In_ size_t Size)
{
    VARIANT_BOOL Enabled;
    size_t Length;
    ULONG i;
    HRESULT hr;

    Expected[0] = 0;
    for (i = 0; i < ARRAYSIZE(Profiles); i++)
    {
        if (!(Mask & Profiles[i].Type))
            continue;
        hr = INetFwPolicy2_get_FirewallEnabled(Policy, Profiles[i].Type, &Enabled);
        ok_hex(hr, S_OK);
        if (FAILED(hr))
            return FALSE;
        Length = strlen(Expected);
        _snprintf(Expected + Length, Size - Length - 1,
                  "\n%s Profile Settings: \n"
                  "----------------------------------------------------------------------\n"
                  "State                                 %s\n",
                  Profiles[i].Name, Enabled ? "ON" : "OFF");
        Expected[Size - 1] = 0;
    }
    Length = strlen(Expected);
    _snprintf(Expected + Length, Size - Length - 1, "Ok.\n\n");
    Expected[Size - 1] = 0;
    return TRUE;
}

static
VOID
TestShow(
    _In_ INetFwPolicy2 *Policy,
    _In_ PCWSTR Arguments,
    _In_ LONG Mask)
{
    static char Output[OUTPUT_SIZE], Expected[OUTPUT_SIZE];
    DWORD ExitCode;

    if (!ExpectedState(Policy, Mask, Expected, sizeof(Expected)))
        return;
    ok(RunNetsh(Arguments, Output, sizeof(Output), &ExitCode), "netsh %ls did not start: %lu\n", Arguments, GetLastError());
    ok(ExitCode == 0, "netsh %ls: exit %lu\n", Arguments, ExitCode);
    ok(strcmp(Output, Expected) == 0, "netsh %ls printed\n[%s]\nexpected\n[%s]\n", Arguments, Output, Expected);
}

static
VOID
TestSetState(
    _In_ INetFwPolicy2 *Policy)
{
    static char Output[OUTPUT_SIZE];
    VARIANT_BOOL Was = VARIANT_FALSE, Now = VARIANT_FALSE;
    DWORD ExitCode;
    HRESULT hr;

    hr = INetFwPolicy2_get_FirewallEnabled(Policy, NET_FW_PROFILE2_PRIVATE, &Was);
    ok_hex(hr, S_OK);
    if (FAILED(hr))
        return;

    ok(RunNetsh(Was ? L"advfirewall set privateprofile state off" : L"advfirewall set privateprofile state on",
                Output, sizeof(Output), &ExitCode), "netsh did not start\n");
    ok(ExitCode == 0, "set state: exit %lu, printed [%s]\n", ExitCode, Output);
    ok(strcmp(Output, "Ok.\n\n") == 0, "set state printed [%s]\n", Output);
    hr = INetFwPolicy2_get_FirewallEnabled(Policy, NET_FW_PROFILE2_PRIVATE, &Now);
    ok_hex(hr, S_OK);
    ok(Now == (Was ? VARIANT_FALSE : VARIANT_TRUE), "private profile state %d after set, was %d\n", Now, Was);
    TestShow(Policy, L"advfirewall show privateprofile state", NET_FW_PROFILE2_PRIVATE);

    /* put it back */
    ok(RunNetsh(Was ? L"advfirewall set privateprofile state on" : L"advfirewall set privateprofile state off",
                Output, sizeof(Output), &ExitCode), "netsh did not start\n");
    ok(ExitCode == 0, "restore state: exit %lu, printed [%s]\n", ExitCode, Output);
    hr = INetFwPolicy2_get_FirewallEnabled(Policy, NET_FW_PROFILE2_PRIVATE, &Now);
    ok_hex(hr, S_OK);
    ok(Now == Was, "private profile state %d after the restore, was %d\n", Now, Was);
}

static
VOID
TestBadArguments(VOID)
{
    static char Output[OUTPUT_SIZE];
    DWORD ExitCode;
    SIZE_T i;

    /* Every command here is refused by the advfirewall context's OWN handler, and on
     * Windows 11 26100.1742 every one of them prints its complaint and exits 1. That is
     * not the same as a refusal netsh's core makes while it matches tags, which prints
     * the usage and exits 0 - the interface tests cover that side. Which side answered
     * is the whole difference, so both sides are pinned, each against its measurement:
     *   show allprofiles nosuchsetting              exit 1
     *   set allprofiles state maybe                 exit 1
     *   set allprofiles nosuchsetting on            exit 1
     *   set allprofiles firewallpolicy bogus,...    exit 1
     *   set allprofiles state        (no value)     exit 1, usage only
     *   show nosuchprofile                          exit 1
     *   show allprofiles state       (the control)  exit 0
     * A netsh that makes all of these exit 0 is not being lenient, it is reporting that
     * it did something it refused to do. */
    static const struct
    {
        PCWSTR Command;
        PCSTR What;
    }
    Refused[] =
    {
        { L"advfirewall show allprofiles nosuchsetting",
          "a setting this context does not have" },
        { L"advfirewall set allprofiles state maybe",
          "a value the state setting cannot take" },
        { L"advfirewall set allprofiles nosuchsetting on",
          "a setting name the set command lacks" },
        { L"advfirewall set allprofiles firewallpolicy bogus,allowoutbound",
          "one bad half of a two-part value" },
        { L"advfirewall set allprofiles state",
          "a setting given with no value at all" },
        { L"advfirewall show nosuchprofile",
          "a profile name that does not exist" },
    };

    for (i = 0; i < ARRAYSIZE(Refused); i++)
    {
        ok(RunNetsh(Refused[i].Command, Output, sizeof(Output), &ExitCode),
           "netsh did not start\n");
        ok(ExitCode == 1, "%s: exit %lu, where Windows gives 1\n",
           Refused[i].What, ExitCode);
        ok(strstr(Output, "Ok.") == NULL, "%s: printed [%s]\n",
           Refused[i].What, Output);
    }

    /* The control, measured 0 in the same job: the same context and the same setting,
     * asked properly. A refusal that exits 1 says nothing unless an acceptance exits 0.
     * The successful SET is left to TestSetState, which already saves the profile state
     * and puts it back, rather than changing the firewall from here. */
    ok(RunNetsh(L"advfirewall show allprofiles state", Output, sizeof(Output), &ExitCode),
       "netsh did not start\n");
    ok(ExitCode == 0, "show allprofiles state: exit %lu, where Windows gives 0\n",
       ExitCode);
}

START_TEST(advfirewall)
{
    INetFwPolicy2 *Policy = NULL;
    LONG Current = 0;
    HRESULT hr;

    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    ok_hex(hr, S_OK);
    hr = CoCreateInstance(&CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER, &IID_INetFwPolicy2, (void **)&Policy);
    ok_hex(hr, S_OK);
    if (FAILED(hr))
    {
        CoUninitialize();
        return;
    }

    TestShow(Policy, L"advfirewall show allprofiles state", NET_FW_PROFILE2_ALL);
    TestShow(Policy, L"advfirewall show domainprofile state", NET_FW_PROFILE2_DOMAIN);
    TestShow(Policy, L"advfirewall show privateprofile state", NET_FW_PROFILE2_PRIVATE);
    TestShow(Policy, L"advfirewall show publicprofile state", NET_FW_PROFILE2_PUBLIC);
    hr = INetFwPolicy2_get_CurrentProfileTypes(Policy, &Current);
    ok_hex(hr, S_OK);
    if (SUCCEEDED(hr))
        TestShow(Policy, L"advfirewall show currentprofile state", Current);
    TestSetState(Policy);
    TestBadArguments();

    INetFwPolicy2_Release(Policy);
    CoUninitialize();
}

START_TEST(commands)
{
    static char Output[OUTPUT_SIZE];
    DWORD ExitCode;

    /* a command line netsh cannot run says so (Windows: "The following command was not found: ...") */
    ok(RunNetsh(L"nosuchcontext", Output, sizeof(Output), &ExitCode), "netsh did not start\n");
    ok(ExitCode == 1, "exit %lu\n", ExitCode);
    ok(strstr(Output, "The following command was not found: nosuchcontext.") != NULL, "printed [%s]\n", Output);

    ok(RunNetsh(L"advfirewall nosuchcommand x", Output, sizeof(Output), &ExitCode), "netsh did not start\n");
    ok(ExitCode == 1, "exit %lu\n", ExitCode);
    ok(strstr(Output, "The following command was not found: advfirewall nosuchcommand x.") != NULL, "printed [%s]\n", Output);
}

/* The name netsh knows an interface by is the one iphlpapi calls friendly.
   Returns FALSE when the machine has nothing this test can be run against. */
static
BOOL
FirstInterfaceName(
    _Out_writes_(Size) WCHAR *Name,
    _In_ size_t Size)
{
    IP_ADAPTER_ADDRESSES *Adapters = NULL, *Adapter;
    ULONG Length = 0, Error;
    BOOL Found = FALSE;

    Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                 NULL, NULL, &Length);
    if (Error != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Adapters = HeapAlloc(GetProcessHeap(), 0, Length);
    if (Adapters == NULL)
        return FALSE;
    Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                 NULL, Adapters, &Length);
    if (Error == NO_ERROR)
    {
        for (Adapter = Adapters; Adapter != NULL; Adapter = Adapter->Next)
        {
            if (Adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
                continue;
            if (Adapter->FriendlyName == NULL || Adapter->FriendlyName[0] == 0)
                continue;
            wcsncpy(Name, Adapter->FriendlyName, Size - 1);
            Name[Size - 1] = UNICODE_NULL;
            Found = TRUE;
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, Adapters);
    return Found;
}

/* Whether this interface has this IPv4 address right now. */
static
BOOL
HasAddress(
    _In_ PCWSTR FriendlyName,
    _In_ ULONG Address)
{
    IP_ADAPTER_ADDRESSES *Adapters = NULL, *Adapter;
    IP_ADAPTER_UNICAST_ADDRESS *Unicast;
    ULONG Length = 0, Error;
    BOOL Found = FALSE;

    Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                 NULL, NULL, &Length);
    if (Error != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Adapters = HeapAlloc(GetProcessHeap(), 0, Length);
    if (Adapters == NULL)
        return FALSE;
    Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                 NULL, Adapters, &Length);
    if (Error == NO_ERROR)
    {
        for (Adapter = Adapters; Adapter != NULL && !Found; Adapter = Adapter->Next)
        {
            if (Adapter->FriendlyName == NULL || wcscmp(Adapter->FriendlyName, FriendlyName) != 0)
                continue;
            for (Unicast = Adapter->FirstUnicastAddress; Unicast != NULL; Unicast = Unicast->Next)
            {
                SOCKADDR_IN *In = (SOCKADDR_IN *)Unicast->Address.lpSockaddr;

                if (Unicast->Address.lpSockaddr->sa_family == AF_INET &&
                    In->sin_addr.s_addr == Address)
                {
                    Found = TRUE;
                    break;
                }
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Adapters);
    return Found;
}

START_TEST(interface_ip)
{
    /* 10.77.3.9, in the order GetAdaptersAddresses reports it */
    const ULONG Probe = 0x09034d0a;
    static char Output[OUTPUT_SIZE];
    WCHAR Name[IF_MAX_STRING_SIZE + 1];
    WCHAR Command[512];
    DWORD ExitCode;

    if (!FirstInterfaceName(Name, ARRAYSIZE(Name)))
    {
        skip("no interface to set an address on\n");
        return;
    }
    trace("interface %ls\n", Name);

    /* Give the interface an address of its own to start from. The test is
       about what happens to this address, so without it there is nothing to
       watch. It also has something to say on its own: an address netsh
       reports having set is an address the interface has. That part is a
       guard rather than a reproduction - it passes wherever the set works -
       and it is what notices a set whose result is thrown away. */
    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address name=\"%ls\" source=static addr=10.77.3.9 mask=255.255.255.0",
               Name);
    Command[ARRAYSIZE(Command) - 1] = UNICODE_NULL;
    ok(RunNetsh(Command, Output, sizeof(Output), &ExitCode), "netsh did not start\n");
    ok(ExitCode == 0, "setting a static address did not work: exit %lu, printed [%s]\n", ExitCode, Output);
    if (ExitCode != 0)
        goto restore;
    ok(HasAddress(Name, Probe), "netsh reported success, yet the interface has no 10.77.3.9: [%s]\n", Output);

    /* One argument of this command is not an address, and netsh says so.
       Everything else on the line is good and asks for DHCP, which would
       take the static address away. A command that refuses an argument has
       to refuse the command: it cannot reject what it was given, say so,
       and then carry out the rest of it anyway. So the address set above
       must still be there afterwards, and the command must not report
       that it succeeded. */
    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address addr=999.999.999.999 name=\"%ls\" source=dhcp", Name);
    Command[ARRAYSIZE(Command) - 1] = UNICODE_NULL;
    ok(RunNetsh(Command, Output, sizeof(Output), &ExitCode), "netsh did not start\n");
    ok(ExitCode != 0, "an argument was refused, yet the command reported success: exit %lu, printed [%s]\n",
       ExitCode, Output);
    ok(HasAddress(Name, Probe),
       "the address was refused, yet the interface was put on DHCP anyway: exit %lu, printed [%s]\n",
       ExitCode, Output);

restore:
    /* Put it back on DHCP, which is how the test found it. */
    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address name=\"%ls\" source=dhcp", Name);
    Command[ARRAYSIZE(Command) - 1] = UNICODE_NULL;
    RunNetsh(Command, Output, sizeof(Output), &ExitCode);
}

/* Whether the interface is on DHCP, which is how we see whether a refused command was
   nevertheless carried out. */
static
BOOL
IsOnDhcp(
    _In_ PCWSTR FriendlyName)
{
    IP_ADAPTER_ADDRESSES *Adapters = NULL, *Adapter;
    ULONG Length = 0, Error;
    BOOL OnDhcp = FALSE;

    Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_ANYCAST,
                                 NULL, NULL, &Length);
    if (Error != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Adapters = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Length);
    if (Adapters == NULL)
        return FALSE;
    Error = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_ANYCAST,
                                 NULL, Adapters, &Length);
    if (Error == NO_ERROR)
    {
        for (Adapter = Adapters; Adapter != NULL; Adapter = Adapter->Next)
        {
            if (Adapter->FriendlyName == NULL || wcscmp(Adapter->FriendlyName, FriendlyName) != 0)
                continue;
            OnDhcp = (Adapter->Flags & IP_ADAPTER_DHCP_ENABLED) != 0;
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, Adapters);
    return OnDhcp;
}

/* An argument whose tag is not one this command knows.
 *
 * Measured on Win11 26100.1742 (job j122, net/win11-26100-netsh-unknown-tag.txt): such an
 * argument is refused BY NAME - "'nonsense' is not a valid argument for this command." - and the
 * command is not carried out. That refusal exits 0, which is worth asserting plainly because the
 * refusals either side of it do not: a duplicated tag and a value a known tag cannot take both
 * exit 1. Each case here puts the interface back on a static address first, so that "was it
 * carried out" is about that case and not about the one before it. */
static
BOOL
SetStatic(
    _In_ PCWSTR FriendlyName)
{
    WCHAR Command[512];
    char Output[2048];
    DWORD ExitCode;

    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address name=\"%ls\" static 10.0.2.15 255.255.255.0",
               FriendlyName);
    if (!RunNetsh(Command, Output, sizeof(Output), &ExitCode))
        return FALSE;
    return !IsOnDhcp(FriendlyName);
}

START_TEST(interface_tags)
{
    WCHAR Name[256];
    WCHAR Command[512];
    char Output[4096];
    DWORD ExitCode;

    if (!FirstInterfaceName(Name, ARRAYSIZE(Name)))
    {
        skip("No interface to configure\n");
        return;
    }
    if (!SetStatic(Name))
    {
        skip("Cannot put the interface on a static address\n");
        return;
    }

    /* An unknown tag, after the valid ones. */
    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address name=\"%ls\" source=dhcp nonsense=7", Name);
    ok(RunNetsh(Command, Output, sizeof(Output), &ExitCode), "could not run netsh\n");
    ok(strstr(Output, "'nonsense' is not a valid argument") != NULL,
       "an unknown argument was not refused by name: %s\n", Output);
    ok(strstr(Output, "acceptable value for addr") == NULL,
       "an unknown argument was taken for the address: %s\n", Output);
    ok(ExitCode == 0, "an unknown argument gave exit %lu, where Windows gives 0\n", ExitCode);
    ok(!IsOnDhcp(Name),
       "an unknown argument was refused and the command carried out anyway\n");

    /* The same with the unknown tag first: position makes no difference there. */
    ok(SetStatic(Name), "could not put the interface back on a static address\n");
    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address nonsense=7 name=\"%ls\" source=dhcp", Name);
    ok(RunNetsh(Command, Output, sizeof(Output), &ExitCode), "could not run netsh\n");
    ok(strstr(Output, "'nonsense' is not a valid argument") != NULL,
       "an unknown argument first was not refused by name: %s\n", Output);
    ok(!IsOnDhcp(Name),
       "an unknown argument first was refused and the command carried out anyway\n");

    /* A tag given twice is refused, and that one exits 1. */
    ok(SetStatic(Name), "could not put the interface back on a static address\n");
    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address name=\"%ls\" name=\"%ls\" source=dhcp", Name, Name);
    ok(RunNetsh(Command, Output, sizeof(Output), &ExitCode), "could not run netsh\n");
    ok(strstr(Output, "same name") != NULL,
       "a duplicated tag was not refused as one: %s\n", Output);
    ok(ExitCode != 0, "a duplicated tag gave exit 0, where Windows gives 1\n");
    ok(!IsOnDhcp(Name), "a duplicated tag was refused and the command carried out anyway\n");

    /* A known tag whose value it cannot take: refused, exit 1. */
    ok(SetStatic(Name), "could not put the interface back on a static address\n");
    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address name=\"%ls\" source=7", Name);
    ok(RunNetsh(Command, Output, sizeof(Output), &ExitCode), "could not run netsh\n");
    ok(ExitCode != 0, "an impossible value gave exit 0, where Windows gives 1\n");
    ok(!IsOnDhcp(Name), "an impossible value was refused and the command carried out anyway\n");

    /* Leave it on DHCP, which is how the image is configured. */
    _snwprintf(Command, ARRAYSIZE(Command) - 1,
               L"interface ip set address name=\"%ls\" source=dhcp", Name);
    RunNetsh(Command, Output, sizeof(Output), &ExitCode);
}
