/*
 * PROJECT:     Orosi AutoPlay
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Ask what to do with a drive that just arrived, or do what the user chose
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <stdarg.h>
#include <stdlib.h>
#include <wchar.h>
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <winreg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <winioctl.h>
#include <ntddcdrm.h>
#include <strsafe.h>

#include "resource.h"

/* The values the AutoPlay Control Panel item writes, with the Windows names */
#define AUTOPLAY_KEY        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers"
#define CHOSEN_KEY          AUTOPLAY_KEY L"\\UserChosenExecuteHandlers"
#define HANDLERS_KEY        AUTOPLAY_KEY L"\\Handlers"
#define EVENT_STORAGE       L"StorageOnArrival"
#define HANDLER_PROMPT      L"MSPromptEachTime"
#define HANDLER_OPENFOLDER  L"MSOpenFolder"
#define HANDLER_NOACTION    L"MSTakeNoAction"

/* What a drive holds decides which of the user's choices applies, most specific first */
#define MAX_EVENTS          3
#define MEDIA_PICTURES      0x1
#define MEDIA_VIDEOS        0x2
#define MEDIA_MUSIC         0x4
#define SCAN_DEPTH          4
#define SCAN_BUDGET         2000

static HINSTANCE g_hInstance;

typedef struct _ARRIVAL
{
    WCHAR szRoot[4];        /* "X:\" */
    PCWSTR pszChoice;       /* what the user picked in the dialog */
} ARRIVAL;

typedef struct _SCAN
{
    DWORD dwMedia;          /* MEDIA_* kinds found so far */
    UINT cBudget;           /* entries still allowed, so a big drive never holds AutoPlay up */
} SCAN;

static BOOL
AutoPlayDisabled(PCWSTR pszRoot)
{
    DWORD dwDisabled = 0, dwType, cb = sizeof(dwDisabled);
    UINT uType = GetDriveTypeW(pszRoot);
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, AUTOPLAY_KEY, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS)
    {
        if (RegQueryValueExW(hKey, L"DisableAutoplay", NULL, &dwType, (LPBYTE)&dwDisabled, &cb) != ERROR_SUCCESS ||
            dwType != REG_DWORD)
        {
            dwDisabled = 0;
        }
        RegCloseKey(hKey);
        if (dwDisabled)
            return TRUE;
    }
    /* The NoDriveTypeAutoRun policy turns it off per drive type */
    return uType < 32 && (SHRestricted(REST_NODRIVETYPEAUTORUN) & (1u << uType)) != 0;
}

/* ---- What is on the drive ---------------------------------------------- */

static BOOL
HasFolder(PCWSTR pszRoot, PCWSTR pszName)
{
    WCHAR szPath[MAX_PATH];
    DWORD dwAttr;

    if (FAILED(StringCchPrintfW(szPath, _countof(szPath), L"%s%s", pszRoot, pszName)))
        return FALSE;
    dwAttr = GetFileAttributesW(szPath);
    return dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_DIRECTORY);
}

static VOID
ScanFolder(PCWSTR pszFolder, UINT uDepth, SCAN *pScan)
{
    WCHAR szPattern[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE hFind;

    if (FAILED(StringCchPrintfW(szPattern, _countof(szPattern), L"%s*", pszFolder)))
        return;
    hFind = FindFirstFileExW(szPattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    if (hFind == INVALID_HANDLE_VALUE)
        return;

    do
    {
        /* Two kinds already make it mixed content: nothing more to learn */
        if (pScan->cBudget == 0 || (pScan->dwMedia & (pScan->dwMedia - 1)))
            break;
        pScan->cBudget--;

        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            WCHAR szSub[MAX_PATH];

            if (uDepth == 0 || !wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
                continue;
            if (SUCCEEDED(StringCchPrintfW(szSub, _countof(szSub), L"%s%s\\", pszFolder, fd.cFileName)))
                ScanFolder(szSub, uDepth - 1, pScan);
        }
        else
        {
            PCWSTR pszExt = PathFindExtensionW(fd.cFileName);
            PERCEIVED Perceived = PERCEIVED_TYPE_UNSPECIFIED;
            INT iFlag = 0;

            if (!pszExt[0])
                continue;
            /* The perceived type comes from the file type registry, as in Explorer */
            AssocGetPerceivedType(pszExt, &Perceived, &iFlag, NULL);
            if (Perceived == PERCEIVED_TYPE_IMAGE)
                pScan->dwMedia |= MEDIA_PICTURES;
            else if (Perceived == PERCEIVED_TYPE_VIDEO)
                pScan->dwMedia |= MEDIA_VIDEOS;
            else if (Perceived == PERCEIVED_TYPE_AUDIO)
                pScan->dwMedia |= MEDIA_MUSIC;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

/* Pictures, videos or music alone have their own choice; more than one kind is mixed */
static PCWSTR
ContentEvent(PCWSTR pszRoot)
{
    SCAN Scan = { 0, SCAN_BUDGET };

    ScanFolder(pszRoot, SCAN_DEPTH, &Scan);
    switch (Scan.dwMedia)
    {
        case 0:
            return NULL;
        case MEDIA_PICTURES:
            return L"ShowPicturesOnArrival";
        case MEDIA_VIDEOS:
            return L"PlayVideoFilesOnArrival";
        case MEDIA_MUSIC:
            return L"PlayMusicFilesOnArrival";
        default:
            return L"MixedContentOnArrival";
    }
}

/* An audio CD has audio tracks in its table of contents; with a data track as well it is an enhanced CD */
static PCWSTR
AudioCdEvent(PCWSTR pszRoot)
{
    WCHAR szDevice[8];
    CDROM_TOC Toc;
    DWORD cbReturned = 0, cTracks, i;
    BOOL bAudio = FALSE, bData = FALSE;
    HANDLE hDevice;

    if (FAILED(StringCchPrintfW(szDevice, _countof(szDevice), L"\\\\.\\%c:", pszRoot[0])))
        return NULL;
    hDevice = CreateFileW(szDevice, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hDevice == INVALID_HANDLE_VALUE)
        return NULL;

    ZeroMemory(&Toc, sizeof(Toc));
    if (DeviceIoControl(hDevice, IOCTL_CDROM_READ_TOC, NULL, 0, &Toc, sizeof(Toc), &cbReturned, NULL) &&
        cbReturned > FIELD_OFFSET(CDROM_TOC, TrackData) && Toc.LastTrack >= Toc.FirstTrack)
    {
        /* Only the entries the drive returned, never past the lead-out slot */
        cTracks = min((DWORD)(Toc.LastTrack - Toc.FirstTrack + 1),
                      (DWORD)((cbReturned - FIELD_OFFSET(CDROM_TOC, TrackData)) / sizeof(TRACK_DATA)));
        cTracks = min(cTracks, (DWORD)(MAXIMUM_NUMBER_TRACKS - 1));
        for (i = 0; i < cTracks; i++)
        {
            /* Control bit 2 marks a data track */
            if (Toc.TrackData[i].Control & 0x4)
                bData = TRUE;
            else
                bAudio = TRUE;
        }
    }
    CloseHandle(hDevice);

    if (!bAudio)
        return NULL;
    return bData ? L"PlayEnhancedCDOnArrival" : L"PlayCDAudioOnArrival";
}

/* The events whose choice applies to this drive, most specific first; returns how many */
static UINT
GetEvents(PCWSTR pszRoot, UINT uType, PCWSTR apszEvents[MAX_EVENTS])
{
    PCWSTR pszEvent = NULL;
    UINT cEvents = 0;

    if (uType == DRIVE_CDROM)
    {
        /* A movie or audio disc has its own choice and never falls back to the drive one;
           audio tracks come first, as an enhanced CD also carries files */
        pszEvent = AudioCdEvent(pszRoot);
        if (!pszEvent)
        {
            if (HasFolder(pszRoot, L"VIDEO_TS"))
                pszEvent = L"PlayDVDMovieOnArrival";
            else if (HasFolder(pszRoot, L"BDMV"))
                pszEvent = L"PlayBluRayOnArrival";
            else if (HasFolder(pszRoot, L"AUDIO_TS"))
                pszEvent = L"PlayDVDAudioOnArrival";
            else if (HasFolder(pszRoot, L"MPEGAV"))
                pszEvent = L"PlayVideoCDMovieOnArrival";
            else if (HasFolder(pszRoot, L"MPEG2"))
                pszEvent = L"PlaySuperVideoCDMovieOnArrival";
        }
        if (pszEvent)
        {
            apszEvents[cEvents++] = pszEvent;
            return cEvents;
        }
    }

    if (HasFolder(pszRoot, L"DCIM"))
    {
        /* Camera pictures, on a card or a picture CD: the memory card choice */
        apszEvents[cEvents++] = L"CameraAlternate\\ShowPicturesOnArrival";
    }

    pszEvent = ContentEvent(pszRoot);
    if (pszEvent)
        apszEvents[cEvents++] = pszEvent;
    apszEvents[cEvents++] = EVENT_STORAGE;
    return cEvents;
}

/* ---- The user's choices ------------------------------------------------ */

static BOOL
ReadHandlerValue(PCWSTR pszHandler, PCWSTR pszValue, PWSTR pszText, DWORD cchText)
{
    WCHAR szKey[256];
    DWORD cb = (cchText - 1) * sizeof(WCHAR), dwType = 0;
    BOOL bOk = FALSE;
    HKEY hKey;

    if (FAILED(StringCchPrintfW(szKey, _countof(szKey), L"%s\\%s", HANDLERS_KEY, pszHandler)))
        return FALSE;
    /* Only handlers an administrator registered run; nothing the user or the medium wrote */
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, szKey, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return FALSE;
    ZeroMemory(pszText, cchText * sizeof(WCHAR));
    if (RegQueryValueExW(hKey, pszValue, NULL, &dwType, (LPBYTE)pszText, &cb) == ERROR_SUCCESS &&
        dwType == REG_SZ)
    {
        pszText[cb / sizeof(WCHAR)] = UNICODE_NULL;
        bOk = pszText[0] != UNICODE_NULL;
    }
    RegCloseKey(hKey);
    return bOk;
}

/* A registered handler that opens the drive through a program's verb */
static BOOL
RunHandler(PCWSTR pszHandler, PCWSTR pszRoot, BOOL bTestOnly)
{
    WCHAR szProgID[128], szVerb[64];
    SHELLEXECUTEINFOW sei;

    if (!ReadHandlerValue(pszHandler, L"InvokeProgID", szProgID, _countof(szProgID)) ||
        !ReadHandlerValue(pszHandler, L"InvokeVerb", szVerb, _countof(szVerb)))
    {
        return FALSE;
    }
    if (bTestOnly)
        return TRUE;

    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_CLASSNAME | SEE_MASK_FLAG_NO_UI;
    sei.lpClass = szProgID;
    sei.lpVerb = szVerb;
    sei.lpFile = pszRoot;
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei);
}

/* The saved choice for one event; FALSE when the user never chose */
static BOOL
ReadChoice(PCWSTR pszEvent, PWSTR pszChoice, DWORD cchChoice)
{
    DWORD cb = (cchChoice - 1) * sizeof(WCHAR), dwType = 0;
    LONG lResult = ERROR_FILE_NOT_FOUND;
    HKEY hKey;

    ZeroMemory(pszChoice, cchChoice * sizeof(WCHAR));
    if (RegOpenKeyExW(HKEY_CURRENT_USER, CHOSEN_KEY, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS)
    {
        lResult = RegQueryValueExW(hKey, pszEvent, NULL, &dwType, (LPBYTE)pszChoice, &cb);
        RegCloseKey(hKey);
    }
    if (lResult != ERROR_SUCCESS || dwType != REG_SZ || !pszChoice[0])
        return FALSE;

    pszChoice[cb / sizeof(WCHAR)] = UNICODE_NULL;
    if (wcscmp(pszChoice, HANDLER_OPENFOLDER) != 0 && wcscmp(pszChoice, HANDLER_NOACTION) != 0 &&
        !RunHandler(pszChoice, NULL, TRUE))
    {
        /* A handler we do not know (or no longer registered) is asked about */
        StringCchCopyW(pszChoice, cchChoice, HANDLER_PROMPT);
    }
    return TRUE;
}

static VOID
SaveChoice(PCWSTR pszEvent, PCWSTR pszChoice)
{
    HKEY hKey;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, CHOSEN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS)
    {
        RegSetValueExW(hKey, pszEvent, 0, REG_SZ, (const BYTE *)pszChoice,
                       (DWORD)(wcslen(pszChoice) + 1) * sizeof(WCHAR));
        RegCloseKey(hKey);
    }
}

/* Only the built-in actions and registered handlers run: nothing from the medium itself (autorun.inf) ever does */
static VOID
RunChoice(PCWSTR pszChoice, PCWSTR pszRoot)
{
    if (!wcscmp(pszChoice, HANDLER_OPENFOLDER))
        ShellExecuteW(NULL, L"open", pszRoot, NULL, NULL, SW_SHOWNORMAL);
    else if (wcscmp(pszChoice, HANDLER_NOACTION) != 0 && wcscmp(pszChoice, HANDLER_PROMPT) != 0)
        RunHandler(pszChoice, pszRoot, FALSE);
}

static INT_PTR CALLBACK
AutoPlayDlgProc(HWND hDlg, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    ARRIVAL *pArrival = (ARRIVAL *)GetWindowLongPtrW(hDlg, DWLP_USER);

    switch (uMsg)
    {
        case WM_INITDIALOG:
        {
            WCHAR szLabel[MAX_PATH] = L"", szFormat[64], szTitle[MAX_PATH + 16];
            HICON hIcon = LoadIconW(g_hInstance, MAKEINTRESOURCEW(IDR_RES_1));

            pArrival = (ARRIVAL *)lParam;
            SetWindowLongPtrW(hDlg, DWLP_USER, (LONG_PTR)pArrival);
            SendMessageW(hDlg, WM_SETICON, ICON_BIG, (LPARAM)hIcon);
            SendMessageW(hDlg, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);

            /* "Label (X:)", or the drive alone when it has no label */
            GetVolumeInformationW(pArrival->szRoot, szLabel, _countof(szLabel), NULL, NULL, NULL, NULL, 0);
            if (szLabel[0])
            {
                LoadStringW(g_hInstance, IDS_DRIVE_LABEL, szFormat, _countof(szFormat));
                StringCchPrintfW(szTitle, _countof(szTitle), szFormat, szLabel, pArrival->szRoot[0]);
            }
            else
            {
                LoadStringW(g_hInstance, IDS_DRIVE_NOLABEL, szFormat, _countof(szFormat));
                StringCchPrintfW(szTitle, _countof(szTitle), szFormat, pArrival->szRoot[0]);
            }
            SetDlgItemTextW(hDlg, IDC_DRIVE, szTitle);

            SetForegroundWindow(hDlg);
            return TRUE;
        }

        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
                case IDC_OPENFOLDER:
                case IDC_NOACTION:
                    pArrival->pszChoice = LOWORD(wParam) == IDC_OPENFOLDER ? HANDLER_OPENFOLDER : HANDLER_NOACTION;
                    EndDialog(hDlg, IsDlgButtonChecked(hDlg, IDC_ALWAYS) == BST_CHECKED ? IDYES : IDOK);
                    return TRUE;

                case IDCANCEL:
                    EndDialog(hDlg, IDCANCEL);
                    return TRUE;
            }
            break;
    }
    return FALSE;
}

/* rundll32 autoplay.dll,AutoPlayW X:\  - the desktop runs it when a removable drive arrives */
VOID WINAPI
AutoPlayW([[maybe_unused]] HWND hwnd, [[maybe_unused]] HINSTANCE hinst, LPWSTR pszCmdLine, [[maybe_unused]] int nCmdShow)
{
    ARRIVAL Arrival = { 0 };
    PCWSTR apszEvents[MAX_EVENTS], pszEvent;
    WCHAR szChoice[128];
    UINT uType, cEvents, i;
    INT_PTR iResult;

    if (!pszCmdLine)
        return;
    while (*pszCmdLine == L' ' || *pszCmdLine == L'"')
        pszCmdLine++;
    if (!((pszCmdLine[0] >= L'A' && pszCmdLine[0] <= L'Z') || (pszCmdLine[0] >= L'a' && pszCmdLine[0] <= L'z')) ||
        pszCmdLine[1] != L':')
    {
        return;
    }
    Arrival.szRoot[0] = (pszCmdLine[0] >= L'a') ? (WCHAR)(pszCmdLine[0] - L'a' + L'A') : pszCmdLine[0];
    Arrival.szRoot[1] = L':';
    Arrival.szRoot[2] = L'\\';
    Arrival.szRoot[3] = UNICODE_NULL;

    /* Removable drives and discs; fixed and network drives never play */
    uType = GetDriveTypeW(Arrival.szRoot);
    if (uType != DRIVE_REMOVABLE && uType != DRIVE_CDROM)
        return;
    /* A disc drive without a disc, or a reader without a card, has no volume to show;
       an audio CD has no file system but plays */
    if (!GetVolumeInformationW(Arrival.szRoot, NULL, 0, NULL, NULL, NULL, NULL, 0) &&
        (uType != DRIVE_CDROM || !AudioCdEvent(Arrival.szRoot)))
    {
        return;
    }
    if (AutoPlayDisabled(Arrival.szRoot))
        return;

    /* The first event the user chose for wins; with none, ask, and remember for the broadest one */
    cEvents = GetEvents(Arrival.szRoot, uType, apszEvents);
    pszEvent = apszEvents[cEvents - 1];
    StringCchCopyW(szChoice, _countof(szChoice), HANDLER_PROMPT);
    for (i = 0; i < cEvents; i++)
    {
        if (ReadChoice(apszEvents[i], szChoice, _countof(szChoice)))
        {
            pszEvent = apszEvents[i];
            break;
        }
    }

    if (wcscmp(szChoice, HANDLER_PROMPT) != 0)
    {
        RunChoice(szChoice, Arrival.szRoot);
        return;
    }

    iResult = DialogBoxParamW(g_hInstance, MAKEINTRESOURCEW(IDD_AUTOPLAY), NULL, AutoPlayDlgProc, (LPARAM)&Arrival);
    if ((iResult == IDOK || iResult == IDYES) && Arrival.pszChoice)
    {
        if (iResult == IDYES)
            SaveChoice(pszEvent, Arrival.pszChoice);
        RunChoice(Arrival.pszChoice, Arrival.szRoot);
    }
}

BOOL WINAPI
DllMain(HINSTANCE hinstDLL, DWORD dwReason, [[maybe_unused]] LPVOID lpvReserved)
{
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        g_hInstance = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}
