/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     wevtsvc stores hosted channels as .evtx (EVT-5)
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 *
 * Installs a disposable publisher and two Operational channels the way a manifest
 * install does (registry only). Checks that the channel log is a .evtx file the file
 * reader, EvtOpenLog/EvtGetLogInfo and the classic API all read; that a backup is
 * .evtx; that the log wraps inside MaxSize; that clearing empties it; and that a
 * channel's EVT-2 .evt file is migrated with its records.
 *
 * EVT5_PHASE=write registers the store channel, writes marked events and leaves it
 * installed; EVT5_PHASE=read (after a reboot) finds those events again and removes it.
 *
 * EVT-5b: the classic Application and System logs are winevt\Logs\<log>.evtx.
 * EVT5_PHASE=write also leaves a classic log on a config\*.Evt file; EVT5_PHASE=read checks
 * that the boot in between migrated it with every record, its DACL and its registry File.
 */

#include <apitest.h>
#include <windows.h>
#include <winevt.h>
#include <evntprov.h>
#include <stdio.h>
#include <sddl.h>
#include <aclapi.h>

#include "evtxcraft.h"

#define WINEVT          L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WINEVT"
#define PUBLISHER_NAME  L"Orosi-Test-WevtxStore"
#define PUBLISHER_GUID  L"{8c2d4e61-1a7f-4b3c-8d62-4e2f1f6e8b12}"
#define CHANNEL         PUBLISHER_NAME L"/Operational"
#define CHANNEL_FILE    PUBLISHER_NAME L"%4Operational"
#define MIG_CHANNEL     L"Orosi-Test-WevtxMigrated/Operational"
#define MIG_FILE        L"Orosi-Test-WevtxMigrated%4Operational"
#define VALUE_STORE     16
#define VALUE_MIG       17
#define STORE_MAXSIZE   (4096 + 2 * 65536)
#define MARK            L"evt5-persist-marker"

static const GUID PublisherGuid = { 0x8c2d4e61, 0x1a7f, 0x4b3c, { 0x8d, 0x62, 0x4e, 0x2f, 0x1f, 0x6e, 0x8b, 0x12 } };

static BOOL set_dword(HKEY key, const WCHAR *name, DWORD value)
{
    return !RegSetValueExW(key, name, 0, REG_DWORD, (BYTE *)&value, sizeof(value));
}

static BOOL set_string(HKEY key, const WCHAR *name, const WCHAR *value)
{
    return !RegSetValueExW(key, name, 0, REG_SZ, (BYTE *)value, (lstrlenW(value) + 1) * sizeof(WCHAR));
}

static BOOL register_channel(const WCHAR *name, DWORD max_size)
{
    WCHAR path[512];
    HKEY key;
    BOOL ret;

    _snwprintf(path, ARRAYSIZE(path), WINEVT L"\\Channels\\%s", name);
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL))
        return FALSE;
    ret = set_dword(key, L"Enabled", 1) && set_dword(key, L"Type", 1 /* Operational */) &&
          set_string(key, L"OwningPublisher", PUBLISHER_GUID) && set_dword(key, L"Isolation", 0) &&
          (!max_size || set_dword(key, L"MaxSize", max_size)) && set_dword(key, L"Retention", 0);
    RegCloseKey(key);
    return ret;
}

static BOOL add_reference(HKEY refs, DWORD index, const WCHAR *channel, DWORD value)
{
    WCHAR sub[16];
    HKEY key;
    BOOL ret;

    _snwprintf(sub, ARRAYSIZE(sub), L"%lu", index);
    if (RegCreateKeyExW(refs, sub, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL))
        return FALSE;
    ret = set_string(key, NULL, channel) && set_dword(key, L"Id", value) && set_dword(key, L"Flags", 0);
    RegCloseKey(key);
    return ret;
}

static BOOL register_publisher(BOOL with_mig)
{
    HKEY key, refs;
    BOOL ret;

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WINEVT L"\\Publishers\\" PUBLISHER_GUID, 0, NULL, 0,
                        KEY_ALL_ACCESS, NULL, &key, NULL))
        return FALSE;
    ret = set_string(key, NULL, PUBLISHER_NAME) &&
          !RegCreateKeyExW(key, L"ChannelReferences", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &refs, NULL);
    if (ret)
    {
        ret = add_reference(refs, 0, CHANNEL, VALUE_STORE) &&
              (!with_mig || add_reference(refs, 1, MIG_CHANNEL, VALUE_MIG)) &&
              set_dword(refs, L"Count", with_mig ? 2 : 1);
        RegCloseKey(refs);
    }
    RegCloseKey(key);
    return ret;
}

static void unregister_all(void)
{
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, WINEVT L"\\Publishers\\" PUBLISHER_GUID);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, WINEVT L"\\Publishers\\" PUBLISHER_GUID);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, WINEVT L"\\Channels\\" CHANNEL);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, WINEVT L"\\Channels\\" MIG_CHANNEL);
}

static void log_path(const WCHAR *file, const WCHAR *ext, WCHAR *out)
{
    WCHAR root[MAX_PATH];
    GetEnvironmentVariableW(L"SystemRoot", root, MAX_PATH);
    _snwprintf(out, MAX_PATH, L"%s\\System32\\winevt\\Logs\\%s%s", root, file, ext);
}

static void temp_path(const WCHAR *tag, WCHAR *out)
{
    WCHAR dir[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    _snwprintf(out, MAX_PATH, L"%sevt5-%s-%lu.evtx", dir, tag, GetCurrentProcessId());
    DeleteFileW(out);
}

static BOOL wait_hosted(const WCHAR *channel)
{
    EVT_HANDLE query = NULL;
    DWORD start;

    for (start = GetTickCount(); GetTickCount() - start < 20000; Sleep(250))
        if ((query = EvtQuery(NULL, channel, L"*", EvtQueryChannelPath)))
            break;
    if (query) EvtClose(query);
    return query != NULL;
}

static BOOL write_event(REGHANDLE reg, USHORT id, UCHAR channel, const WCHAR *text)
{
    EVENT_DESCRIPTOR desc;
    EVENT_DATA_DESCRIPTOR data;

    EventDescCreate(&desc, id, 0, channel, 4, 0, 0, 0);
    EventDataDescCreate(&data, text, (lstrlenW(text) + 1) * sizeof(WCHAR));
    return EventWrite(reg, &desc, 1, &data) == ERROR_SUCCESS;
}

/* Events of a channel or file whose rendered XML holds the needle */
static DWORD count_matching(const WCHAR *path, DWORD flags, const WCHAR *needle)
{
    EVT_HANDLE query, events[32];
    DWORD returned, i, n = 0, used, count;
    WCHAR *xml;

    if (!(query = EvtQuery(NULL, path, L"*", flags)))
        return 0;
    while (EvtNext(query, ARRAYSIZE(events), events, 1000, 0, &returned))
    {
        for (i = 0; i < returned; i++)
        {
            used = 0;
            EvtRender(NULL, events[i], EvtRenderEventXml, 0, NULL, &used, &count);
            if (used && (xml = HeapAlloc(GetProcessHeap(), 0, used)))
            {
                if (EvtRender(NULL, events[i], EvtRenderEventXml, used, xml, &used, &count) && wcsstr(xml, needle))
                    n++;
                HeapFree(GetProcessHeap(), 0, xml);
            }
            EvtClose(events[i]);
        }
    }
    EvtClose(query);
    return n;
}

static DWORD classic_count(const WCHAR *channel)
{
    HANDLE log = OpenEventLogW(NULL, channel);
    DWORD n = 0;

    if (!log) return 0;
    if (!GetNumberOfEventLogRecords(log, &n)) n = 0;
    CloseEventLog(log);
    return n;
}

static BOOL is_evtx_file(const WCHAR *path, LARGE_INTEGER *size)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    char magic[8];
    DWORD read = 0;
    BOOL ret;

    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ret = ReadFile(file, magic, 8, &read, NULL) && read == 8 && !memcmp(magic, "ElfFile", 8);
    if (size && !GetFileSizeEx(file, size)) size->QuadPart = -1;
    CloseHandle(file);
    return ret;
}

/* The written events wait for the real-time consumer: poll until they are there */
static DWORD wait_count(const WCHAR *needle, DWORD want)
{
    DWORD start, n = 0;
    for (start = GetTickCount(); GetTickCount() - start < 15000; Sleep(300))
        if ((n = count_matching(CHANNEL, EvtQueryChannelPath, needle)) >= want)
            break;
    return n;
}

static void test_file_and_readers(const WCHAR *needle, DWORD want)
{
    WCHAR live[MAX_PATH], copy[MAX_PATH], backup[MAX_PATH];
    BYTE buffer[1024];
    EVT_VARIANT *v = (EVT_VARIANT *)buffer;
    EVT_HANDLE config, log;
    LARGE_INTEGER size;
    DWORD used, n, oldest = 0, total = 0;
    HANDLE classic;

    log_path(CHANNEL_FILE, L".evtx", live);
    config = EvtOpenChannelConfig(NULL, CHANNEL, 0);
    ok(config != NULL, "EvtOpenChannelConfig failed: %lu\n", GetLastError());
    if (config)
    {
        ok(EvtGetChannelConfigProperty(config, EvtChannelLoggingConfigLogFilePath, 0, sizeof(buffer), v, &used) &&
           !lstrcmpiW(v->StringVal, live), "LogFilePath %ls, expected %ls\n", v->StringVal, live);
        EvtClose(config);
    }
    ok(is_evtx_file(live, &size), "%ls is not an .evtx file\n", live);
    ok(size.QuadPart >= 4096 && !((size.QuadPart - 4096) % 65536), "file size %I64d\n", size.QuadPart);

    /* a copy of the live file, through the file reader and EvtOpenLog/EvtGetLogInfo */
    temp_path(L"copy", copy);
    ok(CopyFileW(live, copy, FALSE), "CopyFile(%ls) failed: %lu\n", live, GetLastError());
    n = count_matching(copy, EvtQueryFilePath, needle);
    ok(n == want, "file query found %lu of %lu events\n", n, want);
    log = EvtOpenLog(NULL, copy, EvtOpenFilePath);
    ok(log != NULL, "EvtOpenLog(file) failed: %lu\n", GetLastError());
    if (log)
    {
        ok(EvtGetLogInfo(log, EvtLogNumberOfLogRecords, sizeof(buffer), v, &used) && v->UInt64Val >= want,
           "NumberOfLogRecords %I64u\n", v->UInt64Val);
        ok(EvtGetLogInfo(log, EvtLogOldestRecordNumber, sizeof(buffer), v, &used) && v->UInt64Val >= 1,
           "OldestRecordNumber %I64u\n", v->UInt64Val);
        EvtClose(log);
    }

    /* the classic API on the live channel, and a classic backup, which is .evtx too */
    classic = OpenEventLogW(NULL, CHANNEL);
    ok(classic != NULL, "OpenEventLog(%ls) failed: %lu\n", CHANNEL, GetLastError());
    if (classic)
    {
        ok(GetNumberOfEventLogRecords(classic, &total) && total >= want, "classic count %lu\n", total);
        ok(GetOldestEventLogRecord(classic, &oldest) && oldest >= 1, "classic oldest %lu\n", oldest);
        temp_path(L"backup", backup);
        ok(BackupEventLogW(classic, backup), "BackupEventLog failed: %lu\n", GetLastError());
        ok(is_evtx_file(backup, NULL), "the backup is not .evtx\n");
        n = count_matching(backup, EvtQueryFilePath, needle);
        ok(n == want, "backup holds %lu of %lu events\n", n, want);
        CloseEventLog(classic);
        classic = OpenBackupEventLogW(NULL, backup);
        ok(classic != NULL, "OpenBackupEventLog(.evtx) failed: %lu\n", GetLastError());
        if (classic)
        {
            ok(GetNumberOfEventLogRecords(classic, &n) && n == total, "backup count %lu, live %lu\n", n, total);
            CloseEventLog(classic);
        }
        DeleteFileW(backup);
    }
    DeleteFileW(copy);
}

static void test_reverse_wrapped_channel(DWORD oldest, DWORD total)
{
    EVT_HANDLE query, context, events[7];
    EVT_VARIANT values[EvtSystemPropertyIdEND + 64];
    DWORD returned, used, properties, i, found = 0, error;
    BOOL rendered;

    query = EvtQuery(NULL, CHANNEL, L"*", EvtQueryChannelPath | EvtQueryReverseDirection);
    ok(query != NULL, "Reverse wrapped channel query: %lu\n", GetLastError());
    if (!query) return;
    context = EvtCreateRenderContext(0, NULL, EvtRenderContextSystem);
    ok(context != NULL, "Render context: %lu\n", GetLastError());
    if (!context)
    {
        EvtClose(query);
        return;
    }
    while (EvtNext(query, ARRAYSIZE(events), events, 0, 0, &returned))
    {
        for (i = 0; i < returned; i++)
        {
            rendered = EvtRender(context, events[i], EvtRenderEventValues, sizeof(values), values, &used, &properties);
            ok(rendered, "Render wrapped event: %lu\n", GetLastError());
            if (rendered)
            {
                ok(found < total && values[EvtSystemEventRecordId].UInt64Val == oldest + total - 1 - found,
                   "Reverse event %lu: record %I64u, oldest %lu, total %lu\n", found,
                   values[EvtSystemEventRecordId].UInt64Val, oldest, total);
                if (!found)
                    ok(values[EvtSystemEventID].UInt16Val == 2999, "Newest event ID %u\n", values[EvtSystemEventID].UInt16Val);
            }
            found++;
            EvtClose(events[i]);
        }
    }
    error = GetLastError();
    ok(error == ERROR_NO_MORE_ITEMS, "Reverse wrapped query ended with %lu\n", error);
    ok(found == total, "Reverse read %lu of %lu records\n", found, total);
    EvtClose(context);
    EvtClose(query);
}

static void test_wrap_and_clear(REGHANDLE reg)
{
    WCHAR live[MAX_PATH], text[320], last[64];
    LARGE_INTEGER size;
    DWORD i, oldest = 0, total = 0;
    HANDLE classic;

    log_path(CHANNEL_FILE, L".evtx", live);
    for (i = 0; i < ARRAYSIZE(text) - 1; i++) text[i] = L'a' + i % 26;
    text[ARRAYSIZE(text) - 1] = 0;
    /* about 190 KiB of events into a 132 KiB log, inside the service's burst allowance */
    for (i = 0; i < 180; i++)
        write_event(reg, 2000 + (USHORT)i, VALUE_STORE, text);
    _snwprintf(last, ARRAYSIZE(last), L"evt5-last-%lu", GetTickCount());
    write_event(reg, 2999, VALUE_STORE, last);
    ok(wait_count(last, 1) == 1, "the newest event is not in the wrapped log\n");
    ok(is_evtx_file(live, &size) && size.QuadPart <= STORE_MAXSIZE, "wrapped file size %I64d > %u\n",
       size.QuadPart, STORE_MAXSIZE);
    classic = OpenEventLogW(NULL, CHANNEL);
    if (classic)
    {
        ok(GetOldestEventLogRecord(classic, &oldest) && oldest > 1, "oldest %lu: nothing was overwritten\n", oldest);
        ok(GetNumberOfEventLogRecords(classic, &total) && total > 0 && total < 181, "records after wrap %lu\n", total);
        trace("after wrap: %lu records from %lu, file %I64d bytes\n", total, oldest, size.QuadPart);
        if (oldest && total) test_reverse_wrapped_channel(oldest, total);
        ok(ClearEventLogW(classic, NULL), "ClearEventLog failed: %lu\n", GetLastError());
        ok(GetNumberOfEventLogRecords(classic, &total) && total == 0, "records after clear %lu\n", total);
        CloseEventLog(classic);
    }
    ok(is_evtx_file(live, &size) && size.QuadPart == 4096, "cleared file size %I64d\n", size.QuadPart);
}

/*
 * A classic log file, as Windows XP and older Orosi kept one: the 0x30-byte header, the records of
 * the given log as ReadEventLog returns them, the end-of-file record, zeros to a 64 KB boundary.
 * BackupEventLog cannot make one: like Windows, it writes EVTX whatever the file name.
 */
/* A fresh machine may have an empty log: write a few records first so the classic file has some */
static void seed_classic_log(const WCHAR *source)
{
    const WCHAR *text[1] = { L"wevtapi classic fixture record" };
    HANDLE source_handle = RegisterEventSourceW(NULL, source);
    WORD i;

    ok(source_handle != NULL, "RegisterEventSource(%ls) failed: %lu\n", source, GetLastError());
    if (!source_handle) return;
    for (i = 0; i < 3; i++)
        ok(ReportEventW(source_handle, EVENTLOG_INFORMATION_TYPE, 0, 1000 + i, NULL, 1, 0, text, NULL),
           "ReportEvent %u failed: %lu\n", i, GetLastError());
    DeregisterEventSource(source_handle);
}

static BOOL craft_classic_evt(const WCHAR *source, const WCHAR *path, DWORD *count)
{
    static BYTE buf[0x10000];
    HANDLE log, file;
    DWORD read, needed, done, first = 0, last = 0, n = 0, pos = 0x30, end, size;
    DWORD header[12], eof[10];
    BOOL ret = TRUE;

    *count = 0;
    seed_classic_log(source);
    log = OpenEventLogW(NULL, source);
    if (!log) return FALSE;
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (file == INVALID_HANDLE_VALUE)
    {
        CloseEventLog(log);
        return FALSE;
    }
    SetFilePointer(file, pos, NULL, FILE_BEGIN);
    while (ret && ReadEventLogW(log, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_FORWARDS_READ, 0, buf, sizeof(buf), &read, &needed))
    {
        BYTE *p = buf;
        while (read >= sizeof(EVENTLOGRECORD))
        {
            EVENTLOGRECORD *r = (EVENTLOGRECORD *)p;
            if (r->Length < sizeof(*r) || r->Length > read) break;
            if (!n) first = r->RecordNumber;
            last = r->RecordNumber;
            n++;
            ret = WriteFile(file, p, r->Length, &done, NULL) && done == r->Length;
            pos += r->Length;
            p += r->Length;
            read -= r->Length;
        }
    }
    CloseEventLog(log);
    end = pos;
    eof[0] = 0x28; eof[1] = 0x11111111; eof[2] = 0x22222222; eof[3] = 0x33333333; eof[4] = 0x44444444;
    eof[5] = 0x30; eof[6] = end; eof[7] = last + 1; eof[8] = first; eof[9] = 0x28;
    ret = ret && WriteFile(file, eof, sizeof(eof), &done, NULL) && done == sizeof(eof);
    size = (end + sizeof(eof) + 0xffff) & ~0xffff;
    ret = ret && SetFilePointer(file, size, NULL, FILE_BEGIN) == size && SetEndOfFile(file);
    header[0] = 0x30; header[1] = 0x654c664c; header[2] = 1; header[3] = 1;    /* "LfLe", version 1.1 */
    header[4] = 0x30; header[5] = end; header[6] = last + 1; header[7] = first;
    header[8] = size; header[9] = 0; header[10] = 0; header[11] = 0x30;      /* clean, no retention */
    ret = ret && SetFilePointer(file, 0, NULL, FILE_BEGIN) == 0 &&
          WriteFile(file, header, sizeof(header), &done, NULL) && done == sizeof(header);
    CloseHandle(file);
    *count = n;
    return ret && n != 0;
}

/* EVT-2 left hosted channels as .evt: a classic file with the records of Application stands in for one */
static void test_migration(void)
{
    WCHAR evt[MAX_PATH], evtx[MAX_PATH], kept[MAX_PATH], staging[MAX_PATH], dir[MAX_PATH];
    HANDLE app, file;
    DWORD done;
    DWORD app_count = 0, n;

    log_path(MIG_FILE, L".evt", evt);
    log_path(MIG_FILE, L".evtx", evtx);
    log_path(MIG_FILE, L".evt.migrated", kept);
    DeleteFileW(evt); DeleteFileW(evtx); DeleteFileW(kept);
    app = OpenEventLogW(NULL, L"Application");
    ok(app != NULL, "OpenEventLog(Application) failed: %lu\n", GetLastError());
    if (!app) return;
    /* As on Windows, a backup is EVTX even under a .evt name */
    ok(BackupEventLogW(app, evt), "BackupEventLog(Application -> .evt) failed: %lu\n", GetLastError());
    CloseEventLog(app);
    ok(is_evtx_file(evt, NULL), "a backup to a .evt name is not EVTX\n");
    DeleteFileW(evt);
    ok(craft_classic_evt(L"Application", evt, &app_count), "cannot write a classic .evt: %lu\n", GetLastError());
    ok(!is_evtx_file(evt, NULL) && GetFileAttributesW(evt) != INVALID_FILE_ATTRIBUTES, "no classic .evt to migrate\n");

    /* a copy left by an interrupted migration: discarded and redone */
    log_path(L"Migration", L"", dir);
    CreateDirectoryW(dir, NULL);
    log_path(L"Migration\\" MIG_FILE, L".evtx", staging);
    file = CreateFileW(staging, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(file != INVALID_HANDLE_VALUE, "cannot create the stale staging file: %lu\n", GetLastError());
    if (file != INVALID_HANDLE_VALUE)
    {
        WriteFile(file, "stale half-copied log", 21, &done, NULL);
        CloseHandle(file);
    }

    ok(register_channel(MIG_CHANNEL, 0) && register_publisher(TRUE), "cannot register the migrated channel\n");
    ok(wait_hosted(MIG_CHANNEL), "the migrated channel was not hosted\n");
    ok(is_evtx_file(evtx, NULL), "no .evtx after migration\n");
    ok(GetFileAttributesW(kept) != INVALID_FILE_ATTRIBUTES, "the old file was not kept as .evt.migrated\n");
    ok(GetFileAttributesW(evt) == INVALID_FILE_ATTRIBUTES, "the old .evt is still in place\n");
    ok(GetFileAttributesW(staging) == INVALID_FILE_ATTRIBUTES, "the staging copy is still there\n");
    n = classic_count(MIG_CHANNEL);
    ok(app_count && n == app_count, "migrated %lu records, the classic file had %lu\n", n, app_count);
    trace("migrated %lu records\n", n);
}

/* EVT-5b: Application and System live in winevt\Logs\<log>.evtx, as on Win11 */
#define CLASSIC_KEY     L"SYSTEM\\CurrentControlSet\\Services\\EventLog\\"
#define CLASSIC_MIG     L"OrosiTestEvt5bClassic"

static void test_classic_files(void)
{
    static const WCHAR *logs[] = { L"Application", L"System" };
    WCHAR value[MAX_PATH], want[MAX_PATH], path[MAX_PATH];
    DWORD size, i;

    for (i = 0; i < ARRAYSIZE(logs); i++)
    {
        size = sizeof(value);
        _snwprintf(want, ARRAYSIZE(want), L"\\winevt\\Logs\\%s.evtx", logs[i]);
        _snwprintf(path, ARRAYSIZE(path), CLASSIC_KEY L"%s", logs[i]);
        ok(!RegGetValueW(HKEY_LOCAL_MACHINE, path, L"File", RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, value, &size) &&
           wcslen(value) > wcslen(want) && !_wcsicmp(value + wcslen(value) - wcslen(want), want),
           "%ls File is %ls, expected ...%ls\n", logs[i], value, want);
        log_path(logs[i], L".evtx", path);
        ok(is_evtx_file(path, NULL), "%ls is not an .evtx file\n", path);
    }

    /* winevt has the Win11 DACL: protected, and Authenticated Users read the folders only (CI) */
    {
        PSECURITY_DESCRIPTOR sd = NULL;
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        WCHAR *text = NULL;
        DWORD revision;

        GetEnvironmentVariableW(L"SystemRoot", path, MAX_PATH);
        wcscat(path, L"\\System32\\winevt");
        ok(!GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, NULL, NULL, &sd) &&
           GetSecurityDescriptorControl(sd, &control, &revision) && (control & SE_DACL_PROTECTED),
           "winevt DACL is not protected (control 0x%x)\n", control);
        if (sd && ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1, DACL_SECURITY_INFORMATION,
                                                                       &text, NULL))
        {
            ok(wcsstr(text, L"(A;OICI;FA;;;SY)") && wcsstr(text, L"(A;OICI;FA;;;BA)") &&
               wcsstr(text, L"(A;CI;FR;;;AU)") && !wcsstr(text, L";BU)"),
               "winevt DACL is not the Win11 one: %ls\n", text);
            trace("winevt DACL %ls\n", text);
            LocalFree(text);
        }
        LocalFree(sd);
    }
}

static void classic_legacy_path(const WCHAR *ext, WCHAR *out)
{
    WCHAR root[MAX_PATH];
    GetEnvironmentVariableW(L"SystemRoot", root, MAX_PATH);
    _snwprintf(out, MAX_PATH, L"%s\\System32\\config\\" CLASSIC_MIG L".Evt%s", root, ext);
}

/*
 * Before a reboot: a classic log as an older Orosi left it, File = config\<log>.Evt holding
 * the records of Application, with a protected DACL (SYSTEM and Administrators).
 * The service only loads classic logs at start, so the migration happens on the next boot.
 */
static void prepare_classic_migration(void)
{
    WCHAR evt[MAX_PATH];
    PSECURITY_DESCRIPTOR sd = NULL;
    HANDLE app;
    HKEY key;
    DWORD count = 0;

    classic_legacy_path(L"", evt);
    DeleteFileW(evt);
    ok(craft_classic_evt(L"Application", evt, &count), "cannot write the legacy %ls: %lu\n", evt, GetLastError());
    count = 0;
    app = OpenBackupEventLogW(NULL, evt);
    ok(app && GetNumberOfEventLogRecords(app, &count) && count, "the legacy .Evt holds %lu records\n", count);
    if (app) CloseEventLog(app);
    ok(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;SY)(A;;FA;;;BA)", SDDL_REVISION_1, &sd, NULL) &&
       SetFileSecurityW(evt, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, sd),
       "cannot set the legacy file's DACL: %lu\n", GetLastError());
    LocalFree(sd);

    ok(!RegCreateKeyExW(HKEY_LOCAL_MACHINE, CLASSIC_KEY CLASSIC_MIG, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL),
       "cannot create the classic log key\n");
    ok(!RegSetValueExW(key, L"File", 0, REG_EXPAND_SZ, (BYTE *)L"%SystemRoot%\\System32\\config\\" CLASSIC_MIG L".Evt",
                       sizeof(L"%SystemRoot%\\System32\\config\\" CLASSIC_MIG L".Evt")) &&
       set_dword(key, L"MaxSize", 0x1000000) && set_dword(key, L"OrosiTestRecords", count),
       "cannot configure the classic log\n");
    RegCloseKey(key);
    trace("classic log %ls prepared with %lu records\n", CLASSIC_MIG, count);
}

static BOOL same_dacl(WCHAR *a, WCHAR *b)
{
    PSECURITY_DESCRIPTOR sa = NULL, sb = NULL;
    WCHAR *ta = NULL, *tb = NULL;
    BOOL ret;

    ret = !GetNamedSecurityInfoW(a, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, NULL, NULL, &sa) &&
          !GetNamedSecurityInfoW(b, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, NULL, NULL, &sb) &&
          ConvertSecurityDescriptorToStringSecurityDescriptorW(sa, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &ta, NULL) &&
          ConvertSecurityDescriptorToStringSecurityDescriptorW(sb, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &tb, NULL) &&
          !wcscmp(ta, tb);
    trace("DACL %ls / %ls\n", ta ? ta : L"?", tb ? tb : L"?");
    LocalFree(ta); LocalFree(tb); LocalFree(sa); LocalFree(sb);
    return ret;
}

static BOOL same_strings(const EVENTLOGRECORD *a, const EVENTLOGRECORD *b)
{
    const WCHAR *sa = (const WCHAR *)((const BYTE *)a + a->StringOffset);
    const WCHAR *sb = (const WCHAR *)((const BYTE *)b + b->StringOffset);
    WORD i;

    for (i = 0; i < a->NumStrings; i++)
    {
        if (wcscmp(sa, sb)) return FALSE;
        sa += wcslen(sa) + 1;
        sb += wcslen(sb) + 1;
    }
    return TRUE;
}

/* After the reboot: the classic log moved to winevt\Logs with every record, its DACL and its registry File */
static void check_classic_migration(void)
{
    static BYTE old_buf[0x10000], new_buf[0x10000];
    WCHAR evt[MAX_PATH], kept[MAX_PATH], evtx[MAX_PATH], value[MAX_PATH], want[MAX_PATH];
    EVENTLOGRECORD *o = (EVENTLOGRECORD *)old_buf, *n = (EVENTLOGRECORD *)new_buf;
    DWORD size = sizeof(value), expected = 0, count = 0, same = 0, read, needed, oldest = 0, total = 0, number;
    HANDLE old_log, new_log;

    classic_legacy_path(L"", evt);
    classic_legacy_path(L".migrated", kept);
    log_path(CLASSIC_MIG, L".evtx", evtx);
    _snwprintf(want, ARRAYSIZE(want), L"%%SystemRoot%%\\System32\\winevt\\Logs\\%s.evtx", CLASSIC_MIG);
    ok(!RegGetValueW(HKEY_LOCAL_MACHINE, CLASSIC_KEY CLASSIC_MIG, L"File", RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL,
                     value, &size) && !_wcsicmp(value, want), "File is %ls, expected %ls\n", value, want);
    size = sizeof(expected);
    RegGetValueW(HKEY_LOCAL_MACHINE, CLASSIC_KEY CLASSIC_MIG, L"OrosiTestRecords", RRF_RT_REG_DWORD, NULL, &expected, &size);
    ok(is_evtx_file(evtx, NULL), "no %ls after the reboot\n", evtx);
    ok(GetFileAttributesW(evt) == INVALID_FILE_ATTRIBUTES, "the legacy .Evt is still in place\n");
    ok(GetFileAttributesW(kept) != INVALID_FILE_ATTRIBUTES, "the legacy file was not kept as .Evt.migrated\n");
    ok(same_dacl(kept, evtx), "the migrated file does not carry the legacy file's DACL\n");

    new_log = OpenEventLogW(NULL, CLASSIC_MIG);
    ok(new_log && GetNumberOfEventLogRecords(new_log, &count) && expected && count == expected,
       "the migrated log has %lu records, the legacy file had %lu\n", count, expected);
    old_log = OpenBackupEventLogW(NULL, kept);
    ok(old_log != NULL, "cannot open the kept legacy file: %lu\n", GetLastError());
    /* record by record: number, times, id, type, strings and data are the legacy ones */
    if (old_log && new_log && GetOldestEventLogRecord(old_log, &oldest) && GetNumberOfEventLogRecords(old_log, &total))
    for (number = oldest; number < oldest + total; number++)
    {
        /* a seek read returns the record asked for first */
        if (!ReadEventLogW(old_log, EVENTLOG_SEEK_READ | EVENTLOG_FORWARDS_READ, number, o, sizeof(old_buf), &read, &needed))
        {
            ok(0, "cannot read legacy record %lu: %lu\n", number, GetLastError());
            continue;
        }
        if (!ReadEventLogW(new_log, EVENTLOG_SEEK_READ | EVENTLOG_FORWARDS_READ, number, n, sizeof(new_buf), &read, &needed))
        {
            ok(0, "record %lu is missing from the migrated log: %lu\n", number, GetLastError());
            continue;
        }
        if (n->RecordNumber == o->RecordNumber && n->TimeGenerated == o->TimeGenerated &&
            n->TimeWritten == o->TimeWritten && n->EventID == o->EventID && n->EventType == o->EventType &&
            n->NumStrings == o->NumStrings && n->DataLength == o->DataLength &&
            !memcmp((BYTE *)n + n->DataOffset, (BYTE *)o + o->DataOffset, o->DataLength) &&
            n->UserSidLength == o->UserSidLength &&
            !memcmp((BYTE *)n + n->UserSidOffset, (BYTE *)o + o->UserSidOffset, o->UserSidLength) &&
            same_strings(n, o))
            same++;
        else
            ok(0, "record %lu differs after the migration\n", o->RecordNumber);
    }
    ok(same == expected, "%lu of %lu records identical after the migration\n", same, expected);
    trace("classic migration: %lu of %lu records identical\n", same, expected);
    if (old_log) CloseEventLog(old_log);
    if (new_log) CloseEventLog(new_log);
}

/* A hostile .evtx parsed inside the service (OpenBackupEventLog): bad records skipped, service alive */
static void test_malformed_backup(void)
{
    static BYTE buffer[0x10000];
    WCHAR path[MAX_PATH];
    EVENTLOGRECORD *r;
    DWORD read, needed, count = 0, ids[4] = { 0 };
    HANDLE log;

    temp_path(L"bad", path);
    ok(craft_malformed_evtx(path), "cannot write the malformed file\n");
    log = OpenBackupEventLogW(NULL, path);
    ok(log != NULL, "OpenBackupEventLog(malformed) failed: %lu\n", GetLastError());
    if (log)
    {
        while (ReadEventLogW(log, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_FORWARDS_READ, 0, buffer, sizeof(buffer),
                             &read, &needed))
        {
            for (r = (EVENTLOGRECORD *)buffer; (BYTE *)r < buffer + read && r->Length;
                 r = (EVENTLOGRECORD *)((BYTE *)r + r->Length))
            {
                if (count < ARRAYSIZE(ids)) ids[count] = r->RecordNumber;
                count++;
            }
        }
        ok(count == 2 && ids[0] == 1 && ids[1] == 5, "read %lu records (%lu, %lu), expected 1 and 5\n",
           count, ids[0], ids[1]);
        CloseEventLog(log);
    }
    log = OpenEventLogW(NULL, L"Application");
    ok(log != NULL, "the event log service is gone after the malformed file: %lu\n", GetLastError());
    if (log) CloseEventLog(log);
    DeleteFileW(path);
}

START_TEST(Storage)
{
    WCHAR phase[16] = L"", text[64];
    REGHANDLE reg = 0;
    DWORD start, n;
    HKEY key;

    GetEnvironmentVariableW(L"EVT5_PHASE", phase, ARRAYSIZE(phase));
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WINEVT L"\\Channels", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL))
    {
        skip("cannot write WINEVT\\Channels (not an administrator?)\n");
        return;
    }
    RegCloseKey(key);

    if (!lstrcmpiW(phase, L"read"))
    {
        /* after a reboot: the events written before it come back from the .evtx file */
        ok(wait_hosted(CHANNEL), "the channel is not hosted after the reboot\n");
        n = count_matching(CHANNEL, EvtQueryChannelPath, MARK);
        ok(n == 5, "after the reboot the channel has %lu of 5 marked events\n", n);
        trace("persisted marked events: %lu\n", n);
        test_file_and_readers(MARK, 5);
        test_classic_files();
        check_classic_migration();
        unregister_all();
        return;
    }

    unregister_all();
    ok(register_channel(CHANNEL, STORE_MAXSIZE) && register_publisher(FALSE), "cannot register the channel\n");
    ok(wait_hosted(CHANNEL), "the channel was not hosted within 20 s\n");
    ok(EventRegister(&PublisherGuid, NULL, NULL, &reg) == ERROR_SUCCESS, "EventRegister failed\n");
    for (start = GetTickCount(); GetTickCount() - start < 20000 && !EventProviderEnabled(reg, 4, 0); Sleep(250))
        ;
    ok(EventProviderEnabled(reg, 4, 0), "the service did not enable the publisher\n");

    if (!lstrcmpiW(phase, L"write"))
    {
        for (n = 0; n < 5; n++)
        {
            _snwprintf(text, ARRAYSIZE(text), MARK L" %lu", n);
            write_event(reg, 3000 + (USHORT)n, VALUE_STORE, text);
        }
        ok(wait_count(MARK, 5) == 5, "the 5 marked events were not stored\n");
        test_file_and_readers(MARK, 5);
        prepare_classic_migration();
        EventUnregister(reg);
        return;                                  /* left installed for the read phase */
    }

    _snwprintf(text, ARRAYSIZE(text), L"evt5-basic-%lu", GetTickCount());
    for (n = 0; n < 5; n++)
        write_event(reg, 1000 + (USHORT)n, VALUE_STORE, text);
    ok(wait_count(text, 5) == 5, "the 5 events were not stored\n");
    test_file_and_readers(text, 5);
    test_wrap_and_clear(reg);
    test_migration();
    test_classic_files();
    test_malformed_backup();

    EventUnregister(reg);
    unregister_all();
}
