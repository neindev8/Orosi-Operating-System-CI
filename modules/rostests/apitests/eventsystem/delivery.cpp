/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Event System end to end: store, query, fire, deliver and remove a transient subscription
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <objbase.h>
#include <oleauto.h>

#define EVENT_S_SOME_SUBSCRIBERS_FAILED_ES ((HRESULT)0x00040200L)
#define EVENT_S_NOSUBSCRIBERS_ES ((HRESULT)0x00040202L)
#define EVENT_E_QUERY_SYNTAX_ES ((HRESULT)0x80040203L)
#define EVENT_E_QUERY_FIELD_ES ((HRESULT)0x80040204L)

static const CLSID CLSID_TestEventSystem = {0x4E14FBA2, 0x2E22, 0x11D1, {0x99, 0x64, 0x00, 0xC0, 0x4F, 0xBB, 0xB3, 0x45}};
static const CLSID CLSID_TestSubscription = {0x7542E960, 0x79C7, 0x11D1, {0x88, 0xF9, 0x00, 0x80, 0xC7, 0xD7, 0x71, 0xBF}};
static const CLSID CLSID_TestSensLogon = {0xD5978630, 0x5B9F, 0x11D1, {0x8D, 0xD2, 0x00, 0xAA, 0x00, 0x4A, 0xBD, 0x5E}};

/* ISensLogon method ids, in the order of the Win11 type library */
static const WCHAR *const LogonNames[] = {L"Logon", L"Logoff", L"StartShell", L"DisplayLock", L"DisplayUnlock",
                                          L"StartScreenSaver", L"StopScreenSaver"};

/* A subscriber that records the last call: the method id, the user name and how many calls arrived */
class Sink : public IDispatch
{
public:
    Sink() : m_Refs(1), m_Calls(0), m_Last(0), m_Level(-1), m_Event(CreateEventW(NULL, FALSE, FALSE, NULL))
    {
        m_User[0] = L'\0';
    }
    ~Sink() { CloseHandle(m_Event); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out)
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IDispatch))
        {
            *Out = static_cast<IDispatch *>(this);
            AddRef();
            return S_OK;
        }
        *Out = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&m_Refs); }
    STDMETHODIMP_(ULONG) Release() { return InterlockedDecrement(&m_Refs); }
    STDMETHODIMP GetTypeInfoCount(UINT *Count) { *Count = 0; return S_OK; }
    STDMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo **) { return E_NOTIMPL; }
    STDMETHODIMP GetIDsOfNames(REFIID, LPOLESTR *Names, UINT Count, LCID, DISPID *Ids)
    {
        DWORD i;

        if (Count != 1)
            return DISP_E_UNKNOWNNAME;
        for (i = 0; i < ARRAYSIZE(LogonNames); i++)
        {
            if (lstrcmpiW(Names[0], LogonNames[i]) == 0)
            {
                Ids[0] = i + 1;
                return S_OK;
            }
        }
        return DISP_E_UNKNOWNNAME;
    }
    STDMETHODIMP Invoke(DISPID Id, REFIID, LCID, WORD, DISPPARAMS *Params, VARIANT *, EXCEPINFO *, UINT *)
    {
        m_Last = Id;
        /* The publisher must arrive at identification level: enough to authorize it, never to act as it */
        if (SUCCEEDED(CoImpersonateClient()))
        {
            HANDLE Token;

            if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token))
            {
                SECURITY_IMPERSONATION_LEVEL Level;
                DWORD Returned;

                if (GetTokenInformation(Token, TokenImpersonationLevel, &Level, sizeof(Level), &Returned))
                    m_Level = static_cast<LONG>(Level);
                CloseHandle(Token);
            }
            CoRevertToSecurity();
        }
        if (Params->cArgs == 1 && Params->rgvarg[0].vt == VT_BSTR && Params->rgvarg[0].bstrVal != NULL)
            lstrcpynW(m_User, Params->rgvarg[0].bstrVal, ARRAYSIZE(m_User));
        InterlockedIncrement(&m_Calls);
        SetEvent(m_Event);
        return S_OK;
    }

    BOOL WaitForCall(DWORD Milliseconds) { return WaitForSingleObject(m_Event, Milliseconds) == WAIT_OBJECT_0; }
    LONG Calls() const { return m_Calls; }
    DISPID Last() const { return m_Last; }
    LONG Level() const { return m_Level; }
    const WCHAR *User() const { return m_User; }

private:
    LONG m_Refs;
    volatile LONG m_Calls;
    DISPID m_Last;
    volatile LONG m_Level;
    HANDLE m_Event;
    WCHAR m_User[64];
};

/* A subscriber whose marshaled form is an OBJREF_CUSTOM: the service must refuse to keep it */
class CustomSink : public IDispatch, public IMarshal
{
public:
    CustomSink() : m_Refs(1) {}

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out)
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IDispatch))
            *Out = static_cast<IDispatch *>(this);
        else if (IsEqualIID(Iid, IID_IMarshal))
            *Out = static_cast<IMarshal *>(this);
        else
        {
            *Out = NULL;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&m_Refs); }
    STDMETHODIMP_(ULONG) Release() { return InterlockedDecrement(&m_Refs); }
    STDMETHODIMP GetTypeInfoCount(UINT *Count) { *Count = 0; return S_OK; }
    STDMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo **) { return E_NOTIMPL; }
    STDMETHODIMP GetIDsOfNames(REFIID, LPOLESTR *, UINT, LCID, DISPID *) { return DISP_E_UNKNOWNNAME; }
    STDMETHODIMP Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS *, VARIANT *, EXCEPINFO *, UINT *) { return S_OK; }
    STDMETHODIMP GetUnmarshalClass(REFIID, void *, DWORD, void *, DWORD, CLSID *Class)
    {
        *Class = CLSID_TestSubscription;
        return S_OK;
    }
    STDMETHODIMP GetMarshalSizeMax(REFIID, void *, DWORD, void *, DWORD, ULONG *Size)
    {
        *Size = 16;
        return S_OK;
    }
    STDMETHODIMP MarshalInterface(IStream *Stream, REFIID, void *, DWORD, void *, DWORD)
    {
        static const BYTE Data[16] = {1, 2, 3, 4};

        return Stream->Write(Data, sizeof(Data), NULL);
    }
    STDMETHODIMP UnmarshalInterface(IStream *, REFIID, void **) { return E_NOTIMPL; }
    STDMETHODIMP ReleaseMarshalData(IStream *) { return S_OK; }
    STDMETHODIMP DisconnectObject(DWORD) { return S_OK; }

private:
    LONG m_Refs;
};

static HRESULT FireLogon(IDispatch *Class, PCWSTR Method, PCWSTR User)
{
    DISPID Id;
    LPOLESTR Name = const_cast<LPOLESTR>(Method);
    VARIANTARG Arg;
    DISPPARAMS Params;
    HRESULT Hr = Class->GetIDsOfNames(IID_NULL, &Name, 1, LOCALE_USER_DEFAULT, &Id);

    if (FAILED(Hr))
        return Hr;
    VariantInit(&Arg);
    Arg.vt = VT_BSTR;
    Arg.bstrVal = SysAllocString(User);
    Params.rgvarg = &Arg;
    Params.rgdispidNamedArgs = NULL;
    Params.cArgs = 1;
    Params.cNamedArgs = 0;
    Hr = Class->Invoke(Id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &Params, NULL, NULL, NULL);
    SysFreeString(Arg.bstrVal);
    return Hr;
}

/* Calls the automation Query of the event system by name and returns the number of matches */
static HRESULT CountIn(IDispatch *System, PCWSTR ProgId, PCWSTR Criteria, long *Count, int *ErrorIndex)
{
    DISPID Id;
    LPOLESTR Name = const_cast<LPOLESTR>(L"Query");
    VARIANTARG Args[3];
    VARIANT Result;
    DISPPARAMS Params;
    int Index = 0;
    HRESULT Hr = System->GetIDsOfNames(IID_NULL, &Name, 1, LOCALE_USER_DEFAULT, &Id);
    IDispatch *Collection;
    VARIANT CountValue;
    DISPID CountId;
    LPOLESTR CountName = const_cast<LPOLESTR>(L"Count");

    *Count = -1;
    if (FAILED(Hr))
        return Hr;

    /* Arguments go last to first: progID, criteria, errorIndex (by reference) */
    VariantInit(&Args[2]);
    Args[2].vt = VT_BSTR;
    Args[2].bstrVal = SysAllocString(ProgId);
    VariantInit(&Args[1]);
    Args[1].vt = VT_BSTR;
    Args[1].bstrVal = SysAllocString(Criteria);
    VariantInit(&Args[0]);
    Args[0].vt = VT_BYREF | VT_I4;
    Args[0].plVal = reinterpret_cast<LONG *>(&Index);
    Params.rgvarg = Args;
    Params.rgdispidNamedArgs = NULL;
    Params.cArgs = 3;
    Params.cNamedArgs = 0;
    VariantInit(&Result);
    Hr = System->Invoke(Id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &Params, &Result, NULL, NULL);
    SysFreeString(Args[2].bstrVal);
    SysFreeString(Args[1].bstrVal);
    *ErrorIndex = Index;
    if (FAILED(Hr))
        return Hr;

    if ((Result.vt != VT_DISPATCH && Result.vt != VT_UNKNOWN) || Result.punkVal == NULL ||
        FAILED(Result.punkVal->QueryInterface(IID_IDispatch, reinterpret_cast<void **>(&Collection))))
    {
        VariantClear(&Result);
        return E_UNEXPECTED;
    }
    VariantClear(&Result);

    Hr = Collection->GetIDsOfNames(IID_NULL, &CountName, 1, LOCALE_USER_DEFAULT, &CountId);
    if (SUCCEEDED(Hr))
    {
        DISPPARAMS None = {NULL, NULL, 0, 0};

        VariantInit(&CountValue);
        Hr = Collection->Invoke(CountId, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &None, &CountValue, NULL, NULL);
        if (SUCCEEDED(Hr) && CountValue.vt == VT_I4)
            *Count = CountValue.lVal;
        else if (SUCCEEDED(Hr))
            Hr = E_UNEXPECTED;
    }
    Collection->Release();
    return Hr;
}

/* Calls a method or property by name; Args are in natural order and Flags may be DISPATCH_PROPERTYPUT */
static HRESULT CountMatches(IDispatch *System, PCWSTR Criteria, long *Count, int *ErrorIndex)
{
    return CountIn(System, L"EventSystem.EventSubscriptionCollection", Criteria, Count, ErrorIndex);
}

static HRESULT Call(IDispatch *Object, PCWSTR Name, WORD Flags, VARIANT *Args, UINT ArgCount, VARIANT *Result)
{
    DISPID Id;
    DISPID PutId = DISPID_PROPERTYPUT;
    LPOLESTR Text = const_cast<LPOLESTR>(Name);
    VARIANTARG Reversed[4];
    DISPPARAMS Params;
    UINT i;
    HRESULT Hr = Object->GetIDsOfNames(IID_NULL, &Text, 1, LOCALE_USER_DEFAULT, &Id);

    if (FAILED(Hr))
        return Hr;
    for (i = 0; i < ArgCount; i++)
        Reversed[i] = Args[ArgCount - 1 - i];
    Params.rgvarg = ArgCount != 0 ? Reversed : NULL;
    Params.cArgs = ArgCount;
    Params.cNamedArgs = (Flags & DISPATCH_PROPERTYPUT) ? 1 : 0;
    Params.rgdispidNamedArgs = (Flags & DISPATCH_PROPERTYPUT) ? &PutId : NULL;
    return Object->Invoke(Id, IID_NULL, LOCALE_USER_DEFAULT, Flags, &Params, Result, NULL, NULL);
}

static HRESULT PutText(IDispatch *Object, PCWSTR Name, PCWSTR Value)
{
    VARIANT Arg;
    HRESULT Hr;

    VariantInit(&Arg);
    Arg.vt = VT_BSTR;
    Arg.bstrVal = SysAllocString(Value);
    Hr = Call(Object, Name, DISPATCH_PROPERTYPUT, &Arg, 1, NULL);
    SysFreeString(Arg.bstrVal);
    return Hr;
}

START_TEST(delivery)
{
    HRESULT Hr;
    IDispatch *System = NULL;
    IDispatch *Subscription = NULL;
    IDispatch *SensClass = NULL;
    Sink Receiver;
    VARIANT Args[2];
    VARIANT Value;
    WCHAR Id[64];
    WCHAR Criteria[128];
    GUID Guid;
    long Count;
    int ErrorIndex;

    Hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    ok(SUCCEEDED(Hr), "CoInitializeEx failed with 0x%08lx\n", Hr);

    Hr = CoCreateInstance(CLSID_TestEventSystem, NULL, CLSCTX_INPROC_SERVER, IID_IDispatch, reinterpret_cast<void **>(&System));
    ok(Hr == S_OK, "CoCreateInstance(EventSystem) returned 0x%08lx\n", Hr);
    Hr = CoCreateInstance(CLSID_TestSubscription, NULL, CLSCTX_INPROC_SERVER, IID_IDispatch, reinterpret_cast<void **>(&Subscription));
    ok(Hr == S_OK, "CoCreateInstance(EventSubscription) returned 0x%08lx\n", Hr);
    Hr = CoCreateInstance(CLSID_TestSensLogon, NULL, CLSCTX_INPROC_SERVER, IID_IDispatch, reinterpret_cast<void **>(&SensClass));
    ok(Hr == S_OK, "CoCreateInstance(SENS Logon) returned 0x%08lx\n", Hr);
    if (System == NULL || Subscription == NULL || SensClass == NULL)
    {
        skip("event system classes are not available\n");
        goto Done;
    }

    /* Query syntax: no subscription of ours exists yet, so only the error codes matter */
    Hr = CountMatches(System, L"Bogus == TRUE", &Count, &ErrorIndex);
    ok(Hr == EVENT_E_QUERY_FIELD_ES, "unknown field returned 0x%08lx\n", Hr);
    Hr = CountMatches(System, L"PerUser == MAYBE", &Count, &ErrorIndex);
    ok(Hr == EVENT_E_QUERY_SYNTAX_ES, "bad boolean returned 0x%08lx\n", Hr);
    Hr = CountMatches(System, L"ALL AND PerUser == TRUE", &Count, &ErrorIndex);
    ok(Hr == EVENT_E_QUERY_SYNTAX_ES, "ALL combined with a term returned 0x%08lx\n", Hr);
    Hr = CountMatches(System, L"", &Count, &ErrorIndex);
    ok(Hr == E_INVALIDARG, "empty criteria returned 0x%08lx\n", Hr);

    /* The catalog lists the four SENS classes, and a criteria on the name narrows it to one */
    Hr = CountIn(System, L"EventSystem.EventClassCollection", L"ALL", &Count, &ErrorIndex);
    ok(Hr == S_OK && Count >= 4, "event class query returned 0x%08lx with %ld classes\n", Hr, Count);
    Hr = CountIn(System, L"EventSystem.EventClassCollection", L"EventClassID == {D5978630-5B9F-11D1-8DD2-00AA004ABD5E}", &Count, &ErrorIndex);
    ok(Hr == S_OK && Count == 1, "event class by id returned 0x%08lx with %ld classes\n", Hr, Count);
    Hr = CountIn(System, L"EventSystem.EventClassCollection", L"PerUser == TRUE", &Count, &ErrorIndex);
    ok(Hr == EVENT_E_QUERY_FIELD_ES, "subscription field on classes returned 0x%08lx\n", Hr);

    /* A subscriber that marshals itself as a custom OBJREF is refused at Store */
    {
        IDispatch *Probe = NULL;
        CustomSink Custom;
        WCHAR ProbeId[64];
        GUID ProbeGuid;
        VARIANT StoreArgs[2];

        CoCreateGuid(&ProbeGuid);
        StringFromGUID2(ProbeGuid, ProbeId, ARRAYSIZE(ProbeId));
        Hr = CoCreateInstance(CLSID_TestSubscription, NULL, CLSCTX_INPROC_SERVER, IID_IDispatch, reinterpret_cast<void **>(&Probe));
        if (SUCCEEDED(Hr))
        {
            PutText(Probe, L"SubscriptionID", ProbeId);
            PutText(Probe, L"EventClassID", L"{D5978630-5B9F-11D1-8DD2-00AA004ABD5E}");
            VariantInit(&StoreArgs[0]);
            StoreArgs[0].vt = VT_UNKNOWN;
            StoreArgs[0].punkVal = static_cast<IDispatch *>(&Custom);
            Call(Probe, L"SubscriberInterface", DISPATCH_PROPERTYPUT, StoreArgs, 1, NULL);
            VariantInit(&StoreArgs[0]);
            StoreArgs[0].vt = VT_BOOL;
            StoreArgs[0].boolVal = VARIANT_TRUE;
            Call(Probe, L"PerUser", DISPATCH_PROPERTYPUT, StoreArgs, 1, NULL);
            VariantInit(&StoreArgs[0]);
            StoreArgs[0].vt = VT_BSTR;
            StoreArgs[0].bstrVal = SysAllocString(L"EventSystem.EventSubscription");
            VariantInit(&StoreArgs[1]);
            StoreArgs[1].vt = VT_DISPATCH;
            StoreArgs[1].pdispVal = Probe;
            Hr = Call(System, L"Store", DISPATCH_METHOD, StoreArgs, 2, NULL);
            SysFreeString(StoreArgs[0].bstrVal);
            ok(FAILED(Hr), "Store of a custom OBJREF subscriber returned 0x%08lx\n", Hr);
            Probe->Release();
        }
    }

    /* Describe a transient per-user subscription to the SENS logon class and keep it */
    CoCreateGuid(&Guid);
    StringFromGUID2(Guid, Id, ARRAYSIZE(Id));
    ok(SUCCEEDED(PutText(Subscription, L"SubscriptionID", Id)), "put SubscriptionID failed\n");
    ok(SUCCEEDED(PutText(Subscription, L"SubscriptionName", L"eventsystem_apitest")), "put SubscriptionName failed\n");
    ok(SUCCEEDED(PutText(Subscription, L"EventClassID", L"{D5978630-5B9F-11D1-8DD2-00AA004ABD5E}")), "put EventClassID failed\n");
    VariantInit(&Args[0]);
    Args[0].vt = VT_UNKNOWN;
    Args[0].punkVal = static_cast<IDispatch *>(&Receiver);
    ok(SUCCEEDED(Call(Subscription, L"SubscriberInterface", DISPATCH_PROPERTYPUT, Args, 1, NULL)), "put SubscriberInterface failed\n");
    VariantInit(&Args[0]);
    Args[0].vt = VT_BOOL;
    Args[0].boolVal = VARIANT_TRUE;
    ok(SUCCEEDED(Call(Subscription, L"PerUser", DISPATCH_PROPERTYPUT, Args, 1, NULL)), "put PerUser failed\n");

    VariantInit(&Args[0]);
    Args[0].vt = VT_BSTR;
    Args[0].bstrVal = SysAllocString(L"EventSystem.EventSubscription");
    VariantInit(&Args[1]);
    Args[1].vt = VT_DISPATCH;
    Args[1].pdispVal = Subscription;
    Hr = Call(System, L"Store", DISPATCH_METHOD, Args, 2, NULL);
    SysFreeString(Args[0].bstrVal);
    ok(Hr == S_OK, "Store returned 0x%08lx\n", Hr);
    if (FAILED(Hr))
        goto Done;

    /* The subscription is now visible to a query by id, by class and by flag */
    wsprintfW(Criteria, L"SubscriptionID == %s", Id);
    Hr = CountMatches(System, Criteria, &Count, &ErrorIndex);
    ok(Hr == S_OK && Count == 1, "query by id: 0x%08lx, count %ld\n", Hr, Count);
    Hr = CountMatches(System, L"EventClassID == {D5978630-5B9F-11D1-8DD2-00AA004ABD5E} AND PerUser == TRUE", &Count, &ErrorIndex);
    ok(Hr == S_OK && Count >= 1, "query by class: 0x%08lx, count %ld\n", Hr, Count);
    wsprintfW(Criteria, L"SubscriptionID == {00000000-0000-0000-0000-000000000000} OR SubscriptionID == %s", Id);
    Hr = CountMatches(System, Criteria, &Count, &ErrorIndex);
    ok(Hr == S_OK && Count == 1, "query with OR: 0x%08lx, count %ld\n", Hr, Count);

    /* Firing the class delivers to the subscriber under the publisher's identity */
    Hr = FireLogon(SensClass, L"DisplayLock", L"EVENTSYSTEM\\apitest");
    ok(Hr == S_OK, "DisplayLock fire returned 0x%08lx\n", Hr);
    ok(Receiver.Calls() == 1, "subscriber got %ld calls\n", Receiver.Calls());
    ok(Receiver.Level() == SecurityIdentification, "publisher arrived at impersonation level %ld\n", Receiver.Level());
    ok(Receiver.Last() == 4, "subscriber saw method %ld, expected DisplayLock (4)\n", static_cast<long>(Receiver.Last()));
    ok(lstrcmpW(Receiver.User(), L"EVENTSYSTEM\\apitest") == 0, "subscriber saw user '%ls'\n", Receiver.User());

    Hr = FireLogon(SensClass, L"DisplayUnlock", L"EVENTSYSTEM\\apitest");
    ok(Hr == S_OK, "DisplayUnlock fire returned 0x%08lx\n", Hr);
    ok(Receiver.Calls() == 2 && Receiver.Last() == 5, "unlock: %ld calls, last %ld\n", Receiver.Calls(), static_cast<long>(Receiver.Last()));

    /* Removal stops delivery and an empty fire reports that nobody listens */
    VariantInit(&Args[0]);
    Args[0].vt = VT_BSTR;
    Args[0].bstrVal = SysAllocString(L"EventSystem.EventSubscription");
    VariantInit(&Args[1]);
    wsprintfW(Criteria, L"SubscriptionID == %s", Id);
    Args[1].vt = VT_BSTR;
    Args[1].bstrVal = SysAllocString(Criteria);
    Hr = Call(System, L"RemoveS", DISPATCH_METHOD, Args, 2, NULL);
    SysFreeString(Args[0].bstrVal);
    SysFreeString(Args[1].bstrVal);
    ok(Hr == S_OK, "RemoveS returned 0x%08lx\n", Hr);

    wsprintfW(Criteria, L"SubscriptionID == %s", Id);
    Hr = CountMatches(System, Criteria, &Count, &ErrorIndex);
    ok(Hr == S_OK && Count == 0, "query after remove: 0x%08lx, count %ld\n", Hr, Count);
    Hr = FireLogon(SensClass, L"DisplayLock", L"EVENTSYSTEM\\apitest");
    ok(Hr == S_OK || Hr == EVENT_S_NOSUBSCRIBERS_ES, "fire after remove returned 0x%08lx\n", Hr);
    ok(Receiver.Calls() == 2, "subscriber still called after removal: %ld\n", Receiver.Calls());

    /* Property bags round trip a value */
    VariantInit(&Args[0]);
    Args[0].vt = VT_BSTR;
    Args[0].bstrVal = SysAllocString(L"Answer");
    VariantInit(&Args[1]);
    Args[1].vt = VT_I4;
    Args[1].lVal = 42;
    Hr = Call(Subscription, L"PutPublisherProperty", DISPATCH_METHOD, Args, 2, NULL);
    ok(Hr == S_OK, "PutPublisherProperty returned 0x%08lx\n", Hr);
    VariantInit(&Value);
    Hr = Call(Subscription, L"GetPublisherProperty", DISPATCH_METHOD, Args, 1, &Value);
    ok(Hr == S_OK && Value.vt == VT_I4 && Value.lVal == 42, "GetPublisherProperty: 0x%08lx, vt %d\n", Hr, Value.vt);
    VariantClear(&Value);
    SysFreeString(Args[0].bstrVal);

    /* Names are case sensitive and a missing name reads as empty without an error */
    Args[0].bstrVal = SysAllocString(L"ANSWER");
    VariantInit(&Value);
    Hr = Call(Subscription, L"GetPublisherProperty", DISPATCH_METHOD, Args, 1, &Value);
    ok(Hr == S_OK && Value.vt == VT_EMPTY, "GetPublisherProperty with another case: 0x%08lx, vt %d\n", Hr, Value.vt);
    VariantClear(&Value);
    Hr = Call(Subscription, L"RemovePublisherProperty", DISPATCH_METHOD, Args, 1, NULL);
    ok(Hr == S_OK, "RemovePublisherProperty of a missing name returned 0x%08lx\n", Hr);
    SysFreeString(Args[0].bstrVal);

    /* A number is not a boolean in the criteria */
    Hr = CountMatches(System, L"PerUser == 1", &Count, &ErrorIndex);
    ok(Hr == TYPE_E_TYPEMISMATCH, "numeric boolean returned 0x%08lx\n", Hr);

Done:
    if (SensClass != NULL)
        SensClass->Release();
    if (Subscription != NULL)
        Subscription->Release();
    if (System != NULL)
        System->Release();
    CoUninitialize();
}
