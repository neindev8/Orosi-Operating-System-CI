/*
 * Apply the local GPO User Registry.pol into a logged-on user's hive (GPO-2d).
 *
 * gpsvc applies Machine policy as LocalSystem, where HKEY_CURRENT_USER is
 * SYSTEM's own hive - so the User Registry.pol must be applied in the user's
 * context instead. winlogon calls ApplyLocalUserPolicy at logon with the user's
 * just-loaded profile root (PROFILEINFO.hProfile); that handle already IS the
 * user's hive, so no impersonation is needed. The PReg engine is the shared
 * clean-room library sdk/lib/preglib. Clean-room; see NODERIV in that library.
 */
#include "precomp.h"
#include "apply.hpp" /* PregApplyPolicy (sdk/lib/preglib) */

/* Read an entire file (cap 64 MB) into a process-heap buffer. S_OK with
 * *buf and *len on success; a missing or empty file is S_FALSE with *buf == NULL. */
static HRESULT ReadWholeFile(LPCWSTR path, BYTE **buf, SIZE_T *len)
{
    HANDLE h;
    LARGE_INTEGER size;
    BYTE *p;
    SIZE_T n, off;
    HRESULT hr = S_OK;

    *buf = NULL;
    *len = 0;

    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
    {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
            return S_FALSE;
        return HRESULT_FROM_WIN32(e);
    }

    if (!GetFileSizeEx(h, &size) || size.QuadPart > (64 * 1024 * 1024))
    {
        CloseHandle(h);
        return E_FAIL;
    }
    if (size.QuadPart == 0)
    {
        CloseHandle(h);
        return S_FALSE; /* empty file: nothing to apply */
    }

    n = (SIZE_T)size.QuadPart;
    p = (BYTE *)HeapAlloc(GetProcessHeap(), 0, n);
    if (!p)
    {
        CloseHandle(h);
        return E_OUTOFMEMORY;
    }

    off = 0;
    while (off < n)
    {
        DWORD got = 0;
        DWORD want = (n - off > 0x10000) ? 0x10000 : (DWORD)(n - off);
        if (!ReadFile(h, p + off, want, &got, NULL) || got == 0)
        {
            HeapFree(GetProcessHeap(), 0, p);
            CloseHandle(h);
            return E_FAIL;
        }
        off += got;
    }

    CloseHandle(h);
    *buf = p;
    *len = n;
    return hr;
}

/* Set a protected, inheritable DACL on Software\Policies under the user hive -
 * LocalSystem and Administrators full control, the user KEY_READ - so the
 * managed policy keys are read-only to the user, matching Windows. Without this
 * the keys inherit HKCU\Software's user-writable ACL and the policy would be
 * advisory only (GPO-2d review MUST). Best-effort: a failure leaves the
 * key as-is. PROTECTED stops the permissive parent ACL from being inherited. */
static void SecureUserPoliciesKey(HKEY hUserRoot, HANDLE hUserToken)
{
    SID_IDENTIFIER_AUTHORITY ntAuth = { SECURITY_NT_AUTHORITY };
    PSID systemSid = NULL, adminsSid = NULL;
    PTOKEN_USER tu = NULL;
    DWORD len = 0;
    HKEY hPol = NULL;
    PSECURITY_DESCRIPTOR pSD = NULL;
    PACL dacl;
    DWORD daclSize;

    if (hUserToken == NULL)
        return;

    if (!AllocateAndInitializeSid(&ntAuth, 1, SECURITY_LOCAL_SYSTEM_RID,
                                  0, 0, 0, 0, 0, 0, 0, &systemSid) ||
        !AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                  DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0,
                                  &adminsSid))
        goto done;

    GetTokenInformation(hUserToken, TokenUser, NULL, 0, &len);
    if (len == 0)
        goto done;
    tu = (PTOKEN_USER)LocalAlloc(LMEM_FIXED, len);
    if (tu == NULL || !GetTokenInformation(hUserToken, TokenUser, tu, len, &len))
        goto done;

    if (RegCreateKeyExW(hUserRoot, L"Software\\Policies", 0, NULL,
                        REG_OPTION_NON_VOLATILE,
                        WRITE_DAC | READ_CONTROL | KEY_READ, NULL,
                        &hPol, NULL) != ERROR_SUCCESS)
        goto done;

    daclSize = sizeof(ACL) +
               3 * FIELD_OFFSET(ACCESS_ALLOWED_ACE, SidStart) +
               GetLengthSid(systemSid) + GetLengthSid(adminsSid) +
               GetLengthSid(tu->User.Sid);

    pSD = (PSECURITY_DESCRIPTOR)LocalAlloc(LMEM_FIXED,
              (SIZE_T)daclSize + sizeof(SECURITY_DESCRIPTOR));
    if (pSD == NULL)
        goto done;
    if (!InitializeSecurityDescriptor(pSD, SECURITY_DESCRIPTOR_REVISION))
        goto done;

    dacl = (PACL)((ULONG_PTR)pSD + sizeof(SECURITY_DESCRIPTOR));
    if (!InitializeAcl(dacl, daclSize, ACL_REVISION) ||
        !AddAccessAllowedAceEx(dacl, ACL_REVISION, CONTAINER_INHERIT_ACE,
                               KEY_ALL_ACCESS, systemSid) ||
        !AddAccessAllowedAceEx(dacl, ACL_REVISION, CONTAINER_INHERIT_ACE,
                               KEY_ALL_ACCESS, adminsSid) ||
        !AddAccessAllowedAceEx(dacl, ACL_REVISION, CONTAINER_INHERIT_ACE,
                               KEY_READ, tu->User.Sid) ||
        !SetSecurityDescriptorDacl(pSD, TRUE, dacl, FALSE))
        goto done;

    RegSetKeySecurity(hPol,
                      DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                      pSD);

done:
    if (hPol != NULL)
        RegCloseKey(hPol);
    if (pSD != NULL)
        LocalFree((HLOCAL)pSD);
    if (tu != NULL)
        LocalFree((HLOCAL)tu);
    if (systemSid != NULL)
        FreeSid(systemSid);
    if (adminsSid != NULL)
        FreeSid(adminsSid);
}

/* Apply %SystemRoot%\System32\GroupPolicy\User\Registry.pol into hUserRoot (the
 * user's HKCU). Returns TRUE when applied or when there is no User policy file;
 * FALSE on a read/apply error. winlogon calls this at logon (and the refresh
 * watcher on gpupdate /target:user) with the user's loaded hive root
 * (PROFILEINFO.hProfile) and the user token; no impersonation is required. */
BOOL
WINAPI
ApplyLocalUserPolicy(IN HKEY hUserRoot, IN HANDLE hUserToken)
{
    WCHAR path[MAX_PATH];
    UINT n;
    BYTE *buf = NULL;
    SIZE_T len = 0;
    HRESULT hr;

    if (hUserRoot == NULL)
        return FALSE;

    n = GetSystemWindowsDirectoryW(path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return FALSE;
    if (FAILED(StringCchCatW(path, MAX_PATH,
                             L"\\System32\\GroupPolicy\\User\\Registry.pol")))
        return FALSE;

    hr = ReadWholeFile(path, &buf, &len);
    if (hr == S_FALSE)
        return TRUE; /* no user policy staged: nothing to do */
    if (FAILED(hr) || buf == NULL)
        return FALSE;

    /* Harden Software\Policies so the managed keys are read-only to the user
     * (GPO-2d review MUST), then apply. */
    SecureUserPoliciesKey(hUserRoot, hUserToken);

    hr = PregApplyPolicy(buf, len, hUserRoot);
    HeapFree(GetProcessHeap(), 0, buf);
    return SUCCEEDED(hr);
}

/* ---- User policy refresh watcher (gpupdate /target:user) -----------------
 *
 * gpupdate /target:user calls userenv RefreshPolicy(FALSE), which OpenEventW +
 * SetEvent the SESSION-LOCAL user refresh events below (no Global\ prefix: they
 * belong in the interactive user session, not session 0 - cf. GPO-2 review
 * SHOULD 3). winlogon starts this watcher at logon (as LocalSystem, in the user
 * session, holding the user hive root) and stops it at logoff; the thread
 * re-applies the User Registry.pol into that hive whenever it is signalled.
 */

/* These names must match userenv RefreshPolicy (gpolicy.c) exactly. */
static const WCHAR szUserRefreshEvent[]      = L"userenv: user policy refresh event";
static const WCHAR szUserForceRefreshEvent[] = L"userenv: user policy force refresh event";

static HKEY   g_hUserRoot  = NULL;
static HANDLE g_hUserToken = NULL;
static HANDLE g_hStopEvent = NULL;
static HANDLE g_hRefresh   = NULL;
static HANDLE g_hForce     = NULL;
static HANDLE g_hThread    = NULL;

static DWORD WINAPI UserPolicyRefreshProc([[maybe_unused]] LPVOID unused)
{
    HANDLE waits[3];

    waits[0] = g_hStopEvent;
    waits[1] = g_hRefresh;
    waits[2] = g_hForce;

    for (;;)
    {
        DWORD r = WaitForMultipleObjects(3, waits, FALSE, INFINITE);
        if (r == WAIT_OBJECT_0 + 1 || r == WAIT_OBJECT_0 + 2)
        {
            /* force and normal are identical for a local GPO; only a successful
               apply counts as applied for /wait and /sync observers */
            if (ApplyLocalUserPolicy(g_hUserRoot, g_hUserToken))
            {
                /* Signal the session-local applied event so gpupdate /wait
                   (and RegisterGPNotification clients) observe the completion;
                   create it first when nobody has yet. Mirrors the machine
                   side in gpsvc. */
                static const WCHAR szApplied[] = L"userenv: User Group Policy has been applied";
                HANDLE a = OpenEventW(EVENT_MODIFY_STATE, FALSE, szApplied);
                if (!a)
                    a = CreateEventW(NULL, FALSE, FALSE, szApplied);
                if (a)
                {
                    SetEvent(a);
                    CloseHandle(a);
                }
            }
        }
        else
            break; /* stop event, or a wait failure: exit */
    }
    return 0;
}

/* Build a SD granting LocalSystem full control and the token user
 * EVENT_MODIFY_STATE|SYNCHRONIZE, so a gpupdate /target:user running as that
 * user can signal the event and nobody else can (least privilege; cf. card
 * mr-gpo-2b-refresh-event-sd). Returns a LocalAlloc'd SD in *ppSD that holds its
 * own DACL (free the SD with LocalFree); FALSE on failure. */
static BOOL BuildUserRefreshSD(HANDLE hToken, PSECURITY_DESCRIPTOR *ppSD)
{
    SID_IDENTIFIER_AUTHORITY ntAuth = { SECURITY_NT_AUTHORITY };
    PSID systemSid = NULL;
    PTOKEN_USER tu = NULL;
    DWORD len = 0;
    PSECURITY_DESCRIPTOR pSD = NULL;
    PACL dacl;
    DWORD daclSize;
    BOOL ok = FALSE;

    *ppSD = NULL;

    if (!AllocateAndInitializeSid(&ntAuth, 1, SECURITY_LOCAL_SYSTEM_RID,
                                  0, 0, 0, 0, 0, 0, 0, &systemSid))
        return FALSE;

    GetTokenInformation(hToken, TokenUser, NULL, 0, &len);
    if (len == 0)
        goto done;
    tu = (PTOKEN_USER)LocalAlloc(LMEM_FIXED, len);
    if (tu == NULL || !GetTokenInformation(hToken, TokenUser, tu, len, &len))
        goto done;

    daclSize = sizeof(ACL) +
               2 * FIELD_OFFSET(ACCESS_ALLOWED_ACE, SidStart) +
               GetLengthSid(systemSid) + GetLengthSid(tu->User.Sid);

    pSD = (PSECURITY_DESCRIPTOR)LocalAlloc(LMEM_FIXED,
              (SIZE_T)daclSize + sizeof(SECURITY_DESCRIPTOR));
    if (pSD == NULL)
        goto done;
    if (!InitializeSecurityDescriptor(pSD, SECURITY_DESCRIPTOR_REVISION))
        goto done;

    dacl = (PACL)((ULONG_PTR)pSD + sizeof(SECURITY_DESCRIPTOR));
    if (!InitializeAcl(dacl, daclSize, ACL_REVISION) ||
        !AddAccessAllowedAce(dacl, ACL_REVISION, EVENT_ALL_ACCESS, systemSid) ||
        !AddAccessAllowedAce(dacl, ACL_REVISION,
                             EVENT_MODIFY_STATE | SYNCHRONIZE, tu->User.Sid) ||
        !SetSecurityDescriptorDacl(pSD, TRUE, dacl, FALSE))
        goto done;

    *ppSD = pSD;
    pSD = NULL;
    ok = TRUE;

done:
    if (pSD != NULL)
        LocalFree((HLOCAL)pSD);
    if (tu != NULL)
        LocalFree((HLOCAL)tu);
    if (systemSid != NULL)
        FreeSid(systemSid);
    return ok;
}

/* Stop and tear down the user policy refresh watcher. Idempotent: a no-op when
 * nothing is running. Called by winlogon at logoff, before UnloadUserProfile. */
VOID
WINAPI
StopLocalUserPolicyRefresh(VOID)
{
    if (g_hThread != NULL)
    {
        if (g_hStopEvent != NULL)
            SetEvent(g_hStopEvent);
        WaitForSingleObject(g_hThread, 10000);
        CloseHandle(g_hThread);
        g_hThread = NULL;
    }
    if (g_hStopEvent != NULL) { CloseHandle(g_hStopEvent); g_hStopEvent = NULL; }
    if (g_hRefresh != NULL)   { CloseHandle(g_hRefresh);   g_hRefresh = NULL; }
    if (g_hForce != NULL)     { CloseHandle(g_hForce);     g_hForce = NULL; }
    g_hUserRoot = NULL;
    g_hUserToken = NULL;
}

/* Start the user policy refresh watcher for a just-logged-on session. winlogon
 * calls this after ApplyLocalUserPolicy, as LocalSystem in the user session,
 * with the user hive root and the user token (for the event SD). Idempotent. */
VOID
WINAPI
StartLocalUserPolicyRefresh(IN HKEY hUserRoot, IN HANDLE hUserToken)
{
    SECURITY_ATTRIBUTES sa;
    PSECURITY_DESCRIPTOR pSD = NULL;
    BOOL existedR = FALSE, existedF = FALSE;

    if (hUserRoot == NULL || g_hThread != NULL)
        return; /* nothing to watch, or already running */

    g_hUserRoot = hUserRoot;
    g_hUserToken = hUserToken;

    g_hStopEvent = CreateEventW(NULL, TRUE, FALSE, NULL); /* manual-reset */
    if (g_hStopEvent == NULL)
        goto fail;

    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    sa.lpSecurityDescriptor = NULL;
    if (hUserToken != NULL && BuildUserRefreshSD(hUserToken, &pSD))
        sa.lpSecurityDescriptor = pSD;

    /* Auto-reset: one SetEvent wakes one re-apply. Session-local names.
     * Refuse a pre-existing event (ERROR_ALREADY_EXISTS): a squatter may have
     * created it first with a weaker SD (review SHOULD). */
    g_hRefresh = CreateEventW(&sa, FALSE, FALSE, szUserRefreshEvent);
    existedR = (g_hRefresh != NULL && GetLastError() == ERROR_ALREADY_EXISTS);
    g_hForce = CreateEventW(&sa, FALSE, FALSE, szUserForceRefreshEvent);
    existedF = (g_hForce != NULL && GetLastError() == ERROR_ALREADY_EXISTS);

    if (pSD != NULL)
        LocalFree((HLOCAL)pSD);

    if (g_hRefresh == NULL || g_hForce == NULL || existedR || existedF)
        goto fail;

    g_hThread = CreateThread(NULL, 0, UserPolicyRefreshProc, NULL, 0, NULL);
    if (g_hThread == NULL)
        goto fail;

    return;

fail:
    StopLocalUserPolicyRefresh();
}
