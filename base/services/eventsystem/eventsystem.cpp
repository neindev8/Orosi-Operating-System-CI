/*
 * PROJECT:     LiberNT COM+ Event System service
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     EventSystem service hosted by svchost (es.dll): transient subscription store and event fan-out
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */
#include "../svchostsvc.hpp"

#include <rpc.h>
#include <objbase.h>
#include <oleauto.h>
#include <sddl.h>
#include <esrpc_s.h>

#define ES_MAX_SUBSCRIPTIONS 512
#define ES_MAX_PER_OWNER 64
#define ES_MAX_OBJECT 65536
#define ES_MAX_ARGS 16
#define ES_ID_CHARS 64
#define ES_SID_CHARS 184
#define ES_FLAG_ENABLED 1
#define ES_FLAG_PERUSER 2

#ifndef EVENT_S_NOSUBSCRIBERS
#define EVENT_S_SOME_SUBSCRIBERS_FAILED _HRESULT_TYPEDEF_(0x00040200L)
#define EVENT_S_NOSUBSCRIBERS _HRESULT_TYPEDEF_(0x00040202L)
#define EVENT_E_ALL_SUBSCRIBERS_FAILED _HRESULT_TYPEDEF_(0x80040201L)
#endif

struct Subscription
{
    Subscription *Next;
    WCHAR Id[ES_ID_CHARS];
    WCHAR EventClass[ES_ID_CHARS];
    WCHAR Owner[ES_SID_CHARS];
    DWORD Flags;
    DWORD ObjectSize;
    BYTE *Object;
    PWSTR Name;
    PWSTR Publisher;
    PWSTR Method;
    PWSTR SubscriberClsid;
    PWSTR Description;
    PWSTR Machine;
    PWSTR InterfaceId;
};

static SvchostService g_Service;
static CRITICAL_SECTION g_Lock;
static BOOL g_LockReady = FALSE;
static Subscription *g_Subscriptions = NULL;
static DWORD g_SubscriptionCount = 0;

extern "C" void * __RPC_USER midl_user_allocate(SIZE_T Length)
{
    return HeapAlloc(GetProcessHeap(), 0, Length);
}

extern "C" void __RPC_USER midl_user_free(void *Pointer)
{
    HeapFree(GetProcessHeap(), 0, Pointer);
}

static BOOL ShortText(PCWSTR Text)
{
    return Text != NULL && Text[0] != L'\0' && lstrlenW(Text) < ES_ID_CHARS;
}

/* Enabled Administrators membership of the impersonated caller; a filtered Medium token does not count */
static PSID AdminSid()
{
    static BYTE Sid[SECURITY_MAX_SID_SIZE];
    static BOOL Ready = FALSE;
    DWORD Size = sizeof(Sid);

    if (!Ready && CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, Sid, &Size))
        Ready = TRUE;
    return Ready ? Sid : NULL;
}

/* Identifies the RPC caller; a failure to impersonate counts as no caller at all */
static BOOL GetCaller(handle_t Binding, PWSTR Sid, DWORD SidChars, BOOL *IsSystem, BOOL *IsAdmin)
{
    BYTE User[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    BYTE System[SECURITY_MAX_SID_SIZE];
    DWORD Size = sizeof(System);
    DWORD Returned;
    HANDLE Token = NULL;
    PWSTR Text = NULL;
    BOOL Result = FALSE;

    *IsSystem = FALSE;
    *IsAdmin = FALSE;
    if (RpcImpersonateClient(Binding) != RPC_S_OK)
        return FALSE;

    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token))
    {
        PSID TokenSid;

        if (GetTokenInformation(Token, TokenUser, User, sizeof(User), &Returned) &&
            ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(User)->User.Sid, &Text))
        {
            TokenSid = reinterpret_cast<TOKEN_USER *>(User)->User.Sid;
            if (static_cast<DWORD>(lstrlenW(Text)) < SidChars)
            {
                lstrcpynW(Sid, Text, SidChars);
                if (CreateWellKnownSid(WinLocalSystemSid, NULL, System, &Size))
                    *IsSystem = EqualSid(TokenSid, System);
                if (!CheckTokenMembership(NULL, AdminSid(), IsAdmin))
                    *IsAdmin = FALSE;
                Result = TRUE;
            }
            LocalFree(Text);
        }
        CloseHandle(Token);
    }

    RpcRevertToSelf();
    return Result;
}

static PWSTR DuplicateOptional(PCWSTR Text)
{
    PWSTR Copy;
    SIZE_T Bytes;

    if (Text == NULL)
        return NULL;
    Bytes = (lstrlenW(Text) + 1) * sizeof(WCHAR);
    Copy = static_cast<PWSTR>(HeapAlloc(GetProcessHeap(), 0, Bytes));
    if (Copy != NULL)
        CopyMemory(Copy, Text, Bytes);
    return Copy;
}

static VOID FreeSubscription(Subscription *Sub)
{
    HeapFree(GetProcessHeap(), 0, Sub->Name);
    HeapFree(GetProcessHeap(), 0, Sub->Publisher);
    HeapFree(GetProcessHeap(), 0, Sub->Method);
    HeapFree(GetProcessHeap(), 0, Sub->SubscriberClsid);
    HeapFree(GetProcessHeap(), 0, Sub->Description);
    HeapFree(GetProcessHeap(), 0, Sub->Machine);
    HeapFree(GetProcessHeap(), 0, Sub->InterfaceId);
    HeapFree(GetProcessHeap(), 0, Sub->Object);
    HeapFree(GetProcessHeap(), 0, Sub);
}

#define ES_OBJREF_SIGNATURE 0x574F454D
#define ES_OBJREF_STANDARD 1
#define ES_OBJREF_MIN_SIZE 68

static BOOL IsStandardObjref(const BYTE *Object, DWORD Size)
{
    DWORD Signature;
    DWORD Flags;

    if (Size < ES_OBJREF_MIN_SIZE)
        return FALSE;
    CopyMemory(&Signature, Object, sizeof(Signature));
    CopyMemory(&Flags, Object + sizeof(Signature), sizeof(Flags));
    return Signature == ES_OBJREF_SIGNATURE && Flags == ES_OBJREF_STANDARD;
}

extern "C" DWORD __stdcall Server_EsrStoreSubscription(handle_t Binding, ES_SUB_INFO *Info)
{
    PCWSTR SubscriptionId = Info != NULL ? Info->pszId : NULL;
    PCWSTR EventClassId = Info != NULL ? Info->pszEventClass : NULL;
    DWORD Flags = Info != NULL ? Info->dwFlags : 0;
    DWORD ObjectSize = Info != NULL ? Info->cbObject : 0;
    const BYTE *Object = Info != NULL ? Info->pObject : NULL;
    WCHAR Owner[ES_SID_CHARS];
    BOOL IsSystem;
    BOOL IsAdmin;
    Subscription *Sub;
    Subscription **Link;
    DWORD OwnerCount = 0;

    if (Info == NULL || !ShortText(SubscriptionId) || !ShortText(EventClassId) || ObjectSize == 0 || ObjectSize > ES_MAX_OBJECT ||
        Object == NULL)
        return ERROR_INVALID_PARAMETER;

    /* Only a standard marshaled interface pointer is kept: custom and handler OBJREFs would load a caller-chosen unmarshaler here */
    if (!IsStandardObjref(Object, ObjectSize))
        return ERROR_INVALID_PARAMETER;

    if (!GetCaller(Binding, Owner, ES_SID_CHARS, &IsSystem, &IsAdmin))
        return ERROR_ACCESS_DENIED;

    /* Only the system and elevated administrators may keep a subscription that is not per user */
    if ((Flags & ES_FLAG_PERUSER) == 0 && !IsSystem && !IsAdmin)
        return ERROR_ACCESS_DENIED;

    Sub = static_cast<Subscription *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Subscription)));
    if (Sub == NULL)
        return ERROR_OUTOFMEMORY;

    Sub->Object = static_cast<BYTE *>(HeapAlloc(GetProcessHeap(), 0, ObjectSize));
    if (Sub->Object == NULL)
    {
        HeapFree(GetProcessHeap(), 0, Sub);
        return ERROR_OUTOFMEMORY;
    }
    CopyMemory(Sub->Object, Object, ObjectSize);
    Sub->ObjectSize = ObjectSize;
    Sub->Flags = Flags & (ES_FLAG_ENABLED | ES_FLAG_PERUSER);
    lstrcpynW(Sub->Id, SubscriptionId, ES_ID_CHARS);
    lstrcpynW(Sub->EventClass, EventClassId, ES_ID_CHARS);
    lstrcpynW(Sub->Owner, Owner, ES_SID_CHARS);
    Sub->Name = DuplicateOptional(Info->pszName);
    Sub->Publisher = DuplicateOptional(Info->pszPublisher);
    Sub->Method = DuplicateOptional(Info->pszMethod);
    Sub->SubscriberClsid = DuplicateOptional(Info->pszSubscriberClsid);
    Sub->Description = DuplicateOptional(Info->pszDescription);
    Sub->Machine = DuplicateOptional(Info->pszMachine);
    Sub->InterfaceId = DuplicateOptional(Info->pszInterfaceId);

    EnterCriticalSection(&g_Lock);
    /* An id is unique per owner, so another user cannot take a known id and block the real owner */
    for (Link = &g_Subscriptions; *Link != NULL; Link = &(*Link)->Next)
    {
        if (lstrcmpiW((*Link)->Owner, Sub->Owner) != 0)
            continue;
        OwnerCount++;
        if (lstrcmpiW((*Link)->Id, Sub->Id) == 0)
        {
            LeaveCriticalSection(&g_Lock);
            FreeSubscription(Sub);
            return ERROR_ALREADY_EXISTS;
        }
    }
    if (!IsSystem && OwnerCount >= ES_MAX_PER_OWNER)
    {
        LeaveCriticalSection(&g_Lock);
        FreeSubscription(Sub);
        return ERROR_TOO_MANY_NAMES;
    }
    if (g_SubscriptionCount >= ES_MAX_SUBSCRIPTIONS)
    {
        LeaveCriticalSection(&g_Lock);
        FreeSubscription(Sub);
        return ERROR_TOO_MANY_NAMES;
    }
    *Link = Sub;
    g_SubscriptionCount++;
    LeaveCriticalSection(&g_Lock);
    return ERROR_SUCCESS;
}

extern "C" DWORD __stdcall Server_EsrRemoveSubscription(handle_t Binding, WCHAR *SubscriptionId)
{
    WCHAR Owner[ES_SID_CHARS];
    BOOL IsSystem;
    BOOL IsAdmin;
    Subscription **Link;
    Subscription *Found = NULL;
    DWORD Result = ERROR_NOT_FOUND;

    if (!ShortText(SubscriptionId))
        return ERROR_INVALID_PARAMETER;

    if (!GetCaller(Binding, Owner, ES_SID_CHARS, &IsSystem, &IsAdmin))
        return ERROR_ACCESS_DENIED;

    EnterCriticalSection(&g_Lock);
    for (Link = &g_Subscriptions; *Link != NULL; Link = &(*Link)->Next)
    {
        if (lstrcmpiW((*Link)->Id, SubscriptionId) != 0)
            continue;

        if (IsSystem || IsAdmin || lstrcmpiW((*Link)->Owner, Owner) == 0)
        {
            Found = *Link;
            *Link = Found->Next;
            g_SubscriptionCount--;
            Result = ERROR_SUCCESS;
            break;
        }
        Result = ERROR_ACCESS_DENIED;
    }
    LeaveCriticalSection(&g_Lock);

    if (Found != NULL)
        FreeSubscription(Found);
    return Result;
}

/* A delivery runs on its own thread under a copy of the publisher's token so one dead subscriber cannot hold up the rest */
struct DeliverJob
{
    LONG Refs;
    HANDLE Token;
    HANDLE Done;
    HRESULT Result;
    BOOL Absent;
    BYTE *Object;
    DWORD ObjectSize;
    PWSTR Method;
    DWORD ArgCount;
    ES_FIRE_ARG Args[ES_MAX_ARGS];
};

static VOID ReleaseJob(DeliverJob *Job)
{
    DWORD i;

    if (InterlockedDecrement(&Job->Refs) != 0)
        return;

    for (i = 0; i < Job->ArgCount; i++)
        HeapFree(GetProcessHeap(), 0, Job->Args[i].pszText);
    HeapFree(GetProcessHeap(), 0, Job->Method);
    HeapFree(GetProcessHeap(), 0, Job->Object);
    if (Job->Token != NULL)
        CloseHandle(Job->Token);
    if (Job->Done != NULL)
        CloseHandle(Job->Done);
    HeapFree(GetProcessHeap(), 0, Job);
}

static PWSTR DuplicateText(PCWSTR Text)
{
    PWSTR Copy;
    SIZE_T Bytes = (lstrlenW(Text) + 1) * sizeof(WCHAR);

    Copy = static_cast<PWSTR>(HeapAlloc(GetProcessHeap(), 0, Bytes));
    if (Copy != NULL)
        CopyMemory(Copy, Text, Bytes);
    return Copy;
}

/* Calls one subscriber as the publisher; Absent is set when its interface cannot be marshaled for that identity */
static HRESULT DeliverOne(DeliverJob *Job)
{
    HGLOBAL Memory;
    IStream *Stream = NULL;
    IUnknown *Unknown = NULL;
    IDispatch *Dispatch = NULL;
    VARIANTARG Values[ES_MAX_ARGS];
    DISPPARAMS Params;
    DISPID DispId;
    PWSTR Names[1];
    DWORD i;
    PVOID Locked;
    HRESULT Result;

    Job->Absent = TRUE;
    Memory = GlobalAlloc(GMEM_MOVEABLE, Job->ObjectSize);
    if (Memory == NULL)
        return E_OUTOFMEMORY;
    Locked = GlobalLock(Memory);
    if (Locked == NULL)
    {
        GlobalFree(Memory);
        return E_OUTOFMEMORY;
    }
    CopyMemory(Locked, Job->Object, Job->ObjectSize);
    GlobalUnlock(Memory);

    if (FAILED(CreateStreamOnHGlobal(Memory, TRUE, &Stream)))
    {
        GlobalFree(Memory);
        return E_OUTOFMEMORY;
    }

    Result = CoUnmarshalInterface(Stream, IID_IUnknown, reinterpret_cast<void **>(&Unknown));
    if (FAILED(Result))
    {
        Stream->Release();
        return Result;
    }

    Job->Absent = FALSE;
    Result = Unknown->QueryInterface(IID_IDispatch, reinterpret_cast<void **>(&Dispatch));
    if (SUCCEEDED(Result))
    {
        /* Dynamic cloaking makes the call carry the publisher as an identification token: the sink may authorize it, never act as it */
        Result = CoSetProxyBlanket(Dispatch, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY,
                                   RPC_C_IMP_LEVEL_IDENTIFY, NULL, EOAC_DYNAMIC_CLOAKING);
    }
    if (SUCCEEDED(Result))
    {
        Names[0] = Job->Method;
        Result = Dispatch->GetIDsOfNames(IID_NULL, Names, 1, LOCALE_USER_DEFAULT, &DispId);
    }
    if (SUCCEEDED(Result))
    {
        /* Invoke takes the arguments last to first */
        for (i = 0; i < Job->ArgCount; i++)
        {
            const ES_FIRE_ARG *Arg = &Job->Args[Job->ArgCount - 1 - i];

            VariantInit(&Values[i]);
            if (Arg->dwKind == ES_ARG_TEXT)
            {
                Values[i].vt = VT_BSTR;
                Values[i].bstrVal = SysAllocString(Arg->pszText != NULL ? Arg->pszText : L"");
            }
            else
            {
                Values[i].vt = VT_UI4;
                Values[i].ulVal = Arg->dwNumber;
            }
        }

        Params.rgvarg = Job->ArgCount != 0 ? Values : NULL;
        Params.rgdispidNamedArgs = NULL;
        Params.cArgs = Job->ArgCount;
        Params.cNamedArgs = 0;
        Result = Dispatch->Invoke(DispId, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &Params, NULL, NULL, NULL);

        for (i = 0; i < Job->ArgCount; i++)
            VariantClear(&Values[i]);
    }

    if (Dispatch != NULL)
        Dispatch->Release();
    Unknown->Release();
    Stream->Release();
    return Result;
}

static DWORD WINAPI DeliverThread(PVOID Context)
{
    DeliverJob *Job = static_cast<DeliverJob *>(Context);
    HRESULT Init = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    Job->Result = E_FAIL;
    if (SUCCEEDED(Init))
    {
        if (SetThreadToken(NULL, Job->Token))
        {
            Job->Result = DeliverOne(Job);
            RevertToSelf();
        }
        CoUninitialize();
    }
    SetEvent(Job->Done);
    ReleaseJob(Job);
    return 0;
}

static DeliverJob *NewJob(const Subscription *Sub, HANDLE Token, PCWSTR Method, DWORD ArgCount, const ES_FIRE_ARG *Args)
{
    DeliverJob *Job;
    DWORD i;

    Job = static_cast<DeliverJob *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(DeliverJob)));
    if (Job == NULL)
        return NULL;

    Job->Refs = 2;
    Job->ArgCount = 0;
    Job->Done = CreateEventW(NULL, TRUE, FALSE, NULL);
    Job->Method = DuplicateText(Method);
    Job->Object = static_cast<BYTE *>(HeapAlloc(GetProcessHeap(), 0, Sub->ObjectSize));
    if (Job->Done == NULL || Job->Method == NULL || Job->Object == NULL ||
        !DuplicateTokenEx(Token, TOKEN_QUERY | TOKEN_IMPERSONATE, NULL, SecurityIdentification, TokenImpersonation, &Job->Token))
    {
        Job->Refs = 1;
        ReleaseJob(Job);
        return NULL;
    }
    CopyMemory(Job->Object, Sub->Object, Sub->ObjectSize);
    Job->ObjectSize = Sub->ObjectSize;

    for (i = 0; i < ArgCount; i++)
    {
        Job->Args[i] = Args[i];
        Job->Args[i].pszText = NULL;
        if (Args[i].dwKind == ES_ARG_TEXT && Args[i].pszText != NULL)
        {
            Job->Args[i].pszText = DuplicateText(Args[i].pszText);
            if (Job->Args[i].pszText == NULL)
            {
                Job->ArgCount = i;
                Job->Refs = 1;
                ReleaseJob(Job);
                return NULL;
            }
        }
        Job->ArgCount = i + 1;
    }
    return Job;
}

/* Removes a subscription by id after its subscriber proved unreachable */
static VOID DropSubscription(PCWSTR Id)
{
    Subscription **Link;
    Subscription *Found = NULL;

    EnterCriticalSection(&g_Lock);
    for (Link = &g_Subscriptions; *Link != NULL; Link = &(*Link)->Next)
    {
        if (lstrcmpiW((*Link)->Id, Id) == 0)
        {
            Found = *Link;
            *Link = Found->Next;
            g_SubscriptionCount--;
            break;
        }
    }
    LeaveCriticalSection(&g_Lock);

    if (Found != NULL)
        FreeSubscription(Found);
}

/* Time given to a subscriber before it counts as failed; TODO: take SerialFiringTimeout from the event class catalog */
#define ES_DELIVER_TIMEOUT 30000

/* Returns the aggregate result of the fire as an HRESULT, the way the Win11 event classes report it */
extern "C" DWORD __stdcall Server_EsrFire(handle_t Binding, WCHAR *EventClassId, WCHAR *Method, DWORD ArgCount, ES_FIRE_ARG *Args)
{
    Subscription *Sub;
    Subscription *First = NULL;
    Subscription **Tail = &First;
    HANDLE Token = NULL;
    DWORD Delivered = 0;
    DWORD Failed = 0;
    HRESULT Result = S_OK;

    if (!ShortText(EventClassId) || Method == NULL || Method[0] == L'\0' || ArgCount > ES_MAX_ARGS)
        return HRESULT_FROM_WIN32(ERROR_INVALID_PARAMETER);

    /* Anyone may publish; the receiving process decides what the publisher's identity may reach */
    if (RpcImpersonateClient(Binding) != RPC_S_OK)
        return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_DUPLICATE, TRUE, &Token))
    {
        RpcRevertToSelf();
        return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
    }
    RpcRevertToSelf();

    /* Subscribers are called outside the lock, from private copies */
    EnterCriticalSection(&g_Lock);
    for (Sub = g_Subscriptions; Sub != NULL; Sub = Sub->Next)
    {
        Subscription *Item;

        if ((Sub->Flags & ES_FLAG_ENABLED) == 0 || lstrcmpiW(Sub->EventClass, EventClassId) != 0)
            continue;

        Item = static_cast<Subscription *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Subscription)));
        if (Item == NULL)
            break;
        Item->Object = static_cast<BYTE *>(HeapAlloc(GetProcessHeap(), 0, Sub->ObjectSize));
        if (Item->Object == NULL)
        {
            HeapFree(GetProcessHeap(), 0, Item);
            break;
        }
        CopyMemory(Item->Object, Sub->Object, Sub->ObjectSize);
        Item->ObjectSize = Sub->ObjectSize;
        lstrcpynW(Item->Id, Sub->Id, ES_ID_CHARS);
        *Tail = Item;
        Tail = &Item->Next;
    }
    LeaveCriticalSection(&g_Lock);

    /* Win11 fires serially in subscription order, so a slow subscriber delays the ones after it until the timeout */
    while (First != NULL)
    {
        Subscription *Item = First;
        DeliverJob *Job;
        BOOL Done;

        First = Item->Next;
        Job = NewJob(Item, Token, Method, ArgCount, Args);
        if (Job == NULL)
        {
            FreeSubscription(Item);
            Failed++;
            continue;
        }
        if (!QueueUserWorkItem(DeliverThread, Job, WT_EXECUTELONGFUNCTION))
        {
            ReleaseJob(Job);
            ReleaseJob(Job);
            FreeSubscription(Item);
            Failed++;
            continue;
        }

        Done = WaitForSingleObject(Job->Done, ES_DELIVER_TIMEOUT) == WAIT_OBJECT_0;
        if (!Done)
            Failed++;
        else if (!Job->Absent && FAILED(Job->Result))
            Failed++;
        else if (!Job->Absent)
            Delivered++;

        /* A subscriber whose process is gone is dropped, as Win11 does, so later fires do not pay for it */
        if (Done && (Job->Absent || Job->Result == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE) ||
                     Job->Result == HRESULT_FROM_WIN32(RPC_S_CALL_FAILED_DNE) || Job->Result == RPC_E_DISCONNECTED))
            DropSubscription(Item->Id);

        ReleaseJob(Job);
        FreeSubscription(Item);
    }

    CloseHandle(Token);

    if (Delivered == 0 && Failed == 0)
        Result = EVENT_S_NOSUBSCRIBERS;
    else if (Delivered == 0)
        Result = EVENT_E_ALL_SUBSCRIBERS_FAILED;
    else if (Failed != 0)
        Result = EVENT_S_SOME_SUBSCRIBERS_FAILED;
    return static_cast<DWORD>(Result);
}

/* Copies a service string into RPC memory */
static PWSTR RpcText(PCWSTR Text)
{
    PWSTR Copy;
    SIZE_T Bytes;

    if (Text == NULL)
        return NULL;
    Bytes = (lstrlenW(Text) + 1) * sizeof(WCHAR);
    Copy = static_cast<PWSTR>(midl_user_allocate(Bytes));
    if (Copy != NULL)
        CopyMemory(Copy, Text, Bytes);
    return Copy;
}

static VOID FreeRecord(ES_SUB_INFO *Info)
{
    midl_user_free(Info->pszId);
    midl_user_free(Info->pszEventClass);
    midl_user_free(Info->pszName);
    midl_user_free(Info->pszPublisher);
    midl_user_free(Info->pszMethod);
    midl_user_free(Info->pszSubscriberClsid);
    midl_user_free(Info->pszDescription);
    midl_user_free(Info->pszMachine);
    midl_user_free(Info->pszInterfaceId);
    midl_user_free(Info->pszOwner);
    midl_user_free(Info->pObject);
}

/* Anyone may list subscriptions; what a caller can then do with the subscriber is up to COM */
extern "C" DWORD __stdcall Server_EsrQuerySubscriptions(handle_t Binding, DWORD *Count, ES_SUB_INFO **Records)
{
    ES_SUB_INFO *Out;
    Subscription *Sub;
    DWORD Filled = 0;
    DWORD Result = ERROR_SUCCESS;

    WCHAR Caller[ES_SID_CHARS];
    BOOL IsSystem;
    BOOL IsAdmin;

    *Count = 0;
    *Records = NULL;
    if (!GetCaller(Binding, Caller, ES_SID_CHARS, &IsSystem, &IsAdmin))
        return ERROR_ACCESS_DENIED;

    EnterCriticalSection(&g_Lock);
    Out = static_cast<ES_SUB_INFO *>(midl_user_allocate((g_SubscriptionCount != 0 ? g_SubscriptionCount : 1) * sizeof(ES_SUB_INFO)));
    if (Out == NULL)
    {
        LeaveCriticalSection(&g_Lock);
        return ERROR_OUTOFMEMORY;
    }

    for (Sub = g_Subscriptions; Sub != NULL && Filled < g_SubscriptionCount; Sub = Sub->Next)
    {
        ES_SUB_INFO *Info = &Out[Filled];

        /* Another user's per-user subscription stays private to its owner, system and administrators */
        if ((Sub->Flags & ES_FLAG_PERUSER) != 0 && !IsSystem && !IsAdmin && lstrcmpiW(Sub->Owner, Caller) != 0)
            continue;

        ZeroMemory(Info, sizeof(*Info));
        Info->pszId = RpcText(Sub->Id);
        Info->pszEventClass = RpcText(Sub->EventClass);
        Info->pszName = RpcText(Sub->Name);
        Info->pszPublisher = RpcText(Sub->Publisher);
        Info->pszMethod = RpcText(Sub->Method);
        Info->pszSubscriberClsid = RpcText(Sub->SubscriberClsid);
        Info->pszDescription = RpcText(Sub->Description);
        Info->pszMachine = RpcText(Sub->Machine);
        Info->pszInterfaceId = RpcText(Sub->InterfaceId);
        Info->pszOwner = RpcText(Sub->Owner);
        Info->dwFlags = Sub->Flags;
        Info->cbObject = Sub->ObjectSize;
        Info->pObject = static_cast<BYTE *>(midl_user_allocate(Sub->ObjectSize));
        Filled++;
        if (Info->pszId == NULL || Info->pObject == NULL)
        {
            Result = ERROR_OUTOFMEMORY;
            break;
        }
        CopyMemory(Info->pObject, Sub->Object, Sub->ObjectSize);
    }
    LeaveCriticalSection(&g_Lock);

    if (Result != ERROR_SUCCESS)
    {
        while (Filled != 0)
            FreeRecord(&Out[--Filled]);
        midl_user_free(Out);
        return Result;
    }

    *Count = Filled;
    *Records = Out;
    return ERROR_SUCCESS;
}

static DWORD EsStart(VOID *)
{
    RPC_STATUS Status;
    HRESULT Result;

    Result = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(Result))
        return ERROR_NOT_READY;

    Status = RpcServerUseProtseqEpW(reinterpret_cast<RPC_WSTR>(const_cast<PWSTR>(L"ncalrpc")),
                                    RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
                                    reinterpret_cast<RPC_WSTR>(const_cast<PWSTR>(L"eventsystem")),
                                    NULL);
    if (Status != RPC_S_OK && Status != RPC_S_DUPLICATE_ENDPOINT)
        return Status;

    Status = RpcServerRegisterIfEx(Server_IEventSystemSvc_v1_0_s_ifspec, NULL, NULL, RPC_IF_ALLOW_LOCAL_ONLY,
                                   RPC_C_LISTEN_MAX_CALLS_DEFAULT, NULL);
    if (Status != RPC_S_OK)
        return Status;

    /* The hosting process may already be listening for other services */
    Status = RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, TRUE);
    if (Status != RPC_S_OK && Status != RPC_S_ALREADY_LISTENING)
        return Status;

    return NO_ERROR;
}

static VOID EsStop(VOID *)
{
    Subscription *Sub;

    RpcServerUnregisterIf(Server_IEventSystemSvc_v1_0_s_ifspec, NULL, TRUE);

    EnterCriticalSection(&g_Lock);
    while (g_Subscriptions != NULL)
    {
        Sub = g_Subscriptions;
        g_Subscriptions = Sub->Next;
        FreeSubscription(Sub);
    }
    g_SubscriptionCount = 0;
    LeaveCriticalSection(&g_Lock);

    CoUninitialize();
}

extern "C" VOID WINAPI ServiceMain(DWORD, LPWSTR *)
{
    g_Service.Run(L"EventSystem", EsStart, EsStop, NULL);
}

extern "C" BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD Reason, LPVOID)
{
    if (Reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hInstance);
        InitializeCriticalSection(&g_Lock);
        g_LockReady = TRUE;
    }
    else if (Reason == DLL_PROCESS_DETACH && g_LockReady)
    {
        DeleteCriticalSection(&g_Lock);
    }
    return TRUE;
}
