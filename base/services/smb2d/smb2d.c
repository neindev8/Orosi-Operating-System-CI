/*
 * PROJECT:     LiberNT SMB2 client
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     SMB2 daemon: serves the requests of the smb2rdr kernel mini-redirector
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Runs as a console process for now (smb2d.exe); the service wrapper comes with the network provider.
 * Requests are served one at a time by the thread that fetched them; a pool of worker threads is the
 * next step once more than one operation can be in flight.
 */

#include <winsock2.h>
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "smb2client.h"
#include "smb2enc.h"
#include "smb2rdr_ioctl.h"

/* Status values from ntstatus.h without pulling the kernel-flavoured macros */
#define ST_SUCCESS              0x00000000L
#define ST_NOT_SUPPORTED        ((LONG)0xC00000BBL)
#define ST_BAD_NETWORK_PATH     ((LONG)0xC00000BEL)

static volatile LONG g_Stop;

/* Credentials: the daemon's own identity unless SMB2D_USER / SMB2D_DOMAIN / SMB2D_PASSWORD are set.
 * Per-caller identity (impersonating the requesting token) is a later step. */
static WCHAR g_User[256], g_Domain[256], g_Password[256];
static int g_HaveUser;

/* Handle tables. The daemon serves one request at a time, so no locking is needed yet. */
typedef struct _CONNECTION
{
    struct _CONNECTION *Next;
    WCHAR Host[257];
    WCHAR User[256];
    WCHAR Domain[256];
    unsigned long long Luid;        /* authentication id of the caller the session belongs to (0 = explicit identity) */
    SMB2_CONN *Conn;
    unsigned Trees;
} CONNECTION;

typedef struct _TREE
{
    struct _TREE *Next;
    unsigned long long Handle;
    CONNECTION *Connection;
    uint32_t TreeId;
} TREE;

typedef struct _OPENFILE
{
    struct _OPENFILE *Next;
    unsigned long long Handle;
    TREE *Tree;
    SMB2_FILE_ID FileId;
} OPENFILE;

static CONNECTION *g_Connections;
static TREE *g_Trees;
static OPENFILE *g_Files;
static unsigned long long g_NextHandle = 1;

static BOOL Ioctl(HANDLE dev, DWORD code, void *in, DWORD inLen, void *out, DWORD outLen, DWORD *ret)
{
    DWORD n = 0;
    BOOL ok = DeviceIoControl(dev, code, in, inLen, out, outLen, &n, NULL);

    if (ret)
        *ret = n;
    return ok;
}

/* CONNECT: prove the server speaks SMB2 (TCP connect + NEGOTIATE), then drop the probe connection. */
static LONG DoConnect(const BYTE *payload, DWORD length)
{
    WCHAR host[257];
    SMB2_CONN *c = NULL;
    uint32_t st;

    if (length < sizeof(WCHAR) || length > 256 * sizeof(WCHAR) || (length & 1))
        return ST_BAD_NETWORK_PATH;
    memcpy(host, payload, length);
    host[length / sizeof(WCHAR)] = 0;

    st = Smb2Connect(host, 445, &c);
    if (st != SMB2_STATUS_SUCCESS)
        return (LONG)st;
    st = Smb2Negotiate(c);
    Smb2Disconnect(c);
    return (LONG)st;
}

static TREE *FindTree(unsigned long long h)
{
    TREE *t;

    for (t = g_Trees; t; t = t->Next)
        if (t->Handle == h)
            return t;
    return NULL;
}

static OPENFILE *FindFile(unsigned long long h)
{
    OPENFILE *f;

    for (f = g_Files; f; f = f->Next)
        if (f->Handle == h)
            return f;
    return NULL;
}

static CONNECTION *GetConnection(const WCHAR *host, const WCHAR *user, const WCHAR *domain,
                                 const WCHAR *password, unsigned long long luid, HANDLE token, LONG *status)
{
    CONNECTION *c;
    SMB2_CONN *sc = NULL;
    uint32_t st;

    /* One connection per server and identity; a caller's own session is never shared with another caller */
    for (c = g_Connections; c; c = c->Next)
        if (!_wcsicmp(c->Host, host) && !_wcsicmp(c->User, user ? user : L"") &&
            !_wcsicmp(c->Domain, domain ? domain : L"") && c->Luid == luid)
            return c;

    st = Smb2Connect(host, 445, &sc);
    if (st == SMB2_STATUS_SUCCESS)
        st = Smb2Negotiate(sc);
    if (st == SMB2_STATUS_SUCCESS)
    {
        if (user && user[0])
            st = Smb2SessionSetup(sc, host, user, domain, password);
        else if (g_HaveUser)
            st = Smb2SessionSetup(sc, host, g_User, g_Domain, g_Password);
        else if (token)
        {
            /* The implicit identity is the caller's: authenticate with their token */
            if (SetThreadToken(NULL, token))
            {
                st = Smb2SessionSetup(sc, host, NULL, NULL, NULL);
                RevertToSelf();
            }
            else
                st = SMB2_STATUS_ACCESS_DENIED;
        }
        else
            st = SMB2_STATUS_ACCESS_DENIED;     /* no caller identity: never fall back to the daemon's own */
    }
    if (st != SMB2_STATUS_SUCCESS)
    {
        if (sc)
            Smb2Disconnect(sc);
        *status = (LONG)st;
        return NULL;
    }
    c = (CONNECTION *)calloc(1, sizeof(*c));
    if (!c)
    {
        Smb2Disconnect(sc);
        *status = (LONG)SMB2_STATUS_INSUFFICIENT_RESOURCES;
        return NULL;
    }
    wcsncpy(c->Host, host, 256);
    wcsncpy(c->User, user ? user : L"", 255);
    wcsncpy(c->Domain, domain ? domain : L"", 255);
    c->Luid = luid;
    c->Conn = sc;
    c->Next = g_Connections;
    g_Connections = c;
    return c;
}

static void DrainWaits(SMB2_CONN *conn, uint32_t treeId, int anyTree);

static void DropConnectionIfIdle(CONNECTION *c)
{
    CONNECTION **pp;

    if (c->Trees)
        return;
    DrainWaits(c->Conn, 0, 1);
    Smb2Logoff(c->Conn);
    Smb2Disconnect(c->Conn);
    for (pp = &g_Connections; *pp; pp = &(*pp)->Next)
    {
        if (*pp == c)
        {
            *pp = c->Next;
            break;
        }
    }
    free(c);
}

static LONG DoTreeConnect(const BYTE *payload, DWORD length, HANDLE token, BYTE *reply, DWORD *replyLen)
{
    const SMB2RDR_TREE_CONNECT_REQ *req = (const SMB2RDR_TREE_CONNECT_REQ *)payload;
    WCHAR name[600], user[257], domain[257], password[257], *share;
    const BYTE *cursor;
    CONNECTION *c;
    TREE *t;
    LONG status = 0;
    uint32_t tid = 0, st;

    if (length < sizeof(*req) || req->NameLength < 2 * sizeof(WCHAR) || req->NameLength > sizeof(name) - sizeof(WCHAR) ||
        req->UserLength > 256 * sizeof(WCHAR) || req->DomainLength > 256 * sizeof(WCHAR) ||
        req->PasswordLength > 256 * sizeof(WCHAR) || ((req->NameLength | req->UserLength | req->DomainLength |
        req->PasswordLength) & 1) ||
        (ULONGLONG)req->NameLength + req->UserLength + req->DomainLength + req->PasswordLength != length - sizeof(*req))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    cursor = payload + sizeof(*req);
    memcpy(name, cursor, req->NameLength);
    name[req->NameLength / sizeof(WCHAR)] = 0;
    cursor += req->NameLength;
    memcpy(user, cursor, req->UserLength);
    user[req->UserLength / sizeof(WCHAR)] = 0;
    cursor += req->UserLength;
    memcpy(domain, cursor, req->DomainLength);
    domain[req->DomainLength / sizeof(WCHAR)] = 0;
    cursor += req->DomainLength;
    memcpy(password, cursor, req->PasswordLength);
    password[req->PasswordLength / sizeof(WCHAR)] = 0;

    share = wcschr(name, L'\\');
    if (!share || share == name || !share[1])
    {
        status = (LONG)SMB2_STATUS_BAD_NETWORK_NAME;
        goto out;
    }
    *share++ = 0;

    c = GetConnection(name, user, domain, password, user[0] ? 0 : req->CallerLuid, token, &status);
    if (!c)
        goto out;
    st = Smb2TreeConnect(c->Conn, name, share, &tid);
    if (st != SMB2_STATUS_SUCCESS)
    {
        DropConnectionIfIdle(c);
        status = (LONG)st;
        goto out;
    }
    t = (TREE *)calloc(1, sizeof(*t));
    if (!t)
    {
        Smb2TreeDisconnect(c->Conn, tid);
        DropConnectionIfIdle(c);
        status = (LONG)SMB2_STATUS_INSUFFICIENT_RESOURCES;
        goto out;
    }
    t->Handle = g_NextHandle++;
    t->Connection = c;
    t->TreeId = tid;
    t->Next = g_Trees;
    g_Trees = t;
    c->Trees++;
    ((SMB2RDR_TREE_CONNECT_REPLY *)reply)->TreeHandle = t->Handle;
    *replyLen = sizeof(SMB2RDR_TREE_CONNECT_REPLY);
    status = ST_SUCCESS;

out:
    SecureZeroMemory(password, sizeof(password));
    return status;
}

static LONG DoTreeDisconnect(const BYTE *payload, DWORD length)
{
    const SMB2RDR_HANDLE_REQ *req = (const SMB2RDR_HANDLE_REQ *)payload;
    TREE *t, **pp;

    if (length < sizeof(*req))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    t = FindTree(req->Handle);
    if (!t)
        return ST_SUCCESS;
    DrainWaits(t->Connection->Conn, t->TreeId, 0);
    Smb2TreeDisconnect(t->Connection->Conn, t->TreeId);
    for (pp = &g_Trees; *pp; pp = &(*pp)->Next)
    {
        if (*pp == t)
        {
            *pp = t->Next;
            break;
        }
    }
    t->Connection->Trees--;
    DropConnectionIfIdle(t->Connection);
    free(t);
    return ST_SUCCESS;
}

static LONG DoOpen(const BYTE *payload, DWORD length, BYTE *reply, DWORD *replyLen)
{
    const SMB2RDR_OPEN_REQ *req = (const SMB2RDR_OPEN_REQ *)payload;
    SMB2RDR_OPEN_REPLY *rep = (SMB2RDR_OPEN_REPLY *)reply;
    WCHAR path[1024];
    SMB2_CREATE_RESULT res;
    OPENFILE *f;
    TREE *t;
    uint32_t st;

    if (length < sizeof(*req) || req->PathLength > length - sizeof(*req) || (req->PathLength & 1) ||
        req->PathLength > sizeof(path) - sizeof(WCHAR))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    t = FindTree(req->TreeHandle);
    if (!t)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    memcpy(path, payload + sizeof(*req), req->PathLength);
    path[req->PathLength / sizeof(WCHAR)] = 0;

    st = Smb2CreateEx(t->Connection->Conn, t->TreeId, path, req->DesiredAccess, req->ShareAccess,
                      req->FileAttributes, req->Disposition, req->CreateOptions, &res);
    if (st != SMB2_STATUS_SUCCESS)
        return (LONG)st;
    f = (OPENFILE *)calloc(1, sizeof(*f));
    if (!f)
    {
        Smb2Close(t->Connection->Conn, t->TreeId, &res.FileId);
        return (LONG)SMB2_STATUS_INSUFFICIENT_RESOURCES;
    }
    f->Handle = g_NextHandle++;
    f->Tree = t;
    f->FileId = res.FileId;
    f->Next = g_Files;
    g_Files = f;

    rep->FileHandle = f->Handle;
    rep->CreationTime = (long long)res.CreationTime;
    rep->LastAccessTime = (long long)res.LastAccessTime;
    rep->LastWriteTime = (long long)res.LastWriteTime;
    rep->ChangeTime = (long long)res.ChangeTime;
    rep->AllocationSize = (long long)res.AllocationSize;
    rep->EndOfFile = (long long)res.EndOfFile;
    rep->FileAttributes = res.Attributes;
    rep->CreateAction = res.CreateAction;
    *replyLen = sizeof(*rep);
    return ST_SUCCESS;
}

static LONG DoClose(const BYTE *payload, DWORD length)
{
    const SMB2RDR_HANDLE_REQ *req = (const SMB2RDR_HANDLE_REQ *)payload;
    OPENFILE *f, **pp;
    uint32_t st;

    if (length < sizeof(*req))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    f = FindFile(req->Handle);
    if (!f)
        return ST_SUCCESS;
    st = Smb2Close(f->Tree->Connection->Conn, f->Tree->TreeId, &f->FileId);
    for (pp = &g_Files; *pp; pp = &(*pp)->Next)
    {
        if (*pp == f)
        {
            *pp = f->Next;
            break;
        }
    }
    free(f);
    return (LONG)st;
}

static LONG DoRead(const BYTE *payload, DWORD length, BYTE *reply, DWORD *replyLen)
{
    const SMB2RDR_READ_REQ *req = (const SMB2RDR_READ_REQ *)payload;
    OPENFILE *f;
    uint32_t n = 0, st;

    if (length < sizeof(*req) || req->Length > SMB2RDR_MAX_IO)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    f = FindFile(req->FileHandle);
    if (!f)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    st = Smb2Read(f->Tree->Connection->Conn, f->Tree->TreeId, &f->FileId, req->Offset, req->Length, reply, &n);
    *replyLen = n;
    return (LONG)st;
}

static LONG DoQueryDir(const BYTE *payload, DWORD length, BYTE *reply, DWORD *replyLen)
{
    const SMB2RDR_QUERYDIR_REQ *req = (const SMB2RDR_QUERYDIR_REQ *)payload;
    WCHAR pattern[260];
    OPENFILE *f;
    uint32_t n = 0, st;
    uint8_t flags = 0;

    if (length < sizeof(*req) || req->PatternLength > length - sizeof(*req) || (req->PatternLength & 1) ||
        req->PatternLength > sizeof(pattern) - sizeof(WCHAR) || req->OutputLength > SMB2RDR_MAX_IO ||
        req->InfoClass > 0xFF)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    f = FindFile(req->FileHandle);
    if (!f)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    memcpy(pattern, payload + sizeof(*req), req->PatternLength);
    pattern[req->PatternLength / sizeof(WCHAR)] = 0;
    if (req->Flags & SMB2RDR_QD_RESTART)
        flags |= SMB2_RESTART_SCANS;
    if (req->Flags & SMB2RDR_QD_SINGLE)
        flags |= SMB2_RETURN_SINGLE_ENTRY;
    st = Smb2QueryDirectoryRaw(f->Tree->Connection->Conn, f->Tree->TreeId, &f->FileId, (uint8_t)req->InfoClass,
                               flags, req->PatternLength ? pattern : NULL, req->OutputLength, reply, &n);
    *replyLen = n;
    return (LONG)st;
}

static LONG DoWrite(const BYTE *payload, DWORD length, BYTE *reply, DWORD *replyLen)
{
    const SMB2RDR_WRITE_REQ *req = (const SMB2RDR_WRITE_REQ *)payload;
    OPENFILE *f;
    uint32_t n = 0, st;

    if (length < sizeof(*req) || req->Length > SMB2RDR_MAX_IO || req->Length > length - sizeof(*req))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    f = FindFile(req->FileHandle);
    if (!f)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    st = Smb2Write(f->Tree->Connection->Conn, f->Tree->TreeId, &f->FileId, req->Offset, payload + sizeof(*req),
                   req->Length, &n);
    *(ULONG *)reply = n;
    *replyLen = sizeof(ULONG);
    return (LONG)st;
}

static LONG DoSetInfo(const BYTE *payload, DWORD length)
{
    const SMB2RDR_SETINFO_REQ *req = (const SMB2RDR_SETINFO_REQ *)payload;
    OPENFILE *f;
    DWORD want;

    if (length < sizeof(*req) || req->BufferLength > length - sizeof(*req))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    /* Only the classes the redirector sends, each with its exact MS-FSCC size */
    switch (req->InfoClass)
    {
        case SMB2_FILE_BASIC_INFORMATION:
            want = 40;
            break;
        case SMB2_FILE_RENAME_INFORMATION:
            if (Smb2ValidateRenameInfo(payload + sizeof(*req), req->BufferLength) != SMB2_STATUS_SUCCESS)
                return (LONG)SMB2_STATUS_INVALID_PARAMETER;
            want = req->BufferLength;
            break;
        case SMB2_FILE_DISPOSITION_INFORMATION:
            want = 1;
            break;
        case SMB2_FILE_ALLOCATION_INFORMATION:
        case SMB2_FILE_END_OF_FILE_INFORMATION:
            want = 8;
            break;
        default:
            return ST_NOT_SUPPORTED;
    }
    if (req->BufferLength != want)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    f = FindFile(req->FileHandle);
    if (!f)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    return (LONG)Smb2SetInfo(f->Tree->Connection->Conn, f->Tree->TreeId, &f->FileId, (uint8_t)req->InfoClass,
                             payload + sizeof(*req), req->BufferLength);
}

static LONG DoFlush(const BYTE *payload, DWORD length)
{
    const SMB2RDR_HANDLE_REQ *req = (const SMB2RDR_HANDLE_REQ *)payload;
    OPENFILE *f;

    if (length < sizeof(*req))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    f = FindFile(req->Handle);
    if (!f)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    return (LONG)Smb2Flush(f->Tree->Connection->Conn, f->Tree->TreeId, &f->FileId);
}

/* A lock the server holds until the range is free: its own thread answers the upcall when the server does */
typedef struct _LOCKWAIT
{
    struct _LOCKWAIT *Next;
    unsigned long long Id;
    SMB2_CONN *Conn;
    uint32_t TreeId;
    SMB2_FILE_ID FileId;
    uint64_t Offset;
    uint64_t Length;
    uint32_t Flags;
    uint32_t Filter;
    uint32_t OutLength;
    int Notify;
    SMB2_OP Op;
} LOCKWAIT;

static CRITICAL_SECTION g_WaitLock;
static LOCKWAIT *g_Waits;
static volatile LONG g_WaitThreads;
static CRITICAL_SECTION g_ReplyLock;
static HANDLE g_ReplyDev = INVALID_HANDLE_VALUE;

static HANDLE OpenDevice(void);

static void SendReply(unsigned long long id, LONG status, const void *data, DWORD dataLength)
{
    SMB2RDR_DOWNCALL *down;
    DWORD n;

    down = (SMB2RDR_DOWNCALL *)malloc(sizeof(*down) + dataLength);
    if (!down)
        return;
    down->Id = id;
    down->Status = status;
    down->Length = dataLength;
    if (dataLength)
        memcpy(down + 1, data, dataLength);
    EnterCriticalSection(&g_ReplyLock);
    if (g_ReplyDev == INVALID_HANDLE_VALUE)
        g_ReplyDev = OpenDevice();
    if (g_ReplyDev == INVALID_HANDLE_VALUE ||
        !Ioctl(g_ReplyDev, IOCTL_SMB2RDR_PUTREPLY, down, (DWORD)sizeof(*down) + dataLength, NULL, 0, &n))
        fprintf(stderr, "PUTREPLY (wait) failed: %lu\n", GetLastError());
    LeaveCriticalSection(&g_ReplyLock);
    free(down);
}

static DWORD WINAPI LockWaitThread(LPVOID param)
{
    LOCKWAIT *w = (LOCKWAIT *)param, **link;
    uint32_t st, got = 0;
    uint8_t *data = NULL;

    if (w->Notify)
    {
        data = (uint8_t *)malloc(w->OutLength);
        st = data ? Smb2ChangeNotify(w->Conn, w->TreeId, &w->FileId, w->Filter, (w->Flags & SMB2RDR_NOTIFY_WATCH_TREE) != 0, w->OutLength, data, &got,
                                     &w->Op)
                  : SMB2_STATUS_INSUFFICIENT_RESOURCES;
    }
    else
    {
        st = Smb2LockWait(w->Conn, w->TreeId, &w->FileId, w->Offset, w->Length, w->Flags, &w->Op);
    }

    EnterCriticalSection(&g_WaitLock);
    for (link = &g_Waits; *link && *link != w; link = &(*link)->Next)
        ;
    if (*link)
        *link = w->Next;
    LeaveCriticalSection(&g_WaitLock);
    SendReply(w->Id, (LONG)st, data, got);
    free(data);
    free(w);
    InterlockedDecrement(&g_WaitThreads);
    return 0;
}

static LONG StartWait(LOCKWAIT *w)
{
    HANDLE th;

    Smb2OpInit(&w->Op, w->Conn);
    EnterCriticalSection(&g_WaitLock);
    w->Next = g_Waits;
    g_Waits = w;
    InterlockedIncrement(&g_WaitThreads);
    LeaveCriticalSection(&g_WaitLock);
    th = CreateThread(NULL, 0, LockWaitThread, w, 0, NULL);
    if (!th)
    {
        LOCKWAIT **link;

        EnterCriticalSection(&g_WaitLock);
        for (link = &g_Waits; *link && *link != w; link = &(*link)->Next)
            ;
        if (*link)
            *link = w->Next;
        LeaveCriticalSection(&g_WaitLock);
        InterlockedDecrement(&g_WaitThreads);
        free(w);
        return (LONG)SMB2_STATUS_INSUFFICIENT_RESOURCES;
    }
    CloseHandle(th);
    return 0x7FFFFFFF;
}

static LONG DoLockWait(const SMB2RDR_LOCK_REQ *req, unsigned long long id, uint32_t flags, OPENFILE *f)
{
    LOCKWAIT *w;

    if (Smb2ValidateLockRange(req->Offset, req->Length, flags) != SMB2_STATUS_SUCCESS)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    w = (LOCKWAIT *)calloc(1, sizeof(*w));
    if (!w)
        return (LONG)SMB2_STATUS_INSUFFICIENT_RESOURCES;
    w->Id = id;
    w->Conn = f->Tree->Connection->Conn;
    w->TreeId = f->Tree->TreeId;
    w->FileId = f->FileId;
    w->Offset = req->Offset;
    w->Length = req->Length;
    w->Flags = flags;
    return StartWait(w);
}

static LONG DoNotify(const BYTE *payload, DWORD length, unsigned long long id)
{
    const SMB2RDR_NOTIFY_REQ *req = (const SMB2RDR_NOTIFY_REQ *)payload;
    OPENFILE *f;
    LOCKWAIT *w;

    if (length != sizeof(*req) || req->OutputLength == 0 || req->OutputLength > SMB2RDR_MAX_IO ||
        (req->Flags & ~(unsigned long)SMB2RDR_NOTIFY_WATCH_TREE))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    f = FindFile(req->FileHandle);
    if (!f)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    w = (LOCKWAIT *)calloc(1, sizeof(*w));
    if (!w)
        return (LONG)SMB2_STATUS_INSUFFICIENT_RESOURCES;
    w->Id = id;
    w->Notify = 1;
    w->Conn = f->Tree->Connection->Conn;
    w->TreeId = f->Tree->TreeId;
    w->FileId = f->FileId;
    w->Filter = req->CompletionFilter;
    w->OutLength = req->OutputLength;
    w->Flags = req->Flags;
    return StartWait(w);
}

static LONG DoCancel(const BYTE *payload, DWORD length)
{
    const SMB2RDR_CANCEL_REQ *req = (const SMB2RDR_CANCEL_REQ *)payload;
    LOCKWAIT *w;

    if (length != sizeof(*req))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    EnterCriticalSection(&g_WaitLock);
    for (w = g_Waits; w && w->Id != req->TargetId; w = w->Next)
        ;
    if (w)
        Smb2OpCancel(&w->Op);
    LeaveCriticalSection(&g_WaitLock);
    return 0;
}

static void DrainWaits(SMB2_CONN *conn, uint32_t treeId, int anyTree)
{
    LOCKWAIT *w;
    DWORD i;
    int pending;

    for (i = 0; i < 600; i++)
    {
        pending = 0;
        EnterCriticalSection(&g_WaitLock);
        for (w = g_Waits; w; w = w->Next)
        {
            if (w->Conn == conn && (anyTree || w->TreeId == treeId))
            {
                pending = 1;
                Smb2OpCancel(&w->Op);
            }
        }
        LeaveCriticalSection(&g_WaitLock);
        if (!pending)
            return;
        Sleep(50);
    }
    fprintf(stderr, "smb2d: waits on a closing connection did not drain\n");
}

static void CancelAllWaits(void)
{
    LOCKWAIT *w;
    DWORD i;

    EnterCriticalSection(&g_WaitLock);
    for (w = g_Waits; w; w = w->Next)
        Smb2OpCancel(&w->Op);
    LeaveCriticalSection(&g_WaitLock);
    for (i = 0; i < 100 && g_WaitThreads; i++)
        Sleep(50);
}

/* Returns DEFERRED (0x7FFFFFFF) when a thread will answer the upcall itself */
static LONG DoLock(const BYTE *payload, DWORD length, unsigned long long id)
{
    const SMB2RDR_LOCK_REQ *req = (const SMB2RDR_LOCK_REQ *)payload;
    OPENFILE *f;
    uint32_t flags;
    int wait;

    if (length != sizeof(*req))
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    wait = (req->Flags & SMB2RDR_LOCK_WAIT) != 0;
    switch (req->Flags & ~SMB2RDR_LOCK_WAIT)
    {
        case SMB2RDR_LOCK_SHARED:
            flags = SMB2_LOCKFLAG_SHARED;
            break;
        case SMB2RDR_LOCK_EXCLUSIVE:
            flags = SMB2_LOCKFLAG_EXCLUSIVE;
            break;
        case SMB2RDR_LOCK_UNLOCK:
            if (wait)
                return (LONG)SMB2_STATUS_INVALID_PARAMETER;
            flags = SMB2_LOCKFLAG_UNLOCK;
            break;
        default:
            return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    }
    f = FindFile(req->FileHandle);
    if (!f)
        return (LONG)SMB2_STATUS_INVALID_PARAMETER;
    if (wait)
        return DoLockWait(req, id, flags, f);
    return (LONG)Smb2Lock(f->Tree->Connection->Conn, f->Tree->TreeId, &f->FileId, req->Offset, req->Length, flags);
}

static void Serve(HANDLE dev)
{
    static BYTE reqbuf[sizeof(SMB2RDR_UPCALL) + SMB2RDR_MAX_PAYLOAD];
    static BYTE repbuf[sizeof(SMB2RDR_DOWNCALL) + SMB2RDR_MAX_PAYLOAD];

    while (!g_Stop)
    {
        SMB2RDR_UPCALL *up = (SMB2RDR_UPCALL *)reqbuf;
        SMB2RDR_DOWNCALL *down = (SMB2RDR_DOWNCALL *)repbuf;
        DWORD got = 0, replyLen = 0;
        LONG status;

        if (!Ioctl(dev, IOCTL_SMB2RDR_GETREQ, NULL, 0, reqbuf, sizeof(reqbuf), &got))
        {
            if (g_Stop)
                break;
            fprintf(stderr, "GETREQ failed: %lu\n", GetLastError());
            Sleep(500);
            continue;
        }
        if (got < sizeof(*up))
            continue;
        if (up->Length > got - sizeof(*up))
        {
            if (up->TokenHandle)
                CloseHandle((HANDLE)(ULONG_PTR)up->TokenHandle);
            up->TokenHandle = 0;
            continue;
        }

        {
            FILE *tf = fopen("C:\\smb2d-trace.txt", "a");
            if (tf)
            {
                fprintf(tf, "recv op %lu id %I64u len %lu\n", (unsigned long)up->Opcode,
                        (unsigned long long)up->Id, (unsigned long)up->Length);
                fclose(tf);
            }
        }
        switch (up->Opcode)
        {
            case SMB2RDR_UP_PING:
                status = ST_SUCCESS;
                memcpy(repbuf + sizeof(*down), reqbuf + sizeof(*up), up->Length);
                replyLen = up->Length;
                break;
            case SMB2RDR_UP_CONNECT:
                status = DoConnect(reqbuf + sizeof(*up), up->Length);
                break;
            case SMB2RDR_UP_TREE_CONNECT:
                status = DoTreeConnect(reqbuf + sizeof(*up), up->Length, (HANDLE)(ULONG_PTR)up->TokenHandle,
                                       repbuf + sizeof(*down), &replyLen);
                break;
            case SMB2RDR_UP_TREE_DISCONNECT:
                status = DoTreeDisconnect(reqbuf + sizeof(*up), up->Length);
                break;
            case SMB2RDR_UP_OPEN:
                status = DoOpen(reqbuf + sizeof(*up), up->Length, repbuf + sizeof(*down), &replyLen);
                break;
            case SMB2RDR_UP_CLOSE:
                status = DoClose(reqbuf + sizeof(*up), up->Length);
                break;
            case SMB2RDR_UP_READ:
                status = DoRead(reqbuf + sizeof(*up), up->Length, repbuf + sizeof(*down), &replyLen);
                break;
            case SMB2RDR_UP_WRITE:
                status = DoWrite(reqbuf + sizeof(*up), up->Length, repbuf + sizeof(*down), &replyLen);
                break;
            case SMB2RDR_UP_SETINFO:
                status = DoSetInfo(reqbuf + sizeof(*up), up->Length);
                break;
            case SMB2RDR_UP_FLUSH:
                status = DoFlush(reqbuf + sizeof(*up), up->Length);
                break;
            case SMB2RDR_UP_LOCK:
                status = DoLock(reqbuf + sizeof(*up), up->Length, up->Id);
                break;
            case SMB2RDR_UP_NOTIFY:
                status = DoNotify(reqbuf + sizeof(*up), up->Length, up->Id);
                break;
            case SMB2RDR_UP_CANCEL:
                status = DoCancel(reqbuf + sizeof(*up), up->Length);
                break;
            case SMB2RDR_UP_QUERYDIR:
                status = DoQueryDir(reqbuf + sizeof(*up), up->Length, repbuf + sizeof(*down), &replyLen);
                break;
            default:
                status = ST_NOT_SUPPORTED;
                break;
        }

        {
            FILE *tf = fopen("C:\\smb2d-trace.txt", "a");
            if (tf)
            {
                fprintf(tf, "op %lu id %I64u len %lu -> status %08lx reply %lu\n", (unsigned long)up->Opcode,
                        (unsigned long long)up->Id, (unsigned long)up->Length, (unsigned long)status, (unsigned long)replyLen);
                fclose(tf);
            }
        }
        if (up->TokenHandle)
        {
            CloseHandle((HANDLE)(ULONG_PTR)up->TokenHandle);
            up->TokenHandle = 0;
        }
        if (status == 0x7FFFFFFF)
            continue;                   /* a lock wait: its thread answers */
        down->Id = up->Id;
        down->Status = status;
        down->Length = replyLen;
        if (!Ioctl(dev, IOCTL_SMB2RDR_PUTREPLY, repbuf, (DWORD)sizeof(*down) + replyLen, NULL, 0, NULL))
            fprintf(stderr, "PUTREPLY failed: %lu\n", GetLastError());
    }
}

/* ---------------- start-up, console and service modes ---------------- */

#define SERVICE_NAME    L"smb2d"
#define DRIVER_NAME     L"smb2rdr"

static SERVICE_STATUS_HANDLE g_StatusHandle;
static SERVICE_STATUS g_ServiceStatus;

static void LoadIdentity(void)
{
    if (GetEnvironmentVariableW(L"SMB2D_USER", g_User, 256) > 0)
    {
        g_HaveUser = 1;
        GetEnvironmentVariableW(L"SMB2D_DOMAIN", g_Domain, 256);
        GetEnvironmentVariableW(L"SMB2D_PASSWORD", g_Password, 256);
    }
}

/* Start the kernel driver service if the device is not there yet */
static void EnsureDriverStarted(void)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), svc;

    if (!scm)
        return;
    svc = OpenServiceW(scm, DRIVER_NAME, SERVICE_START | SERVICE_QUERY_STATUS);
    if (svc)
    {
        if (!StartServiceW(svc, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
            fprintf(stderr, "cannot start the %ls driver service: %lu\n", DRIVER_NAME, GetLastError());
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

static HANDLE OpenDevice(void)
{
    return CreateFileW(SMB2RDR_USER_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

/* Wake the serving thread and shut the redirector down. A second handle is needed: the first one is
 * busy inside the blocking GETREQ and a synchronous handle serializes its requests. */
static void RequestStop(void)
{
    HANDLE ctl;
    ULONG force = 1;

    InterlockedExchange(&g_Stop, 1);
    ctl = OpenDevice();
    if (ctl != INVALID_HANDLE_VALUE)
    {
        Ioctl(ctl, IOCTL_SMB2RDR_STOP, &force, sizeof(force), NULL, 0, NULL);
        CloseHandle(ctl);
    }
}

/* Runs until stopped. Returns 0 on a clean run. */
static int RunDaemon(void)
{
    ULONG version = SMB2RDR_PROTOCOL_VERSION;
    HANDLE dev;
    int tries;

    LoadIdentity();
    InitializeCriticalSection(&g_WaitLock);
    InitializeCriticalSection(&g_ReplyLock);
    dev = OpenDevice();
    if (dev == INVALID_HANDLE_VALUE)
    {
        EnsureDriverStarted();
        for (tries = 0; tries < 20 && dev == INVALID_HANDLE_VALUE; tries++)
        {
            Sleep(500);
            dev = OpenDevice();
        }
    }
    if (dev == INVALID_HANDLE_VALUE)
    {
        fprintf(stderr, "cannot open the smb2rdr device: %lu\n", GetLastError());
        return 1;
    }
    if (!Ioctl(dev, IOCTL_SMB2RDR_START, &version, sizeof(version), NULL, 0, NULL))
    {
        fprintf(stderr, "start failed: %lu\n", GetLastError());
        CloseHandle(dev);
        return 1;
    }
    printf("smb2d: redirector started, serving requests\n");
    Serve(dev);
    CancelAllWaits();
    CloseHandle(dev);
    if (g_ReplyDev != INVALID_HANDLE_VALUE)
        CloseHandle(g_ReplyDev);
    return 0;
}

static BOOL WINAPI CtrlHandler(DWORD type)
{
    (void)type;
    RequestStop();
    return TRUE;
}

static void SetServiceState(DWORD state)
{
    g_ServiceStatus.dwCurrentState = state;
    g_ServiceStatus.dwControlsAccepted = (state == SERVICE_RUNNING) ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    SetServiceStatus(g_StatusHandle, &g_ServiceStatus);
}

static DWORD WINAPI ServiceHandler(DWORD control, DWORD eventType, LPVOID eventData, LPVOID context)
{
    (void)eventType; (void)eventData; (void)context;
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN)
    {
        SetServiceState(SERVICE_STOP_PENDING);
        RequestStop();
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_INTERROGATE)
    {
        SetServiceStatus(g_StatusHandle, &g_ServiceStatus);
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

static void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    int rc;

    (void)argc; (void)argv;
    g_StatusHandle = RegisterServiceCtrlHandlerExW(SERVICE_NAME, ServiceHandler, NULL);
    if (!g_StatusHandle)
        return;
    g_ServiceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    SetServiceState(SERVICE_START_PENDING);
    SetServiceState(SERVICE_RUNNING);
    rc = RunDaemon();
    g_ServiceStatus.dwWin32ExitCode = rc ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    g_ServiceStatus.dwServiceSpecificExitCode = (DWORD)rc;
    SetServiceState(SERVICE_STOPPED);
}

/* smb2d.exe -console runs in the foreground; with no argument it is the service process. */
int main(int argc, char **argv)
{
    static SERVICE_TABLE_ENTRYW table[] = {{(LPWSTR)SERVICE_NAME, ServiceMain}, {NULL, NULL}};

    if (argc > 1 && !strcmp(argv[1], "-console"))
    {
        SetConsoleCtrlHandler(CtrlHandler, TRUE);
        return RunDaemon();
    }
    if (!StartServiceCtrlDispatcherW(table))
    {
        if (GetLastError() == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT)
        {
            /* started from a console without arguments */
            SetConsoleCtrlHandler(CtrlHandler, TRUE);
            return RunDaemon();
        }
        return 1;
    }
    return 0;
}
