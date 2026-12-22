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
#define ES_MAX_OBJECT 65536
#define ES_MAX_ARGS 16
#define ES_ID_CHARS 64
#define ES_SID_CHARS 184
#define ES_FLAG_ENABLED 1
#define ES_FLAG_PERUSER 2

struct Subscription
{
    Subscription *Next;
    WCHAR Id[ES_ID_CHARS];
    WCHAR EventClass[ES_ID_CHARS];
    WCHAR Owner[ES_SID_CHARS];
    DWORD Flags;
    DWORD ObjectSize;
    BYTE *Object;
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

/* Identifies the RPC caller; a failure to impersonate counts as no caller at all */
static BOOL GetCaller(handle_t Binding, PWSTR Sid, DWORD SidChars, BOOL *IsSystem)
{
    BYTE User[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    BYTE System[SECURITY_MAX_SID_SIZE];
    DWORD Size = sizeof(System);
    DWORD Returned;
    HANDLE Token = NULL;
    PWSTR Text = NULL;
    BOOL Result = FALSE;

    *IsSystem = FALSE;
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
                Result = TRUE;
            }
            LocalFree(Text);
        }
        CloseHandle(Token);
    }

    RpcRevertToSelf();
    return Result;
}

static VOID FreeSubscription(Subscription *Sub)
{
    HeapFree(GetProcessHeap(), 0, Sub->Object);
    HeapFree(GetProcessHeap(), 0, Sub);
}

extern "C" DWORD __stdcall Server_EsrStoreSubscription(handle_t Binding, WCHAR *SubscriptionId, WCHAR *EventClassId,
                                                WCHAR *Name, DWORD Flags, DWORD ObjectSize, BYTE *Object)
{
    WCHAR Owner[ES_SID_CHARS];
    BOOL IsSystem;
    Subscription *Sub;
    Subscription **Link;

    UNREFERENCED_PARAMETER(Name);

    if (!ShortText(SubscriptionId) || !ShortText(EventClassId) || ObjectSize == 0 || ObjectSize > ES_MAX_OBJECT)
        return ERROR_INVALID_PARAMETER;

    if (!GetCaller(Binding, Owner, ES_SID_CHARS, &IsSystem))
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

    EnterCriticalSection(&g_Lock);
    for (Link = &g_Subscriptions; *Link != NULL; Link = &(*Link)->Next)
    {
        if (lstrcmpiW((*Link)->Id, Sub->Id) == 0)
        {
            LeaveCriticalSection(&g_Lock);
            FreeSubscription(Sub);
            return ERROR_ALREADY_EXISTS;
        }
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
    Subscription **Link;
    Subscription *Found = NULL;
    DWORD Result = ERROR_NOT_FOUND;

    if (!ShortText(SubscriptionId))
        return ERROR_INVALID_PARAMETER;

    if (!GetCaller(Binding, Owner, ES_SID_CHARS, &IsSystem))
        return ERROR_ACCESS_DENIED;

    EnterCriticalSection(&g_Lock);
    for (Link = &g_Subscriptions; *Link != NULL; Link = &(*Link)->Next)
    {
        if (lstrcmpiW((*Link)->Id, SubscriptionId) != 0)
            continue;

        if (IsSystem || lstrcmpiW((*Link)->Owner, Owner) == 0)
        {
            Found = *Link;
            *Link = Found->Next;
            g_SubscriptionCount--;
            Result = ERROR_SUCCESS;
        }
        else
        {
            Result = ERROR_ACCESS_DENIED;
        }
        break;
    }
    LeaveCriticalSection(&g_Lock);

    if (Found != NULL)
        FreeSubscription(Found);
    return Result;
}

/* Calls one subscriber; any failure there only loses that delivery */
static VOID DeliverOne(const BYTE *Object, DWORD ObjectSize, PCWSTR Method, DWORD ArgCount, const ES_FIRE_ARG *Args)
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

    Memory = GlobalAlloc(GMEM_MOVEABLE, ObjectSize);
    if (Memory == NULL)
        return;
    Locked = GlobalLock(Memory);
    if (Locked == NULL)
    {
        GlobalFree(Memory);
        return;
    }
    CopyMemory(Locked, Object, ObjectSize);
    GlobalUnlock(Memory);

    if (FAILED(CreateStreamOnHGlobal(Memory, TRUE, &Stream)))
    {
        GlobalFree(Memory);
        return;
    }

    if (SUCCEEDED(CoUnmarshalInterface(Stream, IID_IUnknown, reinterpret_cast<void **>(&Unknown))) &&
        SUCCEEDED(Unknown->QueryInterface(IID_IDispatch, reinterpret_cast<void **>(&Dispatch))))
    {
        Names[0] = const_cast<PWSTR>(Method);
        if (SUCCEEDED(Dispatch->GetIDsOfNames(IID_NULL, Names, 1, LOCALE_USER_DEFAULT, &DispId)))
        {
            /* Invoke takes the arguments last to first */
            for (i = 0; i < ArgCount; i++)
            {
                const ES_FIRE_ARG *Arg = &Args[ArgCount - 1 - i];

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

            Params.rgvarg = ArgCount != 0 ? Values : NULL;
            Params.rgdispidNamedArgs = NULL;
            Params.cArgs = ArgCount;
            Params.cNamedArgs = 0;
            Dispatch->Invoke(DispId, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &Params, NULL, NULL, NULL);

            for (i = 0; i < ArgCount; i++)
                VariantClear(&Values[i]);
        }
    }

    if (Dispatch != NULL)
        Dispatch->Release();
    if (Unknown != NULL)
        Unknown->Release();
    Stream->Release();
}

extern "C" DWORD __stdcall Server_EsrFire(handle_t Binding, WCHAR *EventClassId, WCHAR *Method, DWORD ArgCount, ES_FIRE_ARG *Args)
{
    WCHAR Owner[ES_SID_CHARS];
    BOOL IsSystem;
    Subscription *Sub;
    Subscription *Copy = NULL;
    Subscription **Tail = &Copy;

    if (!ShortText(EventClassId) || Method == NULL || Method[0] == L'\0' || ArgCount > ES_MAX_ARGS)
        return ERROR_INVALID_PARAMETER;

    /* Only system publishers (SENS) fire for now */
    if (!GetCaller(Binding, Owner, ES_SID_CHARS, &IsSystem) || !IsSystem)
        return ERROR_ACCESS_DENIED;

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
        *Tail = Item;
        Tail = &Item->Next;
    }
    LeaveCriticalSection(&g_Lock);

    while (Copy != NULL)
    {
        Subscription *Item = Copy;

        Copy = Item->Next;
        DeliverOne(Item->Object, Item->ObjectSize, Method, ArgCount, Args);
        FreeSubscription(Item);
    }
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

    Status = RpcServerRegisterIfEx(IEventSystemSvc_v1_0_s_ifspec, NULL, NULL, RPC_IF_ALLOW_LOCAL_ONLY,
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

    RpcServerUnregisterIf(IEventSystemSvc_v1_0_s_ifspec, NULL, TRUE);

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
