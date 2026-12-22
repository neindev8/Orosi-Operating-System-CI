/*
 * PROJECT:     LiberNT COM+ Event System
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     es.dll COM classes: IEventSystem, IEventSubscription and the SENS event classes
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <rpc.h>
#include <esrpc_c.h>

/* Interface layouts follow the public Windows SDK (EventSys.Idl) */
static const IID IID_EsEventSystem = {0x4E14FB9F, 0x2E22, 0x11D1, {0x99, 0x64, 0x00, 0xC0, 0x4F, 0xBB, 0xB3, 0x45}};
static const IID IID_EsEventSubscription = {0x4A6B0E15, 0x2E38, 0x11D1, {0x99, 0x65, 0x00, 0xC0, 0x4F, 0xBB, 0xB3, 0x45}};
static const CLSID CLSID_EsEventSystem = {0x4E14FBA2, 0x2E22, 0x11D1, {0x99, 0x64, 0x00, 0xC0, 0x4F, 0xBB, 0xB3, 0x45}};
static const CLSID CLSID_EsEventSubscription = {0x7542E960, 0x79C7, 0x11D1, {0x88, 0xF9, 0x00, 0x80, 0xC7, 0xD7, 0x71, 0xBF}};

struct IEsEventSystem : public IDispatch
{
    STDMETHOD(Query)(BSTR ProgId, BSTR Criteria, int *ErrorIndex, IUnknown **Result) PURE;
    STDMETHOD(Store)(BSTR ProgId, IUnknown *Object) PURE;
    STDMETHOD(Remove)(BSTR ProgId, BSTR Criteria, int *ErrorIndex) PURE;
    STDMETHOD(get_EventObjectChangeEventClassID)(BSTR *ClassId) PURE;
    STDMETHOD(QueryS)(BSTR ProgId, BSTR Criteria, IUnknown **Result) PURE;
    STDMETHOD(RemoveS)(BSTR ProgId, BSTR Criteria) PURE;
};

struct IEsEventSubscription : public IDispatch
{
    STDMETHOD(get_SubscriptionID)(BSTR *Value) PURE;
    STDMETHOD(put_SubscriptionID)(BSTR Value) PURE;
    STDMETHOD(get_SubscriptionName)(BSTR *Value) PURE;
    STDMETHOD(put_SubscriptionName)(BSTR Value) PURE;
    STDMETHOD(get_PublisherID)(BSTR *Value) PURE;
    STDMETHOD(put_PublisherID)(BSTR Value) PURE;
    STDMETHOD(get_EventClassID)(BSTR *Value) PURE;
    STDMETHOD(put_EventClassID)(BSTR Value) PURE;
    STDMETHOD(get_MethodName)(BSTR *Value) PURE;
    STDMETHOD(put_MethodName)(BSTR Value) PURE;
    STDMETHOD(get_SubscriberCLSID)(BSTR *Value) PURE;
    STDMETHOD(put_SubscriberCLSID)(BSTR Value) PURE;
    STDMETHOD(get_SubscriberInterface)(IUnknown **Value) PURE;
    STDMETHOD(put_SubscriberInterface)(IUnknown *Value) PURE;
    STDMETHOD(get_PerUser)(BOOL *Value) PURE;
    STDMETHOD(put_PerUser)(BOOL Value) PURE;
    STDMETHOD(get_OwnerSID)(BSTR *Value) PURE;
    STDMETHOD(put_OwnerSID)(BSTR Value) PURE;
    STDMETHOD(get_Enabled)(BOOL *Value) PURE;
    STDMETHOD(put_Enabled)(BOOL Value) PURE;
    STDMETHOD(get_Description)(BSTR *Value) PURE;
    STDMETHOD(put_Description)(BSTR Value) PURE;
    STDMETHOD(get_MachineName)(BSTR *Value) PURE;
    STDMETHOD(put_MachineName)(BSTR Value) PURE;
    STDMETHOD(GetPublisherProperty)(BSTR Name, VARIANT *Value) PURE;
    STDMETHOD(PutPublisherProperty)(BSTR Name, VARIANT *Value) PURE;
    STDMETHOD(RemovePublisherProperty)(BSTR Name) PURE;
    STDMETHOD(GetPublisherPropertyCollection)(IUnknown **Collection) PURE;
    STDMETHOD(GetSubscriberProperty)(BSTR Name, VARIANT *Value) PURE;
    STDMETHOD(PutSubscriberProperty)(BSTR Name, VARIANT *Value) PURE;
    STDMETHOD(RemoveSubscriberProperty)(BSTR Name) PURE;
    STDMETHOD(GetSubscriberPropertyCollection)(IUnknown **Collection) PURE;
    STDMETHOD(get_InterfaceID)(BSTR *Value) PURE;
    STDMETHOD(put_InterfaceID)(BSTR Value) PURE;
};

extern "C" void * __RPC_USER midl_user_allocate(SIZE_T Length)
{
    return HeapAlloc(GetProcessHeap(), 0, Length);
}

extern "C" void __RPC_USER midl_user_free(void *Pointer)
{
    HeapFree(GetProcessHeap(), 0, Pointer);
}

static LONG g_Objects = 0;
static LONG g_Locks = 0;

/* Every COM object lives on the process heap; there is no C++ runtime here */
struct HeapObject
{
    static void *operator new(size_t Size) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size); }
    static void operator delete(void *Pointer) { HeapFree(GetProcessHeap(), 0, Pointer); }
    static void operator delete(void *Pointer, size_t) { HeapFree(GetProcessHeap(), 0, Pointer); }
};

static handle_t ConnectService()
{
    RPC_WSTR Text = NULL;
    handle_t Binding = NULL;

    if (RpcStringBindingComposeW(NULL, reinterpret_cast<RPC_WSTR>(const_cast<PWSTR>(L"ncalrpc")), NULL,
                                 reinterpret_cast<RPC_WSTR>(const_cast<PWSTR>(L"eventsystem")), NULL, &Text) != RPC_S_OK)
        return NULL;

    if (RpcBindingFromStringBindingW(Text, &Binding) != RPC_S_OK)
        Binding = NULL;
    RpcStringFreeW(&Text);
    return Binding;
}

/* ---- IEventSubscription ---------------------------------------------------------------- */

class Subscription final : public IEsEventSubscription, public HeapObject
{
public:
    Subscription() { InterlockedIncrement(&g_Objects); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IDispatch) || IsEqualIID(Iid, IID_EsEventSubscription))
        {
            *Out = static_cast<IEsEventSubscription *>(this);
            AddRef();
            return S_OK;
        }
        *Out = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_Refs); }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG Refs = InterlockedDecrement(&m_Refs);

        if (Refs == 0)
        {
            SysFreeString(m_Id);
            SysFreeString(m_Name);
            SysFreeString(m_Publisher);
            SysFreeString(m_EventClass);
            SysFreeString(m_Method);
            SysFreeString(m_SubscriberClsid);
            SysFreeString(m_Owner);
            SysFreeString(m_Description);
            SysFreeString(m_Machine);
            SysFreeString(m_Interface);
            if (m_Subscriber != NULL)
                m_Subscriber->Release();
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    /* Automation entry points arrive with the type library */
    STDMETHODIMP GetTypeInfoCount(UINT *Count) override { *Count = 0; return S_OK; }
    STDMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo **) override { return E_NOTIMPL; }
    STDMETHODIMP GetIDsOfNames(REFIID, LPOLESTR *, UINT, LCID, DISPID *) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS *, VARIANT *, EXCEPINFO *, UINT *) override { return E_NOTIMPL; }

#define ES_BSTR_PROPERTY(Prop, Field) \
    STDMETHODIMP get_##Prop(BSTR *Value) override { return GetText(Field, Value); } \
    STDMETHODIMP put_##Prop(BSTR Value) override { return SetText(&Field, Value); }

    ES_BSTR_PROPERTY(SubscriptionID, m_Id)
    ES_BSTR_PROPERTY(SubscriptionName, m_Name)
    ES_BSTR_PROPERTY(PublisherID, m_Publisher)
    ES_BSTR_PROPERTY(EventClassID, m_EventClass)
    ES_BSTR_PROPERTY(MethodName, m_Method)
    ES_BSTR_PROPERTY(SubscriberCLSID, m_SubscriberClsid)
    ES_BSTR_PROPERTY(OwnerSID, m_Owner)
    ES_BSTR_PROPERTY(Description, m_Description)
    ES_BSTR_PROPERTY(MachineName, m_Machine)
    ES_BSTR_PROPERTY(InterfaceID, m_Interface)

    STDMETHODIMP get_SubscriberInterface(IUnknown **Value) override
    {
        *Value = m_Subscriber;
        if (m_Subscriber != NULL)
            m_Subscriber->AddRef();
        return S_OK;
    }
    STDMETHODIMP put_SubscriberInterface(IUnknown *Value) override
    {
        if (Value != NULL)
            Value->AddRef();
        if (m_Subscriber != NULL)
            m_Subscriber->Release();
        m_Subscriber = Value;
        return S_OK;
    }
    STDMETHODIMP get_PerUser(BOOL *Value) override { *Value = m_PerUser; return S_OK; }
    STDMETHODIMP put_PerUser(BOOL Value) override { m_PerUser = Value; return S_OK; }
    STDMETHODIMP get_Enabled(BOOL *Value) override { *Value = m_Enabled; return S_OK; }
    STDMETHODIMP put_Enabled(BOOL Value) override { m_Enabled = Value; return S_OK; }

    STDMETHODIMP GetPublisherProperty(BSTR, VARIANT *) override { return E_NOTIMPL; }
    STDMETHODIMP PutPublisherProperty(BSTR, VARIANT *) override { return E_NOTIMPL; }
    STDMETHODIMP RemovePublisherProperty(BSTR) override { return E_NOTIMPL; }
    STDMETHODIMP GetPublisherPropertyCollection(IUnknown **) override { return E_NOTIMPL; }
    STDMETHODIMP GetSubscriberProperty(BSTR, VARIANT *) override { return E_NOTIMPL; }
    STDMETHODIMP PutSubscriberProperty(BSTR, VARIANT *) override { return E_NOTIMPL; }
    STDMETHODIMP RemoveSubscriberProperty(BSTR) override { return E_NOTIMPL; }
    STDMETHODIMP GetSubscriberPropertyCollection(IUnknown **) override { return E_NOTIMPL; }

private:
    static HRESULT GetText(BSTR Field, BSTR *Value)
    {
        *Value = SysAllocString(Field != NULL ? Field : L"");
        return *Value != NULL ? S_OK : E_OUTOFMEMORY;
    }
    static HRESULT SetText(BSTR *Field, BSTR Value)
    {
        BSTR Copy = NULL;

        if (Value != NULL)
        {
            Copy = SysAllocString(Value);
            if (Copy == NULL)
                return E_OUTOFMEMORY;
        }
        SysFreeString(*Field);
        *Field = Copy;
        return S_OK;
    }

    LONG m_Refs = 1;
    BSTR m_Id = NULL;
    BSTR m_Name = NULL;
    BSTR m_Publisher = NULL;
    BSTR m_EventClass = NULL;
    BSTR m_Method = NULL;
    BSTR m_SubscriberClsid = NULL;
    BSTR m_Owner = NULL;
    BSTR m_Description = NULL;
    BSTR m_Machine = NULL;
    BSTR m_Interface = NULL;
    IUnknown *m_Subscriber = NULL;
    BOOL m_PerUser = FALSE;
    BOOL m_Enabled = TRUE;
};

/* ---- IEventSystem ---------------------------------------------------------------------- */

static BOOL IsSubscriptionProgId(BSTR ProgId)
{
    return ProgId != NULL && lstrcmpiW(ProgId, L"EventSystem.EventSubscription") == 0;
}

/* Pulls the subscription id out of a query such as: SubscriptionID == {guid} */
static BOOL ParseSubscriptionId(BSTR Criteria, WCHAR *Id, DWORD IdChars)
{
    PCWSTR Open;
    PCWSTR Close;

    if (Criteria == NULL)
        return FALSE;

    for (Open = Criteria; *Open != L'\0' && *Open != L'{'; Open++)
        ;
    for (Close = Open; *Close != L'\0' && *Close != L'}'; Close++)
        ;
    if (*Open != L'{' || *Close != L'}' || static_cast<DWORD>(Close - Open) + 2 > IdChars)
        return FALSE;

    lstrcpynW(Id, Open, static_cast<int>(Close - Open) + 2);
    return TRUE;
}

class EventSystemObject final : public IEsEventSystem, public HeapObject
{
public:
    EventSystemObject() { InterlockedIncrement(&g_Objects); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IDispatch) || IsEqualIID(Iid, IID_EsEventSystem))
        {
            *Out = static_cast<IEsEventSystem *>(this);
            AddRef();
            return S_OK;
        }
        *Out = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_Refs); }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG Refs = InterlockedDecrement(&m_Refs);

        if (Refs == 0)
        {
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    STDMETHODIMP GetTypeInfoCount(UINT *Count) override { *Count = 0; return S_OK; }
    STDMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo **) override { return E_NOTIMPL; }
    STDMETHODIMP GetIDsOfNames(REFIID, LPOLESTR *, UINT, LCID, DISPID *) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS *, VARIANT *, EXCEPINFO *, UINT *) override { return E_NOTIMPL; }

    STDMETHODIMP Query(BSTR, BSTR, int *, IUnknown **) override { return E_NOTIMPL; }
    STDMETHODIMP QueryS(BSTR, BSTR, IUnknown **) override { return E_NOTIMPL; }
    STDMETHODIMP get_EventObjectChangeEventClassID(BSTR *) override { return E_NOTIMPL; }

    STDMETHODIMP Store(BSTR ProgId, IUnknown *Object) override
    {
        IEsEventSubscription *Sub = NULL;
        BSTR Id = NULL;
        BSTR EventClass = NULL;
        BSTR Name = NULL;
        BSTR Extra[6] = {NULL, NULL, NULL, NULL, NULL, NULL};
        IUnknown *Subscriber = NULL;
        BOOL Enabled = TRUE;
        BOOL PerUser = FALSE;
        HRESULT Result;
        DWORD i;

        if (!IsSubscriptionProgId(ProgId) || Object == NULL)
            return E_NOTIMPL;

        Result = Object->QueryInterface(IID_EsEventSubscription, reinterpret_cast<void **>(&Sub));
        if (FAILED(Result))
            return Result;

        Result = Sub->get_EventClassID(&EventClass);
        if (SUCCEEDED(Result))
            Result = Sub->get_SubscriberInterface(&Subscriber);
        if (SUCCEEDED(Result))
            Result = Sub->get_SubscriptionID(&Id);
        if (SUCCEEDED(Result))
        {
            Sub->get_SubscriptionName(&Name);
            Sub->get_Enabled(&Enabled);
            Sub->get_PerUser(&PerUser);
            Sub->get_PublisherID(&Extra[0]);
            Sub->get_MethodName(&Extra[1]);
            Sub->get_SubscriberCLSID(&Extra[2]);
            Sub->get_Description(&Extra[3]);
            Sub->get_MachineName(&Extra[4]);
            Sub->get_InterfaceID(&Extra[5]);

            /* Only live subscriber objects are kept; persistent CLSID subscribers are not supported yet */
            if (Subscriber == NULL || EventClass == NULL || EventClass[0] == L'\0')
                Result = E_INVALIDARG;
        }
        if (SUCCEEDED(Result) && (Id == NULL || Id[0] == L'\0'))
        {
            GUID Guid;
            WCHAR Text[40];

            SysFreeString(Id);
            Id = NULL;
            if (FAILED(CoCreateGuid(&Guid)) || StringFromGUID2(Guid, Text, 40) == 0)
                Result = E_FAIL;
            else
                Id = SysAllocString(Text);
            if (Id == NULL)
                Result = E_OUTOFMEMORY;
            else if (SUCCEEDED(Result))
                Sub->put_SubscriptionID(Id);
        }
        if (SUCCEEDED(Result))
            Result = SendSubscription(Id, EventClass, Name, Extra, Enabled, PerUser, Subscriber);

        SysFreeString(Id);
        SysFreeString(EventClass);
        SysFreeString(Name);
        for (i = 0; i < 6; i++)
            SysFreeString(Extra[i]);
        if (Subscriber != NULL)
            Subscriber->Release();
        Sub->Release();
        return Result;
    }

    STDMETHODIMP Remove(BSTR ProgId, BSTR Criteria, int *ErrorIndex) override
    {
        if (ErrorIndex != NULL)
            *ErrorIndex = 0;
        return RemoveS(ProgId, Criteria);
    }

    STDMETHODIMP RemoveS(BSTR ProgId, BSTR Criteria) override
    {
        WCHAR Id[ES_ID_TEXT];
        handle_t Binding;
        DWORD Error;

        if (!IsSubscriptionProgId(ProgId))
            return E_NOTIMPL;
        if (!ParseSubscriptionId(Criteria, Id, ES_ID_TEXT))
            return E_INVALIDARG;

        Binding = ConnectService();
        if (Binding == NULL)
            return HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);

        RpcTryExcept
        {
            Error = Client_EsrRemoveSubscription(Binding, Id);
        }
        RpcExcept(EXCEPTION_EXECUTE_HANDLER)
        {
            Error = ERROR_SERVICE_NOT_ACTIVE;
        }
        RpcEndExcept;

        RpcBindingFree(&Binding);
        return HRESULT_FROM_WIN32(Error);
    }

private:
    enum { ES_ID_TEXT = 64, ES_FLAG_ENABLED = 1, ES_FLAG_PERUSER = 2 };

    static HRESULT SendSubscription(BSTR Id, BSTR EventClass, BSTR Name, BSTR *Extra, BOOL Enabled, BOOL PerUser, IUnknown *Subscriber)
    {
        IStream *Stream = NULL;
        HGLOBAL Memory = NULL;
        LARGE_INTEGER Start;
        ULARGE_INTEGER End;
        BYTE *Bytes;
        handle_t Binding;
        DWORD Error;
        HRESULT Result;
        ES_SUB_INFO Info;

        Result = CreateStreamOnHGlobal(NULL, TRUE, &Stream);
        if (FAILED(Result))
            return Result;

        /* A strong table entry keeps the object reachable so the service can unmarshal it repeatedly */
        Result = CoMarshalInterface(Stream, IID_IUnknown, Subscriber, MSHCTX_LOCAL, NULL, MSHLFLAGS_TABLESTRONG);
        if (SUCCEEDED(Result))
        {
            Start.QuadPart = 0;
            Result = Stream->Seek(Start, STREAM_SEEK_CUR, &End);
        }
        if (SUCCEEDED(Result))
            Result = GetHGlobalFromStream(Stream, &Memory);
        if (FAILED(Result))
        {
            Stream->Release();
            return Result;
        }

        Bytes = static_cast<BYTE *>(GlobalLock(Memory));
        Binding = ConnectService();
        if (Bytes == NULL || Binding == NULL)
        {
            if (Bytes != NULL)
                GlobalUnlock(Memory);
            if (Binding != NULL)
                RpcBindingFree(&Binding);
            Stream->Release();
            return Bytes == NULL ? E_OUTOFMEMORY : HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);
        }

        RpcTryExcept
        {
            ZeroMemory(&Info, sizeof(Info));
            Info.pszId = Id;
            Info.pszEventClass = EventClass;
            Info.pszName = Name;
            Info.pszPublisher = Extra[0];
            Info.pszMethod = Extra[1];
            Info.pszSubscriberClsid = Extra[2];
            Info.pszDescription = Extra[3];
            Info.pszMachine = Extra[4];
            Info.pszInterfaceId = Extra[5];
            Info.dwFlags = (Enabled ? ES_FLAG_ENABLED : 0) | (PerUser ? ES_FLAG_PERUSER : 0);
            Info.cbObject = static_cast<DWORD>(End.QuadPart);
            Info.pObject = Bytes;
            Error = Client_EsrStoreSubscription(Binding, &Info);
        }
        RpcExcept(EXCEPTION_EXECUTE_HANDLER)
        {
            Error = ERROR_SERVICE_NOT_ACTIVE;
        }
        RpcEndExcept;

        RpcBindingFree(&Binding);
        GlobalUnlock(Memory);

        /* On failure the strong table entry is released with the stream's data */
        if (Error != ERROR_SUCCESS)
        {
            LARGE_INTEGER Begin;

            Begin.QuadPart = 0;
            Stream->Seek(Begin, STREAM_SEEK_SET, NULL);
            CoReleaseMarshalData(Stream);
        }
        Stream->Release();
        return HRESULT_FROM_WIN32(Error);
    }

    LONG m_Refs = 1;
};

/* ---- SENS event classes ---------------------------------------------------------------- */

struct EventClassInfo
{
    CLSID Clsid;
    PCWSTR ClsidText;
    const PCWSTR *Methods;
    DWORD MethodCount;
};

static const PCWSTR NetworkMethods[] = {L"ConnectionMade", L"ConnectionMadeNoQOCInfo", L"ConnectionLost",
                                        L"DestinationReachable", L"DestinationReachableNoQOCInfo"};
static const PCWSTR LogonMethods[] = {L"Logon", L"Logoff", L"StartShell", L"DisplayLock", L"DisplayUnlock",
                                      L"StartScreenSaver", L"StopScreenSaver"};
static const PCWSTR OnNowMethods[] = {L"OnAcPower", L"OnBatteryPower", L"BatteryLow"};
static const PCWSTR Logon2Methods[] = {L"Logon", L"Logoff", L"SessionDisconnect", L"SessionReconnect", L"PostShell"};

static const EventClassInfo EventClasses[] = {
    {{0xD5978620, 0x5B9F, 0x11D1, {0x8D, 0xD2, 0x00, 0xAA, 0x00, 0x4A, 0xBD, 0x5E}}, L"{D5978620-5B9F-11D1-8DD2-00AA004ABD5E}", NetworkMethods, 5},
    {{0xD5978630, 0x5B9F, 0x11D1, {0x8D, 0xD2, 0x00, 0xAA, 0x00, 0x4A, 0xBD, 0x5E}}, L"{D5978630-5B9F-11D1-8DD2-00AA004ABD5E}", LogonMethods, 7},
    {{0xD5978640, 0x5B9F, 0x11D1, {0x8D, 0xD2, 0x00, 0xAA, 0x00, 0x4A, 0xBD, 0x5E}}, L"{D5978640-5B9F-11D1-8DD2-00AA004ABD5E}", OnNowMethods, 3},
    {{0xD5978650, 0x5B9F, 0x11D1, {0x8D, 0xD2, 0x00, 0xAA, 0x00, 0x4A, 0xBD, 0x5E}}, L"{D5978650-5B9F-11D1-8DD2-00AA004ABD5E}", Logon2Methods, 5},
};

#define ES_EVENT_CLASS_COUNT (sizeof(EventClasses) / sizeof(EventClasses[0]))
#define ES_MAX_FIRE_ARGS 16

/* The publisher side of an event class: every method call is forwarded to the service */
class EventClassObject final : public IDispatch, public HeapObject
{
public:
    explicit EventClassObject(const EventClassInfo *Info) : m_Info(Info) { InterlockedIncrement(&g_Objects); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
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
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_Refs); }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG Refs = InterlockedDecrement(&m_Refs);

        if (Refs == 0)
        {
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    STDMETHODIMP GetTypeInfoCount(UINT *Count) override { *Count = 0; return S_OK; }
    STDMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo **) override { return E_NOTIMPL; }

    STDMETHODIMP GetIDsOfNames(REFIID, LPOLESTR *Names, UINT NameCount, LCID, DISPID *Ids) override
    {
        DWORD i;

        if (NameCount != 1)
            return DISP_E_UNKNOWNNAME;

        for (i = 0; i < m_Info->MethodCount; i++)
        {
            if (lstrcmpiW(Names[0], m_Info->Methods[i]) == 0)
            {
                Ids[0] = static_cast<DISPID>(i + 1);
                return S_OK;
            }
        }
        Ids[0] = DISPID_UNKNOWN;
        return DISP_E_UNKNOWNNAME;
    }

    STDMETHODIMP Invoke(DISPID Id, REFIID, LCID, WORD Flags, DISPPARAMS *Params, VARIANT *, EXCEPINFO *, UINT *) override
    {
        ES_FIRE_ARG Args[ES_MAX_FIRE_ARGS];
        handle_t Binding;
        DWORD Error;
        BOOL RpcFailed;
        DWORD i;

        if (Id < 1 || static_cast<DWORD>(Id) > m_Info->MethodCount)
            return DISP_E_MEMBERNOTFOUND;
        if ((Flags & DISPATCH_METHOD) == 0 || Params == NULL || Params->cNamedArgs != 0 || Params->cArgs > ES_MAX_FIRE_ARGS)
            return DISP_E_BADPARAMCOUNT;

        /* Arguments arrive last to first; the service wants them in call order */
        for (i = 0; i < Params->cArgs; i++)
        {
            const VARIANTARG *Value = &Params->rgvarg[Params->cArgs - 1 - i];

            if (Value->vt == VT_BSTR)
            {
                Args[i].dwKind = ES_ARG_TEXT;
                Args[i].dwNumber = 0;
                Args[i].pszText = Value->bstrVal;
            }
            else if (Value->vt == VT_UI4 || Value->vt == VT_I4)
            {
                Args[i].dwKind = ES_ARG_NUMBER;
                Args[i].dwNumber = Value->ulVal;
                Args[i].pszText = NULL;
            }
            else
            {
                return DISP_E_TYPEMISMATCH;
            }
        }

        Binding = ConnectService();
        if (Binding == NULL)
            return HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);

        RpcFailed = FALSE;
        RpcTryExcept
        {
            Error = Client_EsrFire(Binding, const_cast<PWSTR>(m_Info->ClsidText),
                                   const_cast<PWSTR>(m_Info->Methods[Id - 1]), Params->cArgs, Args);
        }
        RpcExcept(EXCEPTION_EXECUTE_HANDLER)
        {
            Error = ERROR_SERVICE_NOT_ACTIVE;
            RpcFailed = TRUE;
        }
        RpcEndExcept;

        RpcBindingFree(&Binding);
        /* The service answers with the aggregate event HRESULT, so success and informational codes pass through */
        return RpcFailed ? HRESULT_FROM_WIN32(Error) : static_cast<HRESULT>(Error);
    }

private:
    const EventClassInfo *m_Info;
    LONG m_Refs = 1;
};

/* ---- class factory --------------------------------------------------------------------- */

class Factory final : public IClassFactory, public HeapObject
{
public:
    /* Kind 0..3 is an event class by table index, 4 is the event system, 5 is a subscription */
    explicit Factory(DWORD Kind) : m_Kind(Kind) { InterlockedIncrement(&g_Objects); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IClassFactory))
        {
            *Out = static_cast<IClassFactory *>(this);
            AddRef();
            return S_OK;
        }
        *Out = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_Refs); }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG Refs = InterlockedDecrement(&m_Refs);

        if (Refs == 0)
        {
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    STDMETHODIMP CreateInstance(IUnknown *Outer, REFIID Iid, void **Out) override
    {
        IUnknown *Object;
        HRESULT Result;

        *Out = NULL;
        if (Outer != NULL)
            return CLASS_E_NOAGGREGATION;

        if (m_Kind < ES_EVENT_CLASS_COUNT)
            Object = new EventClassObject(&EventClasses[m_Kind]);
        else if (m_Kind == ES_EVENT_CLASS_COUNT)
            Object = static_cast<IEsEventSystem *>(new EventSystemObject);
        else
            Object = static_cast<IEsEventSubscription *>(new Subscription);
        if (Object == NULL)
            return E_OUTOFMEMORY;

        Result = Object->QueryInterface(Iid, Out);
        Object->Release();
        return Result;
    }

    STDMETHODIMP LockServer(BOOL Lock) override
    {
        if (Lock)
            InterlockedIncrement(&g_Locks);
        else
            InterlockedDecrement(&g_Locks);
        return S_OK;
    }

private:
    DWORD m_Kind;
    LONG m_Refs = 1;
};

extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID Clsid, REFIID Iid, LPVOID *Out)
{
    Factory *Instance = NULL;
    DWORD i;
    HRESULT Result;

    *Out = NULL;
    for (i = 0; i < ES_EVENT_CLASS_COUNT; i++)
    {
        if (IsEqualCLSID(Clsid, EventClasses[i].Clsid))
        {
            Instance = new Factory(i);
            break;
        }
    }
    if (i == ES_EVENT_CLASS_COUNT)
    {
        if (IsEqualCLSID(Clsid, CLSID_EsEventSystem))
            Instance = new Factory(ES_EVENT_CLASS_COUNT);
        else if (IsEqualCLSID(Clsid, CLSID_EsEventSubscription))
            Instance = new Factory(ES_EVENT_CLASS_COUNT + 1);
        else
            return CLASS_E_CLASSNOTAVAILABLE;
    }
    if (Instance == NULL)
        return E_OUTOFMEMORY;

    Result = Instance->QueryInterface(Iid, Out);
    Instance->Release();
    return Result;
}

extern "C" HRESULT WINAPI DllCanUnloadNow()
{
    return (g_Objects == 0 && g_Locks == 0) ? S_OK : S_FALSE;
}
