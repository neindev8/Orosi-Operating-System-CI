/*
 * PROJECT:     LiberNT Setup
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     First-boot setup of a preinstalled LiberNT
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "libernt.h"
#include <winnls.h>
#include <tzlib.h>
#include <objbase.h>
#include <lm.h>
#include <ntsam.h>
#include <ntsecapi.h>
#include <userenv.h>
#include <ndk/exfuncs.h>
#include <ndk/setypes.h>

#include "oobe.h"
#include "resource.h"

#define NDEBUG
#include <debug.h>

#define OOBE_SKIPPED            1
#define OOBE_DEFAULT_HIVE       L"LiberNT.FirstBoot.Default"
#define OOBE_DRIVERS_TIMEOUT    (15 * 60 * 1000)
#define PM_APPLY_DONE           (WM_APP + 3)

NTSTATUS
WINAPI
SetAccountsDomainSid(
    PSID DomainSid,
    LPCWSTR DomainName);

HANDLE ProcessHeap;
SETUPDATA SetupData;

static INT_PTR CALLBACK FinishPageProc(HWND, UINT, WPARAM, LPARAM);
static INT_PTR CALLBACK StoragePageProc(HWND, UINT, WPARAM, LPARAM);

static const SETUP_PAGE_INFO ComponentPages[] =
{
    { IDD_APPSPAGE,     AppsPageProc,     IDS_APPSTITLE,        IDS_APPSSUBTITLE,        SETUP_PAGE_CLOSE },
    { IDD_PROCESSPAGE,  FinishPageProc,   IDS_OOBE_FINISHTITLE, IDS_OOBE_FINISHSUBTITLE, SETUP_PAGE_CLOSE },
};

static BOOL ComponentsOnly;
static BOOL FirstBootRun;

static const SETUP_PAGE_INFO OobePages[] =
{
    { IDD_STORAGEPAGE,  StoragePageProc,  IDS_OOBE_STORAGETITLE, IDS_OOBE_STORAGESUBTITLE, SETUP_PAGE_CLOSE },
    { IDD_LANGUAGEPAGE, LanguagePageProc, IDS_OOBE_REGIONTITLE, IDS_OOBE_REGIONSUBTITLE, SETUP_PAGE_CLOSE },
    { IDD_ACCOUNTPAGE,  AccountPageProc,  IDS_ACCOUNTTITLE,     IDS_ACCOUNTZONESUBTITLE, SETUP_PAGE_BACK | SETUP_PAGE_CLOSE },
    { IDD_APPSPAGE,     AppsPageProc,     IDS_APPSTITLE,        IDS_APPSSUBTITLE,        SETUP_PAGE_BACK | SETUP_PAGE_CLOSE },
    { IDD_PROCESSPAGE,  FinishPageProc,   IDS_OOBE_FINISHTITLE, IDS_OOBE_FINISHSUBTITLE, SETUP_PAGE_CLOSE },
};

typedef struct _CHOICE_LIST
{
    PSETUP_CHOICE Items;
    ULONG Count;
} CHOICE_LIST, *PCHOICE_LIST;

static CHOICE_LIST LocaleList;

static BOOL
AddChoice(
    _Inout_ PCHOICE_LIST List,
    _In_ PCWSTR Id,
    _In_ PCWSTR Name)
{
    PSETUP_CHOICE Items;

    Items = List->Items ? HeapReAlloc(ProcessHeap, 0, List->Items, (List->Count + 1) * sizeof(*Items))
                        : HeapAlloc(ProcessHeap, 0, sizeof(*Items));
    if (!Items)
        return FALSE;

    StringCchCopyW(Items[List->Count].Id, ARRAYSIZE(Items[List->Count].Id), Id);
    StringCchCopyW(Items[List->Count].Name, ARRAYSIZE(Items[List->Count].Name), Name);
    List->Items = Items;
    List->Count++;
    return TRUE;
}

static BOOL
CALLBACK
AddLocaleChoice(
    LPWSTR LocaleString)
{
    WCHAR Name[128];
    LCID Lcid = wcstoul(LocaleString, NULL, 16);

    if (GetLocaleInfoW(Lcid, LOCALE_SLOCALIZEDDISPLAYNAME, Name, ARRAYSIZE(Name)))
        AddChoice(&LocaleList, LocaleString, Name);
    return TRUE;
}

VOID
LoadLanguageChoices(
    _Inout_ PSETUPDATA pSetupData)
{
    CHOICE_LIST Layouts = { NULL, 0 };
    WCHAR Klid[KL_NAMELENGTH];
    WCHAR Name[128];
    DWORD cchKlid, cbName, cbLoaded, Index;
    HKEY hLayouts, hLayout;

    if (pSetupData->Locales)
        return;

    EnumSystemLocalesW(AddLocaleChoice, LCID_INSTALLED);
    pSetupData->Locales = LocaleList.Items;
    pSetupData->LocaleCount = LocaleList.Count;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts",
                      0, KEY_ENUMERATE_SUB_KEYS, &hLayouts) != ERROR_SUCCESS)
    {
        return;
    }

    for (Index = 0; ; Index++)
    {
        cchKlid = ARRAYSIZE(Klid);
        if (RegEnumKeyExW(hLayouts, Index, Klid, &cchKlid, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (RegOpenKeyExW(hLayouts, Klid, 0, KEY_QUERY_VALUE, &hLayout) != ERROR_SUCCESS)
            continue;
        cbName = sizeof(Name);
        if (RegLoadMUIStringW(hLayout, L"Layout Display Name", Name, sizeof(Name), &cbLoaded, 0, NULL) == ERROR_SUCCESS ||
            RegGetValueW(hLayout, NULL, L"Layout Text", RRF_RT_REG_SZ, NULL, Name, &cbName) == ERROR_SUCCESS)
        {
            AddChoice(&Layouts, Klid, Name);
        }
        RegCloseKey(hLayout);
    }
    RegCloseKey(hLayouts);

    pSetupData->Layouts = Layouts.Items;
    pSetupData->LayoutCount = Layouts.Count;
}

VOID
ApplyLanguageChoice(
    _Inout_ PSETUPDATA pSetupData,
    _In_ PCWSTR LocaleId,
    _In_ PCWSTR LayoutId)
{
    WCHAR Locale[ARRAYSIZE(pSetupData->DefaultLanguage)];
    WCHAR Layout[ARRAYSIZE(pSetupData->DefaultKBLayout)];

    StringCchCopyW(Locale, ARRAYSIZE(Locale), LocaleId);
    StringCchCopyW(Layout, ARRAYSIZE(Layout), LayoutId);
    StringCchCopyW(pSetupData->DefaultLanguage, ARRAYSIZE(pSetupData->DefaultLanguage), Locale);
    StringCchCopyW(pSetupData->DefaultKBLayout, ARRAYSIZE(pSetupData->DefaultKBLayout), Layout);
}

static BOOL
EnableTokenPrivilege(
    _In_ PCWSTR Privilege)
{
    TOKEN_PRIVILEGES Privileges;
    HANDLE hToken;
    BOOL Success;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &hToken))
        return FALSE;

    Privileges.PrivilegeCount = 1;
    Privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    Success = LookupPrivilegeValueW(NULL, Privilege, &Privileges.Privileges[0].Luid) &&
              AdjustTokenPrivileges(hToken, FALSE, &Privileges, 0, NULL, NULL) &&
              GetLastError() == ERROR_SUCCESS;
    CloseHandle(hToken);
    return Success;
}

static VOID
SetStringValue(
    _In_ HKEY hKey,
    _In_ PCWSTR Name,
    _In_ PCWSTR Value)
{
    RegSetValueExW(hKey, Name, 0, REG_SZ, (const BYTE*)Value, (DWORD)((wcslen(Value) + 1) * sizeof(WCHAR)));
}

static VOID
WriteUserRegion(
    _In_ HKEY hUser,
    _In_ LCID Lcid,
    _In_ PCWSTR LayoutId)
{
    static const struct
    {
        LCTYPE Type;
        PCWSTR Name;
    } Values[] =
    {
        { LOCALE_SNAME, L"LocaleName" },
        { LOCALE_SDECIMAL, L"sDecimal" },
        { LOCALE_STHOUSAND, L"sThousand" },
        { LOCALE_SNEGATIVESIGN, L"sNegativeSign" },
        { LOCALE_SPOSITIVESIGN, L"sPositiveSign" },
        { LOCALE_SGROUPING, L"sGrouping" },
        { LOCALE_SLIST, L"sList" },
        { LOCALE_SNATIVEDIGITS, L"sNativeDigits" },
        { LOCALE_INEGNUMBER, L"iNegNumber" },
        { LOCALE_IDIGITS, L"iDigits" },
        { LOCALE_ILZERO, L"iLZero" },
        { LOCALE_IMEASURE, L"iMeasure" },
        { LOCALE_IDIGITSUBSTITUTION, L"NumShape" },
        { LOCALE_SCURRENCY, L"sCurrency" },
        { LOCALE_SMONDECIMALSEP, L"sMonDecimalSep" },
        { LOCALE_SMONTHOUSANDSEP, L"sMonThousandSep" },
        { LOCALE_SMONGROUPING, L"sMonGrouping" },
        { LOCALE_ICURRENCY, L"iCurrency" },
        { LOCALE_INEGCURR, L"iNegCurr" },
        { LOCALE_ICURRDIGITS, L"iCurrDigits" },
        { LOCALE_STIMEFORMAT, L"sTimeFormat" },
        { LOCALE_SSHORTTIME, L"sShortTime" },
        { LOCALE_STIME, L"sTime" },
        { LOCALE_S1159, L"s1159" },
        { LOCALE_S2359, L"s2359" },
        { LOCALE_ITIME, L"iTime" },
        { LOCALE_ITIMEMARKPOSN, L"iTimePrefix" },
        { LOCALE_ITLZERO, L"iTLZero" },
        { LOCALE_SLONGDATE, L"sLongDate" },
        { LOCALE_SSHORTDATE, L"sShortDate" },
        { LOCALE_SYEARMONTH, L"sYearMonth" },
        { LOCALE_SDATE, L"sDate" },
        { LOCALE_IFIRSTDAYOFWEEK, L"iFirstDayOfWeek" },
        { LOCALE_IFIRSTWEEKOFYEAR, L"iFirstWeekOfYear" },
        { LOCALE_IDATE, L"iDate" },
        { LOCALE_ICALENDARTYPE, L"iCalendarType" },
        { LOCALE_SCOUNTRY, L"sCountry" },
        { LOCALE_SABBREVLANGNAME, L"sLanguage" },
        { LOCALE_ICOUNTRY, L"iCountry" },
    };
    WCHAR Text[96];
    HKEY hKey;
    ULONG Index;

    if (RegCreateKeyExW(hUser, L"Control Panel\\International", 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
    {
        StringCchPrintfW(Text, ARRAYSIZE(Text), L"%08lX", Lcid);
        SetStringValue(hKey, L"Locale", Text);
        for (Index = 0; Index < ARRAYSIZE(Values); Index++)
        {
            if (GetLocaleInfoW(Lcid, Values[Index].Type | LOCALE_NOUSEROVERRIDE, Text, ARRAYSIZE(Text)))
                SetStringValue(hKey, Values[Index].Name, Text);
        }
        RegCloseKey(hKey);
    }

    if (RegCreateKeyExW(hUser, L"Control Panel\\Desktop", 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
    {
        StringCchPrintfW(Text, ARRAYSIZE(Text), L"%04X", LANGIDFROMLCID(Lcid));
        SetStringValue(hKey, L"MultiUILanguageId", Text);
        RegCloseKey(hKey);
    }

    if (GetLocaleInfoW(Lcid, LOCALE_IGEOID | LOCALE_NOUSEROVERRIDE, Text, ARRAYSIZE(Text)) &&
        RegCreateKeyExW(hUser, L"Control Panel\\International\\Geo", 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
    {
        SetStringValue(hKey, L"Nation", Text);
        RegCloseKey(hKey);
    }

    RegDeleteTreeW(hUser, L"Keyboard Layout\\Preload");
    if (RegCreateKeyExW(hUser, L"Keyboard Layout\\Preload", 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
    {
        SetStringValue(hKey, L"1", LayoutId);
        RegCloseKey(hKey);
    }
}

static VOID
WriteSystemLanguage(
    _In_ LCID Lcid)
{
    static const struct
    {
        LCTYPE Type;
        PCWSTR Name;
    } CodePages[] =
    {
        { LOCALE_IDEFAULTANSICODEPAGE, L"ACP" },
        { LOCALE_IDEFAULTCODEPAGE, L"OEMCP" },
        { LOCALE_IDEFAULTMACCODEPAGE, L"MACCP" },
    };
    WCHAR Text[16];
    BOOL Legacy;
    HKEY hKey;
    ULONG Index;

    Legacy = GetLocaleInfoW(Lcid, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_NOUSEROVERRIDE, Text, ARRAYSIZE(Text)) &&
             wcstoul(Text, NULL, 10) != CP_ACP;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Nls\\Language",
                      0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        StringCchPrintfW(Text, ARRAYSIZE(Text), L"%04X", LANGIDFROMLCID(Lcid));
        SetStringValue(hKey, L"InstallLanguage", Text);
        if (Legacy)
            SetStringValue(hKey, L"Default", Text);
        RegCloseKey(hKey);
    }

    if (Legacy &&
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Nls\\CodePage",
                      0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        for (Index = 0; Index < ARRAYSIZE(CodePages); Index++)
        {
            if (GetLocaleInfoW(Lcid, CodePages[Index].Type | LOCALE_NOUSEROVERRIDE, Text, ARRAYSIZE(Text)))
                SetStringValue(hKey, CodePages[Index].Name, Text);
        }
        RegCloseKey(hKey);
    }
}

static VOID
ApplyRegion(
    _In_ PSETUPDATA pSetupData)
{
    WCHAR HivePath[MAX_PATH];
    DWORD cchHivePath = ARRAYSIZE(HivePath);
    LCID Lcid = wcstoul(pSetupData->DefaultLanguage, NULL, 16);
    HKEY hUser;
    LONG Error;

    WriteSystemLanguage(Lcid);
    WriteUserRegion(HKEY_CURRENT_USER, Lcid, pSetupData->DefaultKBLayout);

    if (RegOpenKeyExW(HKEY_USERS, L".DEFAULT", 0, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &hUser) == ERROR_SUCCESS)
    {
        WriteUserRegion(hUser, Lcid, pSetupData->DefaultKBLayout);
        RegCloseKey(hUser);
    }

    if (!GetDefaultUserProfileDirectoryW(HivePath, &cchHivePath) ||
        FAILED(StringCchCatW(HivePath, ARRAYSIZE(HivePath), L"\\NTUSER.DAT")))
    {
        return;
    }

    EnableTokenPrivilege(SE_BACKUP_NAME);
    EnableTokenPrivilege(SE_RESTORE_NAME);
    Error = RegLoadKeyW(HKEY_USERS, OOBE_DEFAULT_HIVE, HivePath);
    if (Error != ERROR_SUCCESS)
    {
        DPRINT1("Could not load %S (error %ld)\n", HivePath, Error);
        return;
    }

    if (RegOpenKeyExW(HKEY_USERS, OOBE_DEFAULT_HIVE, 0, KEY_CREATE_SUB_KEY | KEY_SET_VALUE | DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE, &hUser) == ERROR_SUCCESS)
    {
        WriteUserRegion(hUser, Lcid, pSetupData->DefaultKBLayout);
        RegCloseKey(hUser);
    }
    RegUnLoadKeyW(HKEY_USERS, OOBE_DEFAULT_HIVE);
}

static VOID
ApplyTimeZone(
    _In_ PSETUPDATA pSetupData)
{
    DYNAMIC_TIME_ZONE_INFORMATION Zone;
    REG_TZI_FORMAT ZoneInfo;
    WCHAR KeyName[128];
    ULONG StandardSize, DaylightSize, ZoneIndex;
    DWORD cchKeyName, Index;
    HKEY hZones, hZone;
    BOOL Found = FALSE;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones",
                      0, KEY_ENUMERATE_SUB_KEYS, &hZones) != ERROR_SUCCESS)
    {
        return;
    }

    for (Index = 0; !Found; Index++)
    {
        cchKeyName = ARRAYSIZE(KeyName);
        if (RegEnumKeyExW(hZones, Index, KeyName, &cchKeyName, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (RegOpenKeyExW(hZones, KeyName, 0, KEY_QUERY_VALUE, &hZone) != ERROR_SUCCESS)
            continue;

        ZeroMemory(&Zone, sizeof(Zone));
        StandardSize = sizeof(Zone.StandardName);
        DaylightSize = sizeof(Zone.DaylightName);
        if (QueryTimeZoneData(hZone, &ZoneIndex, &ZoneInfo, NULL, NULL,
                              Zone.StandardName, &StandardSize,
                              Zone.DaylightName, &DaylightSize) == ERROR_SUCCESS &&
            ZoneIndex == pSetupData->TimeZoneIndex)
        {
            Found = TRUE;
        }
        RegCloseKey(hZone);
    }
    RegCloseKey(hZones);

    if (!Found)
    {
        DPRINT1("Time zone index %lu not found\n", pSetupData->TimeZoneIndex);
        return;
    }

    Zone.Bias = ZoneInfo.Bias;
    Zone.StandardBias = ZoneInfo.StandardBias;
    Zone.DaylightBias = ZoneInfo.DaylightBias;
    Zone.StandardDate = ZoneInfo.StandardDate;
    Zone.DaylightDate = ZoneInfo.DaylightDate;
    StringCchCopyW(Zone.TimeZoneKeyName, ARRAYSIZE(Zone.TimeZoneKeyName), KeyName);
    Zone.DynamicDaylightTimeDisabled = !pSetupData->AutoDaylight;

    EnableTokenPrivilege(SE_TIME_ZONE_NAME);
    if (!SetDynamicTimeZoneInformation(&Zone))
        DPRINT1("SetDynamicTimeZoneInformation(%S) failed, error %lu\n", KeyName, GetLastError());
    SetAutoDaylight(pSetupData->AutoDaylight);
}

static DWORD
ApplyComputerName(
    _In_ PSETUPDATA pSetupData)
{
    WCHAR Current[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD cchCurrent = ARRAYSIZE(Current);
    NTSTATUS Status;

    if (GetComputerNameExW(ComputerNamePhysicalNetBIOS, Current, &cchCurrent) &&
        _wcsicmp(Current, pSetupData->ComputerName) == 0)
    {
        return ERROR_SUCCESS;
    }

    if (!SetComputerNameExW(ComputerNamePhysicalDnsHostname, pSetupData->ComputerName))
        return GetLastError();

    Status = SetAccountsDomainSid(NULL, pSetupData->ComputerName);
    return NT_SUCCESS(Status) ? ERROR_SUCCESS : RtlNtStatusToDosError(Status);
}

static DWORD
AddToLocalGroup(
    _In_ WELL_KNOWN_SID_TYPE GroupType,
    _In_ PSID UserSid)
{
    BYTE GroupSid[SECURITY_MAX_SID_SIZE];
    DWORD cbGroupSid = sizeof(GroupSid);
    WCHAR Group[GNLEN + 1], Domain[DNLEN + 1];
    DWORD cchGroup = ARRAYSIZE(Group), cchDomain = ARRAYSIZE(Domain);
    LOCALGROUP_MEMBERS_INFO_0 Member;
    SID_NAME_USE Use;
    NET_API_STATUS Status;

    if (!CreateWellKnownSid(GroupType, NULL, GroupSid, &cbGroupSid) ||
        !LookupAccountSidW(NULL, GroupSid, Group, &cchGroup, Domain, &cchDomain, &Use))
    {
        return GetLastError();
    }

    Member.lgrmi0_sid = UserSid;
    Status = NetLocalGroupAddMembers(NULL, Group, 0, (LPBYTE)&Member, 1);
    return (Status == ERROR_MEMBER_IN_ALIAS) ? NERR_Success : Status;
}

static VOID
SetAccountPasswordHint(
    _In_ PSETUPDATA pSetupData)
{
    UNICODE_STRING DomainName, UserName;
    SAM_HANDLE ServerHandle = NULL, DomainHandle = NULL, UserHandle = NULL;
    USER_EXTENDED_INFORMATION Info;
    PSID DomainSid = NULL;
    PULONG RelativeIds = NULL;
    PSID_NAME_USE Use = NULL;

    if (!pSetupData->PasswordHint[0])
        return;

    RtlInitUnicodeString(&DomainName, pSetupData->ComputerName);
    RtlInitUnicodeString(&UserName, pSetupData->UserName);

    if (NT_SUCCESS(SamConnect(NULL, &ServerHandle, SAM_SERVER_CONNECT | SAM_SERVER_LOOKUP_DOMAIN, NULL)) &&
        NT_SUCCESS(SamLookupDomainInSamServer(ServerHandle, &DomainName, &DomainSid)) &&
        NT_SUCCESS(SamOpenDomain(ServerHandle, DOMAIN_LOOKUP, DomainSid, &DomainHandle)) &&
        NT_SUCCESS(SamLookupNamesInDomain(DomainHandle, 1, &UserName, &RelativeIds, &Use)) &&
        Use[0] == SidTypeUser &&
        NT_SUCCESS(SamOpenUser(DomainHandle, USER_WRITE_PREFERENCES, RelativeIds[0], &UserHandle)))
    {
        ZeroMemory(&Info, sizeof(Info));
        Info.ExtendedWhichFields = USER_EXTENDED_FIELD_PASSWORD_HINT;
        RtlInitUnicodeString(&Info.PasswordHint, pSetupData->PasswordHint);
        SamSetInformationUser(UserHandle, UserExtendedInformation, &Info);
    }

    if (UserHandle != NULL)
        SamCloseHandle(UserHandle);
    if (DomainHandle != NULL)
        SamCloseHandle(DomainHandle);
    if (ServerHandle != NULL)
        SamCloseHandle(ServerHandle);
    if (DomainSid != NULL)
        SamFreeMemory(DomainSid);
    if (RelativeIds != NULL)
        SamFreeMemory(RelativeIds);
    if (Use != NULL)
        SamFreeMemory(Use);
}

static DWORD
CreateAccount(
    _In_ PSETUPDATA pSetupData)
{
    USER_INFO_1 Info;
    BYTE UserSid[SECURITY_MAX_SID_SIZE];
    DWORD cbUserSid = sizeof(UserSid);
    WCHAR Domain[DNLEN + 1];
    DWORD cchDomain = ARRAYSIZE(Domain);
    SID_NAME_USE Use;
    NET_API_STATUS Status;
    HKEY hKey;

    ZeroMemory(&Info, sizeof(Info));
    Info.usri1_name = pSetupData->UserName;
    Info.usri1_password = pSetupData->Password;
    Info.usri1_priv = USER_PRIV_USER;
    Info.usri1_flags = UF_SCRIPT | UF_NORMAL_ACCOUNT | UF_DONT_EXPIRE_PASSWD;
    if (!pSetupData->Password[0])
        Info.usri1_flags |= UF_PASSWD_NOTREQD;

    Status = NetUserAdd(NULL, 1, (LPBYTE)&Info, NULL);
    if (Status != NERR_Success)
        return Status;

    SetAccountPasswordHint(pSetupData);

    if (!LookupAccountNameW(NULL, pSetupData->UserName, UserSid, &cbUserSid, Domain, &cchDomain, &Use))
        return GetLastError();

    Status = AddToLocalGroup(WinBuiltinAdministratorsSid, UserSid);
    if (Status != NERR_Success)
        return Status;
    AddToLocalGroup(WinBuiltinUsersSid, UserSid);

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
                      0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        SetStringValue(hKey, L"DefaultUserName", pSetupData->UserName);
        SetStringValue(hKey, L"DefaultDomainName", pSetupData->ComputerName);
        if (pSetupData->Password[0])
        {
            SetStringValue(hKey, L"AutoAdminLogon", L"0");
            RegDeleteValueW(hKey, L"DefaultPassword");
        }
        else
        {
            SetStringValue(hKey, L"AutoAdminLogon", L"1");
            SetStringValue(hKey, L"DefaultPassword", L"");
        }
        RegCloseKey(hKey);
    }

    return NERR_Success;
}

/* Retire the preinstall setup account (the account-domain RID 500, named
 * by the SetupAccountRid marker written at install time). The account is
 * disabled only when the just-created user is an enabled member of the
 * Administrators alias; every check failure leaves RID 500 enabled and
 * keeps the marker, so a later boot retries instead of locking out. */
static DWORD
DisableSetupAccount(
    _In_ PSETUPDATA pSetupData)
{
    LSA_OBJECT_ATTRIBUTES ObjectAttributes;
    LSA_HANDLE PolicyHandle = NULL;
    PPOLICY_ACCOUNT_DOMAIN_INFO AccountDomain = NULL;
    PSID SetupSid = NULL, UserSid = NULL;
    BYTE SetupSidBuffer[SECURITY_MAX_SID_SIZE];
    BYTE UserSidBuffer[SECURITY_MAX_SID_SIZE];
    DWORD cbSetupSid = sizeof(SetupSidBuffer), cbUserSid = sizeof(UserSidBuffer);
    BYTE AdminSidBuffer[SECURITY_MAX_SID_SIZE];
    DWORD cbAdminSid = sizeof(AdminSidBuffer);
    WCHAR SetupName[UNLEN + 1], AdminGroup[GNLEN + 1], Domain[DNLEN + 1];
    WCHAR DefaultName[UNLEN + 1];
    DWORD cchName, cchAdmin, cchDomain;
    DWORD Rid = 0, cbData = sizeof(Rid), dwType, Entries = 0, Total = 0, i;
    DWORD_PTR Resume = 0;
    DWORD Error = ERROR_SUCCESS;
    HKEY hKey = NULL;
    LONG RegError;
    SID_NAME_USE Use;
    PLOCALGROUP_MEMBERS_INFO_0 Members = NULL;
    PUSER_INFO_1 Info = NULL;
    USER_INFO_1008 Flags;
    NET_API_STATUS Status;
    NTSTATUS NtStatus;
    ULONG DomainSubAuthorityCount;

    RegError = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0,
                             KEY_QUERY_VALUE | KEY_SET_VALUE, &hKey);
    if (RegError != ERROR_SUCCESS)
        return (DWORD)RegError;

    RegError = RegQueryValueExW(hKey, L"SetupAccountRid", NULL, &dwType,
                                (PBYTE)&Rid, &cbData);
    RegCloseKey(hKey);
    hKey = NULL;
    if (RegError != ERROR_SUCCESS || dwType != REG_DWORD ||
        Rid != DOMAIN_USER_RID_ADMIN)
    {
        /* Not a preinstall session: nothing to retire. */
        return ERROR_SUCCESS;
    }

    /* Identify the setup account by SID, never by a hardcoded name. */
    memset(&ObjectAttributes, 0, sizeof(ObjectAttributes));
    NtStatus = LsaOpenPolicy(NULL, &ObjectAttributes,
                             POLICY_VIEW_LOCAL_INFORMATION, &PolicyHandle);
    if (NT_SUCCESS(NtStatus))
        NtStatus = LsaQueryInformationPolicy(PolicyHandle,
                                             PolicyAccountDomainInformation,
                                             (PVOID *)&AccountDomain);
    if (PolicyHandle != NULL)
        LsaClose(PolicyHandle);
    if (!NT_SUCCESS(NtStatus) || AccountDomain == NULL)
    {
        DPRINT1("DisableSetupAccount: account domain unavailable, setup account left enabled (Status 0x%08lx)\n", NtStatus);
        return RtlNtStatusToDosError(NtStatus);
    }

    DomainSubAuthorityCount = *RtlSubAuthorityCountSid(AccountDomain->DomainSid);
    if (cbSetupSid < RtlLengthRequiredSid(DomainSubAuthorityCount + 1))
    {
        Error = ERROR_INSUFFICIENT_BUFFER;
        goto done;
    }
    SetupSid = (PSID)SetupSidBuffer;
    RtlCopySid(cbSetupSid, SetupSid, AccountDomain->DomainSid);
    *RtlSubAuthorityCountSid(SetupSid) = DomainSubAuthorityCount + 1;
    *RtlSubAuthoritySid(SetupSid, DomainSubAuthorityCount) = DOMAIN_USER_RID_ADMIN;

    cchName = ARRAYSIZE(SetupName);
    cchDomain = ARRAYSIZE(Domain);
    if (!LookupAccountSidW(NULL, SetupSid, SetupName, &cchName,
                           Domain, &cchDomain, &Use))
    {
        Error = GetLastError();
        DPRINT1("DisableSetupAccount: setup account name unresolved (%lu), left enabled\n", Error);
        goto done;
    }

    cbUserSid = sizeof(UserSidBuffer);
    cchDomain = ARRAYSIZE(Domain);
    if (!LookupAccountNameW(NULL, pSetupData->UserName, (PSID)UserSidBuffer,
                            &cbUserSid, Domain, &cchDomain, &Use))
    {
        Error = GetLastError();
        DPRINT1("DisableSetupAccount: new user SID unresolved (%lu), setup account left enabled\n", Error);
        goto done;
    }
    if (Use != SidTypeUser)
    {
        DPRINT1("DisableSetupAccount: %S is not a user, setup account left enabled\n", pSetupData->UserName);
        Error = ERROR_NONE_MAPPED;
        goto done;
    }
    UserSid = (PSID)UserSidBuffer;
    if (RtlEqualSid(UserSid, SetupSid))
    {
        DPRINT1("DisableSetupAccount: setup account cannot retire itself, left enabled\n");
        Error = ERROR_NONE_MAPPED;
        goto done;
    }

    /* Check (b): the new user must be a member of Administrators. */
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL,
                            (PSID)AdminSidBuffer, &cbAdminSid))
    {
        Error = GetLastError();
        goto done;
    }
    cchAdmin = ARRAYSIZE(AdminGroup);
    cchDomain = ARRAYSIZE(Domain);
    if (!LookupAccountSidW(NULL, (PSID)AdminSidBuffer, AdminGroup, &cchAdmin,
                           Domain, &cchDomain, &Use))
    {
        Error = GetLastError();
        goto done;
    }
    Status = NetLocalGroupGetMembers(NULL, AdminGroup, 0, (LPBYTE *)&Members,
                                     MAX_PREFERRED_LENGTH, &Entries, &Total,
                                     &Resume);
    if (Status != NERR_Success)
    {
        Error = (DWORD)Status;
        DPRINT1("DisableSetupAccount: Administrators members unreadable (%lu), setup account left enabled\n", Error);
        goto done;
    }
    for (i = 0; i < Entries; i++)
    {
        if (RtlEqualSid(Members[i].lgrmi0_sid, UserSid))
            break;
    }
    NetApiBufferFree(Members);
    Members = NULL;
    if (i == Entries)
    {
        DPRINT1("DisableSetupAccount: %S is not an administrator, setup account left enabled\n", pSetupData->UserName);
        Error = ERROR_NONE_MAPPED;
        goto done;
    }

    /* Check (c): the new user must be enabled. */
    Status = NetUserGetInfo(NULL, pSetupData->UserName, 1, (LPBYTE *)&Info);
    if (Status != NERR_Success || (Info->usri1_flags & UF_ACCOUNTDISABLE))
    {
        DPRINT1("DisableSetupAccount: %S is not an enabled user, setup account left enabled\n", pSetupData->UserName);
        Error = ERROR_NONE_MAPPED;
        goto done;
    }
    NetApiBufferFree(Info);
    Info = NULL;

    /* All checks hold: disable the setup account by its resolved name.
     * Level 1008 replaces the whole flags word, so OR the disable bit
     * into the account's current flags; a bare UF_ACCOUNTDISABLE would
     * also drop the account type and the password-expiry flags. */
    Status = NetUserGetInfo(NULL, SetupName, 1, (LPBYTE *)&Info);
    if (Status != NERR_Success)
    {
        Error = (DWORD)Status;
        DPRINT1("DisableSetupAccount: %S flags unreadable (%lu), left enabled\n", SetupName, Error);
        goto done;
    }
    Flags.usri1008_flags = Info->usri1_flags | UF_ACCOUNTDISABLE;
    NetApiBufferFree(Info);
    Info = NULL;
    Status = NetUserSetInfo(NULL, SetupName, 1008, (LPBYTE)&Flags, NULL);
    if (Status != NERR_Success)
    {
        Error = (DWORD)Status;
        DPRINT1("DisableSetupAccount: disabling %S failed (%lu), left enabled\n", SetupName, Error);
        goto done;
    }

    /* Clear autologon state that still points at the setup account. */
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
                      0, KEY_QUERY_VALUE | KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        DWORD cbDefaultName = sizeof(DefaultName);

        cchDomain = ARRAYSIZE(Domain);
        cbUserSid = sizeof(UserSidBuffer);
        if (RegQueryValueExW(hKey, L"DefaultUserName", NULL, &dwType,
                             (PBYTE)DefaultName, &cbDefaultName) == ERROR_SUCCESS &&
            dwType == REG_SZ &&
            LookupAccountNameW(NULL, DefaultName, (PSID)UserSidBuffer,
                               &cbUserSid, Domain, &cchDomain, &Use) &&
            RtlEqualSid((PSID)UserSidBuffer, SetupSid))
        {
            RegSetValueExW(hKey, L"AutoAdminLogon", 0, REG_SZ,
                           (PBYTE)L"0", 2 * sizeof(WCHAR));
            RegDeleteValueW(hKey, L"DefaultPassword");
        }
        RegCloseKey(hKey);
        hKey = NULL;
    }

    /* The marker goes last: only a fully retired account drops it. */
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0,
                        KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegDeleteValueW(hKey, L"SetupAccountRid");
        RegDeleteValueW(hKey, L"SetupAccountPrevDisabled");
        RegCloseKey(hKey);
        hKey = NULL;
    }

done:
    if (Members != NULL)
        NetApiBufferFree(Members);
    if (Info != NULL)
        NetApiBufferFree(Info);
    if (hKey != NULL)
        RegCloseKey(hKey);
    if (AccountDomain != NULL)
        LsaFreeMemory(AccountDomain);
    return Error;
}

/* An in-place upgrade keeps every migrated account, so it creates no new user
 * and the setup account is never retired through the first-boot wizard. Once
 * the upgrade has finished, undo what the setup session did to the built-in
 * administrator (RID 500) and drop the preinstall markers. SetupAccountPrevDisabled
 * records the state RID 500 had before the session enabled it; its absence means
 * the session left RID 500 alone (skip-on-upgrade, or an account that already had
 * a password), so there is nothing to undo. When it was disabled before, restore
 * that FIRST (keeping its password), and only then drop the markers, so a failed
 * restore leaves them to retry from. While the restore has not taken, SetupAccountRid
 * is kept too, so the automatic blank sign-in stays suppressed until RID 500 is actually
 * disabled; the installed-system boot is not MiniNT, so the CD setup autologon cannot
 * fire from it regardless. Returns TRUE once nothing is left owed, FALSE when the
 * re-disable did not take and a retry is needed. */
static BOOL
RetireUpgradeSetupAccount(VOID)
{
    LSA_OBJECT_ATTRIBUTES ObjectAttributes;
    LSA_HANDLE PolicyHandle = NULL;
    PPOLICY_ACCOUNT_DOMAIN_INFO AccountDomain = NULL;
    SAM_HANDLE ServerHandle = NULL, DomainHandle = NULL, UserHandle = NULL;
    PUSER_CONTROL_INFORMATION ControlInfo = NULL;
    DWORD PrevDisabled = 0, Size, dwType;
    HKEY hKey;
    BOOL RestoreDone = TRUE;
    NTSTATUS Status;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return FALSE;   /* fail-closed: the caller arms a retry */
    Size = sizeof(PrevDisabled);
    if (RegQueryValueExW(hKey, L"SetupAccountPrevDisabled", NULL, &dwType,
                         (PBYTE)&PrevDisabled, &Size) != ERROR_SUCCESS || dwType != REG_DWORD)
        PrevDisabled = 0;
    RegCloseKey(hKey);

    /* RID 500 was disabled before the setup session enabled it: restore that,
       keeping its password. With skip-on-upgrade this normally does not run,
       because the session never enables RID 500 on an upgrade. */
    if (PrevDisabled == 1)
    {
        RestoreDone = FALSE;
        memset(&ObjectAttributes, 0, sizeof(ObjectAttributes));
        if (NT_SUCCESS(LsaOpenPolicy(NULL, &ObjectAttributes,
                                     POLICY_VIEW_LOCAL_INFORMATION, &PolicyHandle)) &&
            NT_SUCCESS(LsaQueryInformationPolicy(PolicyHandle, PolicyAccountDomainInformation,
                                                 (PVOID *)&AccountDomain)) && AccountDomain != NULL &&
            NT_SUCCESS(SamConnect(NULL, &ServerHandle,
                                  SAM_SERVER_CONNECT | SAM_SERVER_LOOKUP_DOMAIN, NULL)) &&
            NT_SUCCESS(SamOpenDomain(ServerHandle, DOMAIN_LOOKUP,
                                     AccountDomain->DomainSid, &DomainHandle)) &&
            NT_SUCCESS(SamOpenUser(DomainHandle, USER_ALL_ACCESS,
                                   DOMAIN_USER_RID_ADMIN, &UserHandle)) &&
            NT_SUCCESS(SamQueryInformationUser(UserHandle, UserControlInformation,
                                               (PVOID *)&ControlInfo)) && ControlInfo != NULL)
        {
            ControlInfo->UserAccountControl |= USER_ACCOUNT_DISABLED;
            Status = SamSetInformationUser(UserHandle, UserControlInformation, ControlInfo);
            RestoreDone = NT_SUCCESS(Status);
            DPRINT1("RetireUpgradeSetupAccount: re-disable RID 500 returned 0x%08lx\n", Status);
        }
        else
        {
            DPRINT1("RetireUpgradeSetupAccount: could not open RID 500 to restore its disabled state\n");
        }

        if (ControlInfo != NULL)
            SamFreeMemory(ControlInfo);
        if (UserHandle != NULL)
            SamCloseHandle(UserHandle);
        if (DomainHandle != NULL)
            SamCloseHandle(DomainHandle);
        if (ServerHandle != NULL)
            SamCloseHandle(ServerHandle);
        if (AccountDomain != NULL)
            LsaFreeMemory(AccountDomain);
        if (PolicyHandle != NULL)
            LsaClose(PolicyHandle);
    }

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        /* While the re-disable has not taken, keep both SetupAccountPrevDisabled (so the
           next boot retries it) and SetupAccountRid: dropping SetupAccountRid while RID 500
           is still enabled would lift the automatic blank sign-in suppression. The installed-system
           boot is not MiniNT, so the CD setup autologon cannot fire from it regardless. */
        if (RestoreDone)
        {
            RegDeleteValueW(hKey, L"SetupAccountPrevDisabled");
            RegDeleteValueW(hKey, L"SetupAccountRid");
        }
        RegDeleteValueW(hKey, L"OrosiUpgradeSetupSession");
        RegCloseKey(hKey);
        DPRINT1("RetireUpgradeSetupAccount: RestoreDone=%d; SetupAccountRid %s\n",
                RestoreDone, RestoreDone ? "dropped" : "kept for retry");
    }

    return RestoreDone;
}

static VOID
InstallMissingDrivers(
    _In_ POOBE_PROGRESS Progress)
{
    WCHAR Path[MAX_PATH];
    WCHAR CommandLine[MAX_PATH + 16];
    STARTUPINFOW StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    DWORD ExitCode = WAIT_TIMEOUT;

    if (!GetSystemDirectoryW(Path, ARRAYSIZE(Path)) ||
        FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\lntdrv.exe")) ||
        GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES ||
        FAILED(StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" /installall", Path)))
    {
        return;
    }

    SetResText(Progress->hwndActivity, IDS_OOBE_INSTALL_DRIVERS);
    SetWindowTextW(Progress->hwndItem, L"");
    WaitForInternet();
    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (!CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        DPRINT1("Could not start %S, error %lu\n", Path, GetLastError());
        return;
    }
    if (WaitForSingleObject(ProcessInfo.hProcess, OOBE_DRIVERS_TIMEOUT) == WAIT_OBJECT_0)
        GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode);
    DPRINT1("Driver installation finished with %lu\n", ExitCode);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
}

typedef struct _FINISH_CONTEXT
{
    HWND hwndDlg;
    OOBE_PROGRESS Progress;
} FINISH_CONTEXT, *PFINISH_CONTEXT;

/* The target installer's post-check re-enables the built-in Administrator
 * when no other enabled administrator exists and records the reason under
 * SYSTEM\Setup; surface it once and drop the marker. */
static VOID
ReportBuiltinAdministratorFallback(
    _In_ HWND hwndOwner)
{
    HKEY hKey;
    DWORD Reason, cbReason = sizeof(Reason), dwType;
    WCHAR Text[1024];

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0,
                      KEY_QUERY_VALUE | KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
        return;

    if (RegQueryValueExW(hKey, L"BuiltinAdministratorEnabled", NULL, &dwType,
                         (PBYTE)&Reason, &cbReason) != ERROR_SUCCESS ||
        dwType != REG_DWORD)
    {
        RegCloseKey(hKey);
        return;
    }

    RegDeleteValueW(hKey, L"BuiltinAdministratorEnabled");
    RegCloseKey(hKey);

    LoadPrintfW(Text, ARRAYSIZE(Text), IDS_OOBE_ADMIN_FALLBACK, Reason);
    SetupMessage(hwndOwner, TD_WARNING_ICON, TDCBF_OK_BUTTON, IDOK, NULL, Text);
}

static DWORD
WINAPI
FinishThread(
    LPVOID Parameter)
{
    PFINISH_CONTEXT Context = (PFINISH_CONTEXT)Parameter;
    PSETUPDATA pSetupData = &SetupData;
    HRESULT hrCom;
    DWORD Error;
    ULONG Index;

    SetSetupLanguage(pSetupData->DefaultLanguage);
    if (ComponentsOnly)
    {
        pSetupData->bInstalled = TRUE;
        goto Components;
    }

    SetResText(Context->Progress.hwndActivity, IDS_OOBE_APPLY_REGION);
    ApplyRegion(pSetupData);

    SetResText(Context->Progress.hwndActivity, IDS_OOBE_APPLY_TIMEZONE);
    ApplyTimeZone(pSetupData);

    SetResText(Context->Progress.hwndActivity, IDS_OOBE_APPLY_NAME);
    Error = ApplyComputerName(pSetupData);
    if (Error != ERROR_SUCCESS)
        DPRINT1("Could not rename the computer to %S, error %lu\n", pSetupData->ComputerName, Error);

    SetResText(Context->Progress.hwndActivity, IDS_OOBE_APPLY_ACCOUNT);
    Error = CreateAccount(pSetupData);
    SecureZeroMemory(pSetupData->Password, sizeof(pSetupData->Password));
    pSetupData->bInstalled = (Error == NERR_Success);
    DPRINT1("Account %S created with result %lu\n", pSetupData->UserName, Error);
    if (Error != NERR_Success)
    {
        PostMessageW(Context->hwndDlg, PM_INSTALL_DONE, Error, 0);
        return Error;
    }
    if (FirstBootRun)
    {
        Error = DisableSetupAccount(pSetupData);
        DPRINT1("Setup account disabled with result %lu\n", Error);
        ReportBuiltinAdministratorFallback(GetParent(Context->hwndDlg));
    }

Components:
    PostMessageW(Context->hwndDlg, PM_APPLY_DONE, 0, 0);
    hrCom = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    for (Index = 0; Index < OobeAppCount; Index++)
    {
        if (OobeApps[Index].Selected)
            InstallOobeApp(&OobeApps[Index], &Context->Progress);
    }
    if (OobeInstallDrivers)
        InstallMissingDrivers(&Context->Progress);
    if (SUCCEEDED(hrCom))
        CoUninitialize();

    PostMessageW(Context->hwndDlg, PM_INSTALL_DONE, ERROR_SUCCESS, 0);
    return ERROR_SUCCESS;
}

static VOID
ReportFinish(
    _In_ HWND hwndDlg,
    _In_ DWORD AccountError)
{
    WCHAR Text[2048];
    WCHAR Line[512];
    ULONG Index;

    if (AccountError != NERR_Success)
    {
        LoadPrintfW(Text, ARRAYSIZE(Text), IDS_OOBE_ACCOUNT_FAILED, AccountError);
        SetupMessage(GetParent(hwndDlg), TD_ERROR_ICON, TDCBF_CLOSE_BUTTON, IDCLOSE, NULL, Text);
        return;
    }

    Text[0] = UNICODE_NULL;
    for (Index = 0; Index < OobeAppCount; Index++)
    {
        if (!OobeApps[Index].Selected || OobeApps[Index].Result == ERROR_SUCCESS)
            continue;
        {
            WCHAR Message[256], Code[16];
            OobeResultText(OobeApps[Index].Result, Message, ARRAYSIZE(Message), Code, ARRAYSIZE(Code));
            LoadPrintfW(Line, ARRAYSIZE(Line), IDS_OOBE_APP_FAILED, OobeApps[Index].Name, Message, Code);
        }
        StringCchCatW(Text, ARRAYSIZE(Text), Line);
        StringCchCatW(Text, ARRAYSIZE(Text), L"\n");
    }

    if (Text[0])
    {
        SetupMessage(GetParent(hwndDlg), TD_WARNING_ICON, TDCBF_OK_BUTTON, IDOK,
                     MAKEINTRESOURCEW(IDS_OOBE_APPS_FAILED), Text);
    }
}

static INT_PTR
CALLBACK
FinishPageProc(
    _In_ HWND hwndDlg,
    _In_ UINT uMsg,
    _In_ WPARAM wParam,
    _In_ LPARAM lParam)
{
    static FINISH_CONTEXT Context;
    HANDLE hThread;

    switch (uMsg)
    {
        case WM_INITDIALOG:
            SetDlgItemTextW(hwndDlg, IDC_ACTIVITY, L"");
            SetDlgItemTextW(hwndDlg, IDC_ITEM, L"");
            return FALSE;

        case SPN_SETACTIVE:
            SetupFrameShowButtons(hwndDlg, FALSE, FALSE, TRUE);
            Context.hwndDlg = hwndDlg;
            Context.Progress.hwndActivity = GetDlgItem(hwndDlg, IDC_ACTIVITY);
            Context.Progress.hwndItem = GetDlgItem(hwndDlg, IDC_ITEM);
            Context.Progress.hwndProgress = GetDlgItem(hwndDlg, IDC_PROCESSPROGRESS);
            hThread = CreateThread(NULL, 0, FinishThread, &Context, 0, NULL);
            if (hThread)
                CloseHandle(hThread);
            else
                PostMessageW(hwndDlg, PM_INSTALL_DONE, GetLastError(), 0);
            return TRUE;

        case SPN_WIZBACK:
        case SPN_WIZNEXT:
            SetWindowLongPtrW(hwndDlg, DWLP_MSGRESULT, -1);
            return TRUE;

        case PM_APPLY_DONE:
            return TRUE;

        case PM_INSTALL_DONE:
            ReportFinish(hwndDlg, (DWORD)wParam);
            EndDialog(GetParent(hwndDlg), IDOK);
            return TRUE;
    }

    return FALSE;
}

static BOOL
IsUnattendedFirstBoot(VOID)
{
    WCHAR Path[MAX_PATH];
    WCHAR Value[16];

    if (!GetWindowsDirectoryW(Path, ARRAYSIZE(Path)) ||
        FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\unattend.inf")))
    {
        return FALSE;
    }

    GetPrivateProfileStringW(L"Unattend", L"UnattendSetupEnabled", L"no", Value, ARRAYSIZE(Value), Path);
    return _wcsicmp(Value, L"yes") == 0;
}

static BOOL
HasAutomationPayload(VOID)
{
    WCHAR SystemDrive[MAX_PATH];
    WCHAR Path[] = L"?:\\launcher.cmd";
    DWORD Drives = GetLogicalDrives();
    WCHAR Letter;

    if (!GetWindowsDirectoryW(SystemDrive, ARRAYSIZE(SystemDrive)))
        SystemDrive[0] = UNICODE_NULL;

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        if (!(Drives & (1 << (Letter - L'A'))) || towupper(SystemDrive[0]) == Letter)
            continue;
        Path[0] = Letter;
        if (GetFileAttributesW(Path) != INVALID_FILE_ATTRIBUTES)
        {
            DPRINT1("First-boot setup skipped: %S starts an automated session\n", Path);
            return TRUE;
        }
    }
    return FALSE;
}

/* Volatile, so a postponed first-boot setup is offered again on the next boot only */
#define OOBE_POSTPONED_KEY L"SYSTEM\\Setup\\OobePostponed"

static BOOL
IsFirstBootPostponed(VOID)
{
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, OOBE_POSTPONED_KEY, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return FALSE;
    RegCloseKey(hKey);
    return TRUE;
}

static VOID
PostponeFirstBootSetup(VOID)
{
    HKEY hKey;
    LONG Error;

    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, OOBE_POSTPONED_KEY, 0, NULL, REG_OPTION_VOLATILE,
                            KEY_WRITE, NULL, &hKey, NULL);
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hKey);
    else
        DPRINT1("Cannot postpone the first-boot setup (error %ld)\n", Error);
}

static BOOL
EndFirstBootSetup(VOID)
{
    HKEY hKey;
    LONG Error;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
    {
        return FALSE;
    }

    Error = RegDeleteValueW(hKey, L"OOBE");
    RegCloseKey(hKey);
    return Error == ERROR_SUCCESS;
}

/* lntexpandstorage /n: 0 = room to grow, 2 = nothing to grow, else an error; the page shows the error instead of vanishing */
#define EXPAND_CHECK_NOTHING    2
static DWORD StorageCheckExit = EXPAND_CHECK_NOTHING;
static BOOL StorageCheckNotRun = FALSE; /* the tool could not start; StorageCheckExit then holds the Win32 error */

static DWORD
RunExpandStorage(
    _In_ PCWSTR Arguments,
    _Out_opt_ PBOOL NotRun)
{
    STARTUPINFOW StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    WCHAR Path[MAX_PATH];
    WCHAR CommandLine[MAX_PATH + 16];
    DWORD ExitCode;

    if (NotRun)
        *NotRun = TRUE;
    if (!GetSystemDirectoryW(Path, ARRAYSIZE(Path)) ||
        FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\lntexpandstorage.exe")) ||
        FAILED(StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" %s", Path, Arguments)))
    {
        return ERROR_BUFFER_OVERFLOW;
    }

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (!CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &StartupInfo, &ProcessInfo))
        return GetLastError();

    if (NotRun)
        *NotRun = FALSE;
    WaitForSingleObject(ProcessInfo.hProcess, INFINITE);
    if (!GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode))
        ExitCode = GetLastError();
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
    return ExitCode;
}

static VOID
ScheduleFirstBootSetup(VOID)
{
    WCHAR Path[MAX_PATH];
    DWORD Length;
    HKEY hKey;

    Length = GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    if (Length == 0 || Length >= ARRAYSIZE(Path))
        return;

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run",
                        0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) != ERROR_SUCCESS)
    {
        return;
    }

    SetStringValue(hKey, L"OOBE", Path);
    RegCloseKey(hKey);
}

/* A setup-account retirement that could not complete on first boot is retried on the
 * next boot. The owed retirement is recorded under SYSTEM\Setup: SetupAccountRetirePending
 * is 1 for a fresh install (DisableSetupAccount, vouched for by the just-created admin named
 * in SetupAccountRetireUser) or 2 for an upgrade (RetireUpgradeSetupAccount). Both markers
 * are non-volatile, so they survive the reboot the retry rides on. */
#define SETUP_ACCOUNT_RETIRE_KIND L"SetupAccountRetirePending"
#define SETUP_ACCOUNT_RETIRE_USER L"SetupAccountRetireUser"
#define SETUP_ACCOUNT_RETIRE_FRESH   1
#define SETUP_ACCOUNT_RETIRE_UPGRADE 2

static BOOL
IsSetupAccountRidPresent(VOID)
{
    DWORD Rid = 0, Size = sizeof(Rid);

    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", L"SetupAccountRid",
                        RRF_RT_REG_DWORD, NULL, &Rid, &Size) == ERROR_SUCCESS && Rid != 0;
}

/* TRUE only when this process runs as the LocalSystem account. The /retire pass does the
 * SAM work that needs a full token, so it must run from winlogon's SYSTEM context and do
 * nothing if a user happened to launch msoobe /retire. */
static BOOL
IsLocalSystem(VOID)
{
    HANDLE Token = NULL;
    BYTE Buffer[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)];
    PTOKEN_USER User = (PTOKEN_USER)Buffer;
    BYTE SystemSid[SECURITY_MAX_SID_SIZE];
    DWORD Size = sizeof(SystemSid), Returned = 0;
    BOOL Result = FALSE;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
        return FALSE;
    if (GetTokenInformation(Token, TokenUser, User, sizeof(Buffer), &Returned) &&
        CreateWellKnownSid(WinLocalSystemSid, NULL, SystemSid, &Size))
    {
        Result = EqualSid(User->User.Sid, SystemSid);
    }
    CloseHandle(Token);
    return Result;
}

static VOID
ArmSetupAccountRetireRetry(
    _In_ DWORD Kind,
    _In_opt_ PCWSTR UserName)
{
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegSetValueExW(hKey, SETUP_ACCOUNT_RETIRE_KIND, 0, REG_DWORD, (const BYTE *)&Kind, sizeof(Kind));
        if (Kind == SETUP_ACCOUNT_RETIRE_FRESH && UserName != NULL && UserName[0] != UNICODE_NULL)
            SetStringValue(hKey, SETUP_ACCOUNT_RETIRE_USER, UserName);
        RegCloseKey(hKey);
    }
    /* The marker is the only trigger: winlogon runs the retire-only msoobe as SYSTEM on
       the next normal boot while it is present. No Run value is armed here - the retry
       must run as SYSTEM, and a Run entry would both fail under LUA and clobber the
       /components Run\OOBE value. */
    DPRINT1("Setup account retirement deferred to next boot (kind %lu)\n", Kind);
}

static VOID
ClearSetupAccountRetireRetry(VOID)
{
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegDeleteValueW(hKey, SETUP_ACCOUNT_RETIRE_KIND);
        RegDeleteValueW(hKey, SETUP_ACCOUNT_RETIRE_USER);
        RegCloseKey(hKey);
    }
}

static DWORD
GetSetupAccountRetireRetry(
    _Out_writes_opt_(UserChars) PWSTR UserName,
    _In_ DWORD UserChars)
{
    DWORD Kind = 0, Size = sizeof(Kind), dwType;
    HKEY hKey;

    if (UserName != NULL && UserChars != 0)
        UserName[0] = UNICODE_NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return 0;
    if (RegQueryValueExW(hKey, SETUP_ACCOUNT_RETIRE_KIND, NULL, &dwType,
                         (PBYTE)&Kind, &Size) != ERROR_SUCCESS || dwType != REG_DWORD)
        Kind = 0;
    if (Kind == SETUP_ACCOUNT_RETIRE_FRESH && UserName != NULL && UserChars != 0)
    {
        DWORD cb = UserChars * sizeof(WCHAR);
        if (RegQueryValueExW(hKey, SETUP_ACCOUNT_RETIRE_USER, NULL, &dwType,
                             (PBYTE)UserName, &cb) != ERROR_SUCCESS || dwType != REG_SZ)
            UserName[0] = UNICODE_NULL;
    }
    RegCloseKey(hKey);
    return Kind;
}

/* The retire-only pass. winlogon runs this (via msoobe /retire) from its SYSTEM context
 * before logon whenever the marker is present, so the SAM work has a full token even
 * under EnableLUA. On success it drops the markers; otherwise it leaves them, and winlogon
 * runs it again on the next boot. The setup account cannot sign in silently in between -
 * the installed-system boot is not MiniNT, so the CD setup autologon never fires, and the
 * automatic blank sign-in stays suppressed while SetupAccountRid is present (a password typed
 * at the console is not blocked by it). Runs only as LocalSystem
 * (the caller enforces this); a user-launched /retire does nothing. */
static VOID
TrySetupAccountRetire(VOID)
{
    WCHAR User[UNLEN + 1];
    DWORD Kind;
    BOOL Done;

    Kind = GetSetupAccountRetireRetry(User, ARRAYSIZE(User));
    if (Kind == 0)
    {
        ClearSetupAccountRetireRetry();
        return;
    }

    if (Kind == SETUP_ACCOUNT_RETIRE_UPGRADE)
    {
        Done = RetireUpgradeSetupAccount();
    }
    else
    {
        SETUPDATA RetryData;

        if (User[0] == UNICODE_NULL)
        {
            /* No recorded admin to vouch for lockout safety: do not risk disabling the
               only administrator; leave the marker so the next boot retries, rather than
               lock anyone out. */
            DPRINT1("Setup account retry (fresh) has no recorded user; marker kept\n");
            return;
        }
        ZeroMemory(&RetryData, sizeof(RetryData));
        StringCchCopyW(RetryData.UserName, ARRAYSIZE(RetryData.UserName), User);
        DisableSetupAccount(&RetryData);
        Done = !IsSetupAccountRidPresent();
    }

    if (Done)
    {
        ClearSetupAccountRetireRetry();
        DPRINT1("Setup account retirement retry succeeded (kind %lu)\n", Kind);
    }
    else
    {
        /* Leave the marker; winlogon runs this pass again as SYSTEM on the next boot. */
        DPRINT1("Setup account retirement still pending (kind %lu); marker kept\n", Kind);
    }
}

static BOOL
ExpandStorageAndRestart(
    _In_ HWND hwndDlg)
{
    WCHAR Text[512];
    HCURSOR hCursor;
    DWORD Error;

    if (SetupMessage(GetParent(hwndDlg), TD_INFORMATION_ICON, TDCBF_OK_BUTTON | TDCBF_CANCEL_BUTTON, IDOK,
                     MAKEINTRESOURCEW(IDS_OOBE_EXPAND_RESTART),
                     MAKEINTRESOURCEW(IDS_OOBE_EXPAND_RESTART_TEXT)) != IDOK)
    {
        return FALSE;
    }

    hCursor = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    Error = RunExpandStorage(L"/y", NULL);
    SetCursor(hCursor);
    DPRINT1("Storage expansion finished with exit code %lu\n", Error);
    if (Error != ERROR_SUCCESS)
    {
        LoadPrintfW(Text, ARRAYSIZE(Text), IDS_OOBE_EXPAND_FAILED, Error);
        SetupMessage(GetParent(hwndDlg), TD_ERROR_ICON, TDCBF_OK_BUTTON, IDOK, NULL, Text);
        return TRUE;
    }

    ScheduleFirstBootSetup();
    EnableTokenPrivilege(SE_SHUTDOWN_NAME);
    if (!ExitWindowsEx(EWX_REBOOT, SHTDN_REASON_MAJOR_OPERATINGSYSTEM | SHTDN_REASON_MINOR_RECONFIG |
                                   SHTDN_REASON_FLAG_PLANNED))
    {
        DPRINT1("Restart after the storage expansion failed, error %lu\n", GetLastError());
        EndFirstBootSetup();
        return TRUE;
    }

    EndDialog(GetParent(hwndDlg), IDCANCEL);
    return FALSE;
}

static INT_PTR
CALLBACK
StoragePageProc(
    _In_ HWND hwndDlg,
    _In_ UINT uMsg,
    _In_ WPARAM wParam,
    _In_ LPARAM lParam)
{
    WCHAR Text[256];
    ULONGLONG TotalMb, FreeMb;

    switch (uMsg)
    {
        case WM_INITDIALOG:
            if (StorageCheckExit != ERROR_SUCCESS)
            {
                /* The check failed: say so and leave the expansion for later */
                if (StorageCheckNotRun)
                    LoadPrintfW(Text, ARRAYSIZE(Text), IDS_OOBE_STORAGE_CHECK_NOTRUN, StorageCheckExit);
                else
                    LoadPrintfW(Text, ARRAYSIZE(Text), IDS_OOBE_STORAGE_CHECK_FAILED, StorageCheckExit);
                SetDlgItemTextW(hwndDlg, IDC_STORAGEINFO, Text);
                EnableWindow(GetDlgItem(hwndDlg, IDC_EXPANDNOW), FALSE);
                CheckRadioButton(hwndDlg, IDC_EXPANDNOW, IDC_EXPANDLATER, IDC_EXPANDLATER);
                return FALSE;
            }
            if (GetSystemDriveSpace(&TotalMb, &FreeMb))
            {
                LoadPrintfW(Text, ARRAYSIZE(Text), IDS_OOBE_STORAGE_INFO, TotalMb, FreeMb);
                SetDlgItemTextW(hwndDlg, IDC_STORAGEINFO, Text);
            }
            CheckRadioButton(hwndDlg, IDC_EXPANDNOW, IDC_EXPANDLATER, IDC_EXPANDNOW);
            return FALSE;

        case SPN_SETACTIVE:
            SetFocus(GetDlgItem(hwndDlg, StorageCheckExit == ERROR_SUCCESS ? IDC_EXPANDNOW : IDC_EXPANDLATER));
            return TRUE;

        case SPN_WIZNEXT:
            SetWindowLongPtrW(hwndDlg, DWLP_MSGRESULT,
                              (IsDlgButtonChecked(hwndDlg, IDC_EXPANDNOW) == BST_CHECKED &&
                               !ExpandStorageAndRestart(hwndDlg)) ? -1 : 0);
            return TRUE;
    }

    return FALSE;
}

/* A system started from a stick restarts without the shutdown UI, whose files are on the stick */
static VOID
RestartAfterStickUpgrade(VOID)
{
    WCHAR Volume[MAX_PATH];
    HANDLE hFind, hVolume;
    BOOLEAN WasEnabled;
    NTSTATUS Status;
    SIZE_T Length;

    /* The upgraded disk is written out first; a volume that is gone (the stick) is skipped */
    hFind = FindFirstVolumeW(Volume, ARRAYSIZE(Volume));
    if (hFind != INVALID_HANDLE_VALUE)
    {
        do
        {
            Length = wcslen(Volume);
            if (Length == 0 || Volume[Length - 1] != L'\\')
                continue;
            Volume[Length - 1] = UNICODE_NULL;
            hVolume = CreateFileW(Volume, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  NULL, OPEN_EXISTING, 0, NULL);
            if (hVolume != INVALID_HANDLE_VALUE)
            {
                if (!FlushFileBuffers(hVolume))
                    DPRINT1("Flushing %S failed, error %lu\n", Volume, GetLastError());
                CloseHandle(hVolume);
            }
        } while (FindNextVolumeW(hFind, Volume, ARRAYSIZE(Volume)));
        FindVolumeClose(hFind);
    }

    Status = RtlAdjustPrivilege(SE_SHUTDOWN_PRIVILEGE, TRUE, FALSE, &WasEnabled);
    if (NT_SUCCESS(Status))
        Status = NtShutdownSystem(ShutdownReboot);
    DPRINT1("Restart after the upgrade returned 0x%08lx, using ExitWindowsEx\n", Status);
    EnableTokenPrivilege(SE_SHUTDOWN_NAME);
    ExitWindowsEx(EWX_REBOOT, SHTDN_REASON_MAJOR_OPERATINGSYSTEM | SHTDN_REASON_MINOR_INSTALLATION |
                              SHTDN_REASON_FLAG_PLANNED);
}

static BOOL
UpgradeInstalledCopy(
    _Out_ PBOOL RestartNow,
    _Out_ PBOOL Upgraded)
{
    WCHAR SystemDrive[MAX_PATH];
    WCHAR Architecture[32];
    WCHAR Path[MAX_PATH];
    WCHAR CommandLine[MAX_PATH + 16];
    STARTUPINFOW StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    DWORD ExitCode = ERROR_GEN_FAILURE;

    *RestartNow = FALSE;
    *Upgraded = FALSE;
    if (!GetEnvironmentVariableW(L"SystemDrive", SystemDrive, ARRAYSIZE(SystemDrive)) ||
        !GetEnvironmentVariableW(L"PROCESSOR_ARCHITECTURE", Architecture, ARRAYSIZE(Architecture)) ||
        FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s\\%s\\system32\\oobe\\oros.exe", SystemDrive,
                                _wcsicmp(Architecture, L"x86") == 0 ? L"I386" : Architecture)) ||
        GetFileAttributesW(Path) == INVALID_FILE_ATTRIBUTES ||
        FAILED(StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" /upgrade", Path)))
    {
        return FALSE;
    }

    ScheduleFirstBootSetup();
    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        WaitForSingleObject(ProcessInfo.hProcess, INFINITE);
        if (!GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode))
            ExitCode = GetLastError();
        CloseHandle(ProcessInfo.hThread);
        CloseHandle(ProcessInfo.hProcess);
    }
    else
    {
        ExitCode = GetLastError();
    }

    DPRINT1("Upgrade of the installed copy finished with %lu\n", ExitCode);
    if (ExitCode == ERROR_SUCCESS_REBOOT_REQUIRED || ExitCode == ERROR_SUCCESS)
    {
        *RestartNow = (ExitCode == ERROR_SUCCESS_REBOOT_REQUIRED);
        *Upgraded = TRUE;
        return TRUE;
    }
    /* Setup stays scheduled: a stick that is started again offers the upgrade again */
    if (ExitCode == SETUP_EXIT_RESTART)
    {
        *RestartNow = TRUE;
        return TRUE;
    }

    EndFirstBootSetup();
    return FALSE;
}

static VOID
InstallUnattendedComponents(VOID)
{
    OOBE_PROGRESS Progress = { NULL, NULL, NULL };
    POOBE_APP Apps;
    ULONG Count, Index;
    HRESULT hrCom;

    Count = LoadOobeApps(&Apps, FALSE);
    hrCom = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    for (Index = 0; Index < Count; Index++)
    {
        if (Apps[Index].Unattended)
            InstallOobeApp(&Apps[Index], &Progress);
    }
    if (SUCCEEDED(hrCom))
        CoUninitialize();
    if (Apps)
        HeapFree(ProcessHeap, 0, Apps);
}

static SERVICE_STATUS_HANDLE PackageServiceHandle;

static VOID
SetPackageServiceState(
    _In_ DWORD State)
{
    SERVICE_STATUS Status;

    ZeroMemory(&Status, sizeof(Status));
    Status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    Status.dwCurrentState = State;
    SetServiceStatus(PackageServiceHandle, &Status);
}

static DWORD
WINAPI
PackageServiceControl(
    _In_ DWORD Control,
    _In_ DWORD EventType,
    _In_ LPVOID EventData,
    _In_ LPVOID Context)
{
    return ERROR_CALL_NOT_IMPLEMENTED;
}

/* One pass over the image's package list as LocalSystem, then the service disables itself */
static VOID
WINAPI
PackageServiceMain(
    _In_ DWORD Argc,
    _In_ LPWSTR* Argv)
{
    HKEY hKey;
    DWORD Disabled = SERVICE_DISABLED;

    PackageServiceHandle = RegisterServiceCtrlHandlerExW(L"OrosiSetupPackages", PackageServiceControl, NULL);
    if (!PackageServiceHandle)
        return;
    SetPackageServiceState(SERVICE_RUNNING);
    RunSetupPackages();
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\OrosiSetupPackages",
                      0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegSetValueExW(hKey, L"Start", 0, REG_DWORD, (PBYTE)&Disabled, sizeof(Disabled));
        RegCloseKey(hKey);
    }
    SetPackageServiceState(SERVICE_STOPPED);
}

int WINAPI
wWinMain(
    HINSTANCE hInst,
    HINSTANCE hPrevInstance,
    LPWSTR lpszCmdLine,
    int nCmdShow)
{
    INITCOMMONCONTROLSEX iccx;
    HRESULT hrCom;
    ULONG FirstPage;
    HANDLE hInstanceMutex;
    BOOL RestartNow = FALSE;
    BOOL Upgraded;

    ProcessHeap = GetProcessHeap();
    SetupData.hInstance = hInst;

    /* The first boot of an installed system starts this as a LocalSystem service */
    if (wcsstr(lpszCmdLine, L"/service") != NULL)
    {
        SERVICE_TABLE_ENTRYW Table[] =
        {
            { (LPWSTR)L"OrosiSetupPackages", PackageServiceMain },
            { NULL, NULL }
        };

        return StartServiceCtrlDispatcherW(Table) ? ERROR_SUCCESS : (int)GetLastError();
    }

    /* The packages named when the image was built, run by system setup of a preinstalled image */
    if (wcsstr(lpszCmdLine, L"/packages") != NULL)
    {
        RunSetupPackages();
        return ERROR_SUCCESS;
    }

    /* winlogon launches "/retire" from its SYSTEM context before logon to finish a
     * setup-account retirement that could not complete earlier. Do only that and leave,
     * with no mutex, no wizard, no COM and no Run\OOBE handling. Refuse to do anything
     * unless this process really is LocalSystem, so a user-launched /retire is a no-op. */
    if (wcsstr(lpszCmdLine, L"/retire") != NULL)
    {
        if (IsLocalSystem())
            TrySetupAccountRetire();
        else
            DPRINT1("msoobe /retire ignored: not running as LocalSystem\n");
        return OOBE_SKIPPED;
    }

    ComponentsOnly = (wcsstr(lpszCmdLine, L"/components") != NULL);

    /* One first-boot wizard per session, whoever starts it */
    if (!ComponentsOnly)
    {
        hInstanceMutex = CreateMutexW(NULL, TRUE, L"Local\\OrosiFirstBootSetup");
        if (hInstanceMutex && GetLastError() == ERROR_ALREADY_EXISTS)
        {
            DPRINT1("First-boot setup already running\n");
            return OOBE_SKIPPED;
        }
    }

    /* A postponed launch must not touch the Run value, it brings the wizard back next boot */
    if (!ComponentsOnly && IsFirstBootPostponed())
    {
        DPRINT1("First-boot setup was postponed for this boot\n");
        return OOBE_SKIPPED;
    }
    FirstBootRun = EndFirstBootSetup();

    if (!ComponentsOnly)
        DPRINT1("Disk signature check finished with exit code %lu\n", RunExpandStorage(L"/u", NULL));
    /* An automated session's tests own BITS and the network, so no component is downloaded under them */
    if (!ComponentsOnly && HasAutomationPayload())
        return OOBE_SKIPPED;
    if (!ComponentsOnly && IsUnattendedFirstBoot())
    {
        InstallUnattendedComponents();
        return OOBE_SKIPPED;
    }

    iccx.dwSize = sizeof(iccx);
    iccx.dwICC = ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&iccx);
    hrCom = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    StringCchPrintfW(SetupData.DefaultLanguage, ARRAYSIZE(SetupData.DefaultLanguage), L"%08lX", GetUserDefaultLCID());
    SetSetupLanguage(SetupData.DefaultLanguage);
    if (!GetKeyboardLayoutNameW(SetupData.DefaultKBLayout))
        StringCchCopyW(SetupData.DefaultKBLayout, ARRAYSIZE(SetupData.DefaultKBLayout), L"00000409");
    GenerateComputerName(SetupData.ComputerName);
    SetupData.TimeZoneIndex = (ULONG)-1;
    GetTimeZoneListIndex(&SetupData.TimeZoneIndex);
    SetupData.AutoDaylight = TRUE;
    OobeAppCount = LoadOobeApps(&OobeApps, ComponentsOnly);
    DPRINT1("First-boot setup lists %lu components\n", OobeAppCount);

    if (!ComponentsOnly && UpgradeInstalledCopy(&RestartNow, &Upgraded))
    {
        if (Upgraded && FirstBootRun && !RetireUpgradeSetupAccount())
            ArmSetupAccountRetireRetry(SETUP_ACCOUNT_RETIRE_UPGRADE, NULL);
        if (SUCCEEDED(hrCom))
            CoUninitialize();
        if (RestartNow)
            RestartAfterStickUpgrade();
        return OOBE_SKIPPED;
    }

    if (!ComponentsOnly)
    {
        StorageCheckExit = RunExpandStorage(L"/n", &StorageCheckNotRun);
        FirstPage = (!StorageCheckNotRun && StorageCheckExit == EXPAND_CHECK_NOTHING) ? 1 : 0;
        DPRINT1("Storage expansion %s (lntexpandstorage /n: 0x%lx)\n", FirstPage == 0 ? "offered" : "not offered", StorageCheckExit);
        RunSetupFrame(&SetupData, &OobePages[FirstPage], ARRAYSIZE(OobePages) - FirstPage);
    }
    else if (OobeAppCount != 0)
        RunSetupFrame(&SetupData, ComponentPages, ARRAYSIZE(ComponentPages));

    if (SUCCEEDED(hrCom))
        CoUninitialize();
    if (ComponentsOnly)
        return ERROR_SUCCESS;
    if (!SetupData.bInstalled)
    {
        PostponeFirstBootSetup();
        if (FirstBootRun)
            ScheduleFirstBootSetup();
    }
    else if (FirstBootRun && IsSetupAccountRidPresent())
    {
        /* The account was created but DisableSetupAccount could not retire the setup
         * account this boot; retry on the next boot instead of leaving it armed. */
        ArmSetupAccountRetireRetry(SETUP_ACCOUNT_RETIRE_FRESH, SetupData.UserName);
    }
    return SetupData.bInstalled ? ERROR_SUCCESS : OOBE_SKIPPED;
}
