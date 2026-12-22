/*
 * PROJECT:     LiberNT System Event Notification service
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     SENS service hosted by svchost (sens.dll)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */
#include "../svchostsvc.hpp"

#include <rpc.h>
#include <objbase.h>
#include <oleauto.h>
#include <sens_s.h>

static SvchostService g_Service;

extern "C" void * __RPC_USER midl_user_allocate(SIZE_T Length)
{
    return HeapAlloc(GetProcessHeap(), 0, Length);
}

extern "C" void __RPC_USER midl_user_free(void *Pointer)
{
    HeapFree(GetProcessHeap(), 0, Pointer);
}

/* Only winlogon, which runs as LocalSystem, may report logon events */
static BOOL CallerIsLocalSystem(handle_t Binding)
{
    BYTE User[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    BYTE System[SECURITY_MAX_SID_SIZE];
    DWORD Size = sizeof(System);
    HANDLE Token = NULL;
    BOOL Result = FALSE;

    if (RpcImpersonateClient(Binding) != RPC_S_OK)
        return FALSE;

    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token))
    {
        DWORD Returned;

        if (GetTokenInformation(Token, TokenUser, User, sizeof(User), &Returned) &&
            CreateWellKnownSid(WinLocalSystemSid, NULL, System, &Size))
        {
            Result = EqualSid(reinterpret_cast<TOKEN_USER *>(User)->User.Sid, System);
        }
        CloseHandle(Token);
    }

    RpcRevertToSelf();
    return Result;
}

/* SENS event classes live in es.dll; fired methods reach subscribers through the EventSystem service */
static const CLSID ClsidSensLogon = {0xD5978630, 0x5B9F, 0x11D1, {0x8D, 0xD2, 0x00, 0xAA, 0x00, 0x4A, 0xBD, 0x5E}};
static const CLSID ClsidSensLogon2 = {0xD5978650, 0x5B9F, 0x11D1, {0x8D, 0xD2, 0x00, 0xAA, 0x00, 0x4A, 0xBD, 0x5E}};

#define SENS_NAME_CHARS 256

struct EventJob
{
    DWORD Event;
    DWORD SessionId;
    WCHAR UserName[SENS_NAME_CHARS];
};

static VOID FireMethod(const CLSID &Class, PCWSTR Method, PCWSTR UserName, BOOL WithSession, DWORD SessionId)
{
    IDispatch *Publisher = NULL;
    VARIANTARG Args[2];
    DISPPARAMS Params;
    DISPID Id;
    PWSTR Names[1];

    if (FAILED(CoCreateInstance(Class, NULL, CLSCTX_INPROC_SERVER, IID_IDispatch, reinterpret_cast<void **>(&Publisher))))
        return;

    Names[0] = const_cast<PWSTR>(Method);
    if (SUCCEEDED(Publisher->GetIDsOfNames(IID_NULL, Names, 1, LOCALE_USER_DEFAULT, &Id)))
    {
        /* Invoke takes the arguments last to first */
        VariantInit(&Args[0]);
        VariantInit(&Args[1]);
        if (WithSession)
        {
            Args[0].vt = VT_UI4;
            Args[0].ulVal = SessionId;
            Args[1].vt = VT_BSTR;
            Args[1].bstrVal = SysAllocString(UserName);
        }
        else
        {
            Args[0].vt = VT_BSTR;
            Args[0].bstrVal = SysAllocString(UserName);
        }

        Params.rgvarg = Args;
        Params.rgdispidNamedArgs = NULL;
        Params.cArgs = WithSession ? 2 : 1;
        Params.cNamedArgs = 0;
        Publisher->Invoke(Id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &Params, NULL, NULL, NULL);

        VariantClear(&Args[0]);
        VariantClear(&Args[1]);
    }
    Publisher->Release();
}

/* Runs on a pool thread so the winlogon hook that reported the event returns at once */
static DWORD WINAPI FireEvent(LPVOID Context)
{
    EventJob *Job = static_cast<EventJob *>(Context);
    BOOL Initialized = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));

    switch (Job->Event)
    {
        case SensEventLogon:
            FireMethod(ClsidSensLogon, L"Logon", Job->UserName, FALSE, 0);
            FireMethod(ClsidSensLogon2, L"Logon", Job->UserName, TRUE, Job->SessionId);
            break;
        case SensEventLogoff:
            FireMethod(ClsidSensLogon, L"Logoff", Job->UserName, FALSE, 0);
            FireMethod(ClsidSensLogon2, L"Logoff", Job->UserName, TRUE, Job->SessionId);
            break;
        case SensEventStartShell:
            FireMethod(ClsidSensLogon, L"StartShell", Job->UserName, FALSE, 0);
            break;
        case SensEventPostShell:
            FireMethod(ClsidSensLogon2, L"PostShell", Job->UserName, TRUE, Job->SessionId);
            break;
        case SensEventLock:
            FireMethod(ClsidSensLogon, L"DisplayLock", Job->UserName, FALSE, 0);
            break;
        case SensEventUnlock:
            FireMethod(ClsidSensLogon, L"DisplayUnlock", Job->UserName, FALSE, 0);
            break;
        case SensEventStartScreenSaver:
            FireMethod(ClsidSensLogon, L"StartScreenSaver", Job->UserName, FALSE, 0);
            break;
        case SensEventStopScreenSaver:
            FireMethod(ClsidSensLogon, L"StopScreenSaver", Job->UserName, FALSE, 0);
            break;
        case SensEventDisconnect:
            FireMethod(ClsidSensLogon2, L"SessionDisconnect", Job->UserName, TRUE, Job->SessionId);
            break;
        case SensEventReconnect:
            FireMethod(ClsidSensLogon2, L"SessionReconnect", Job->UserName, TRUE, Job->SessionId);
            break;
    }

    if (Initialized)
        CoUninitialize();
    HeapFree(GetProcessHeap(), 0, Job);
    return 0;
}

static VOID DispatchEvent(DWORD Event, DWORD SessionId, PCWSTR UserName, PCWSTR)
{
    EventJob *Job = static_cast<EventJob *>(HeapAlloc(GetProcessHeap(), 0, sizeof(EventJob)));

    if (Job == NULL)
        return;

    Job->Event = Event;
    Job->SessionId = SessionId;
    lstrcpynW(Job->UserName, UserName != NULL ? UserName : L"", SENS_NAME_CHARS);

    if (!QueueUserWorkItem(FireEvent, Job, WT_EXECUTELONGFUNCTION))
        HeapFree(GetProcessHeap(), 0, Job);
}

extern "C" DWORD __stdcall SensrWinlogonEvent(handle_t Binding, DWORD Event, DWORD SessionId, WCHAR *UserName, WCHAR *Domain)
{
    if (Event < SensEventDisconnect || Event > SensEventUnlock)
        return ERROR_INVALID_PARAMETER;

    if (!CallerIsLocalSystem(Binding))
        return ERROR_ACCESS_DENIED;

    DispatchEvent(Event, SessionId, UserName, Domain);
    return ERROR_SUCCESS;
}

static DWORD StartRpc(VOID *)
{
    RPC_STATUS Status;

    Status = RpcServerUseProtseqEpW(reinterpret_cast<RPC_WSTR>(const_cast<PWSTR>(L"ncalrpc")),
                                    RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
                                    reinterpret_cast<RPC_WSTR>(const_cast<PWSTR>(L"senslogon")),
                                    NULL);
    if (Status != RPC_S_OK && Status != RPC_S_DUPLICATE_ENDPOINT)
        return Status;

    Status = RpcServerRegisterIfEx(ISensWinlogon_v1_0_s_ifspec, NULL, NULL, RPC_IF_ALLOW_LOCAL_ONLY,
                                   RPC_C_LISTEN_MAX_CALLS_DEFAULT, NULL);
    if (Status != RPC_S_OK)
        return Status;

    /* The hosting process may already be listening for other services */
    Status = RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, TRUE);
    if (Status != RPC_S_OK && Status != RPC_S_ALREADY_LISTENING)
        return Status;

    return NO_ERROR;
}

static VOID StopRpc(VOID *)
{
    RpcServerUnregisterIf(ISensWinlogon_v1_0_s_ifspec, NULL, TRUE);
}

extern "C" VOID WINAPI ServiceMain(DWORD, LPWSTR *)
{
    g_Service.Run(L"SENS", StartRpc, StopRpc, NULL);
}

extern "C" BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD Reason, LPVOID)
{
    if (Reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(hInstance);
    return TRUE;
}
