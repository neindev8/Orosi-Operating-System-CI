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
static const IID IID_EsLoadedMarker = {0x7B3A9C10, 0x5E21, 0x4C8D, {0x9A, 0x6F, 0x1D, 0x42, 0x0B, 0x77, 0xE3, 0x58}};
static const IID IID_EsEventClass = {0xFB2B72A0, 0x7A68, 0x11D1, {0x88, 0xF9, 0x00, 0x80, 0xC7, 0xD7, 0x71, 0xBF}};
static const CLSID CLSID_EsEventSystem = {0x4E14FBA2, 0x2E22, 0x11D1, {0x99, 0x64, 0x00, 0xC0, 0x4F, 0xBB, 0xB3, 0x45}};
static const CLSID CLSID_EsEventSubscription = {0x7542E960, 0x79C7, 0x11D1, {0x88, 0xF9, 0x00, 0x80, 0xC7, 0xD7, 0x71, 0xBF}};

struct IEsEventClass : public IDispatch
{
    STDMETHOD(get_EventClassID)(BSTR *Value) PURE;
    STDMETHOD(put_EventClassID)(BSTR Value) PURE;
    STDMETHOD(get_EventClassName)(BSTR *Value) PURE;
    STDMETHOD(put_EventClassName)(BSTR Value) PURE;
    STDMETHOD(get_OwnerSID)(BSTR *Value) PURE;
    STDMETHOD(put_OwnerSID)(BSTR Value) PURE;
    STDMETHOD(get_FiringInterfaceID)(BSTR *Value) PURE;
    STDMETHOD(put_FiringInterfaceID)(BSTR Value) PURE;
    STDMETHOD(get_Description)(BSTR *Value) PURE;
    STDMETHOD(put_Description)(BSTR Value) PURE;
    STDMETHOD(get_CustomConfigCLSID)(BSTR *Value) PURE;
    STDMETHOD(put_CustomConfigCLSID)(BSTR Value) PURE;
    STDMETHOD(get_TypeLib)(BSTR *Value) PURE;
    STDMETHOD(put_TypeLib)(BSTR Value) PURE;
};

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

#ifndef EVENT_E_QUERY_SYNTAX
#define EVENT_E_QUERY_SYNTAX _HRESULT_TYPEDEF_(0x80040203L)
#define EVENT_E_QUERY_FIELD _HRESULT_TYPEDEF_(0x80040204L)
#endif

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

/* ---- automation support ---------------------------------------------------------------- */

static const IID IID_EsEventObjectCollection = {0xF89AC270, 0xD4EB, 0x11D1, {0xB6, 0x82, 0x00, 0x80, 0x5F, 0xC7, 0x92, 0x16}};
static const IID IID_EsEnumEventObject = {0xF4A07D63, 0x2E25, 0x11D1, {0x99, 0x64, 0x00, 0xC0, 0x4F, 0xBB, 0xB3, 0x45}};
static const IID IID_EsEventProperty = {0xDA538EE2, 0xF4DE, 0x11D1, {0xB6, 0xBB, 0x00, 0x80, 0x5F, 0xC7, 0x92, 0x16}};

struct IEsEnumEventObject : public IUnknown
{
    STDMETHOD(Clone)(IEsEnumEventObject **Result) PURE;
    STDMETHOD(Next)(ULONG Count, IUnknown **Items, ULONG *Fetched) PURE;
    STDMETHOD(Reset)() PURE;
    STDMETHOD(Skip)(ULONG Count) PURE;
};

struct IEsEventObjectCollection : public IDispatch
{
    STDMETHOD(get__NewEnum)(IUnknown **Enum) PURE;
    STDMETHOD(get_Item)(BSTR Key, VARIANT *Item) PURE;
    STDMETHOD(get_NewEnum)(IEsEnumEventObject **Enum) PURE;
    STDMETHOD(get_Count)(long *Count) PURE;
    STDMETHOD(Add)(VARIANT *Item, BSTR Key) PURE;
    STDMETHOD(Remove)(BSTR Key) PURE;
};

struct IEsEventProperty : public IDispatch
{
    STDMETHOD(get_Name)(BSTR *Name) PURE;
    STDMETHOD(put_Name)(BSTR Name) PURE;
    STDMETHOD(get_Value)(VARIANT *Value) PURE;
    STDMETHOD(put_Value)(VARIANT *Value) PURE;
};

/* The type library ships inside es.dll; each automation interface resolves its ITypeInfo from it once */
static ITypeLib *g_TypeLib = NULL;

static HRESULT EsGetTypeInfo(REFIID Iid, ITypeInfo **Info)
{
    ITypeLib *Lib = g_TypeLib;
    WCHAR Path[MAX_PATH];

    if (Lib == NULL)
    {
        ITypeLib *Loaded = NULL;
        HMODULE Module = NULL;
        HRESULT Result;

        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<PCWSTR>(&EsGetTypeInfo), &Module) ||
            GetModuleFileNameW(Module, Path, MAX_PATH) == 0)
            return HRESULT_FROM_WIN32(GetLastError());

        Result = LoadTypeLibEx(Path, REGKIND_NONE, &Loaded);
        if (FAILED(Result))
            return Result;
        Lib = static_cast<ITypeLib *>(InterlockedCompareExchangePointer(reinterpret_cast<PVOID *>(&g_TypeLib), Loaded, NULL));
        if (Lib != NULL)
            Loaded->Release();
        else
            Lib = Loaded;
    }
    return Lib->GetTypeInfoOfGuid(Iid, Info);
}

/* IDispatch of a dual interface through its type library entry */
#define ES_DISPATCH(Interface, Iid) \
    STDMETHODIMP GetTypeInfoCount(UINT *Count) override { *Count = 1; return S_OK; } \
    STDMETHODIMP GetTypeInfo(UINT Index, LCID, ITypeInfo **Info) override \
    { \
        if (Index != 0) \
            return DISP_E_BADINDEX; \
        return EsGetTypeInfo(Iid, Info); \
    } \
    STDMETHODIMP GetIDsOfNames(REFIID, LPOLESTR *Names, UINT Count, LCID, DISPID *Ids) override \
    { \
        ITypeInfo *Info; \
        HRESULT Result = EsGetTypeInfo(Iid, &Info); \
        if (FAILED(Result)) \
            return Result; \
        Result = DispGetIDsOfNames(Info, Names, Count, Ids); \
        Info->Release(); \
        return Result; \
    } \
    STDMETHODIMP Invoke(DISPID Id, REFIID, LCID, WORD Flags, DISPPARAMS *Params, VARIANT *Result, EXCEPINFO *Excep, UINT *ArgErr) override \
    { \
        ITypeInfo *Info; \
        HRESULT Hr = EsGetTypeInfo(Iid, &Info); \
        if (FAILED(Hr)) \
            return Hr; \
        Hr = DispInvoke(static_cast<Interface *>(this), Info, Id, Flags, Params, Result, Excep, ArgErr); \
        Info->Release(); \
        return Hr; \
    }

/* A name and a value; the building block of the property collections */
class EventProperty final : public IEsEventProperty, public HeapObject
{
public:
    EventProperty() { InterlockedIncrement(&g_Objects); VariantInit(&m_Value); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IDispatch) || IsEqualIID(Iid, IID_EsEventProperty))
        {
            *Out = static_cast<IEsEventProperty *>(this);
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
            SysFreeString(m_Name);
            VariantClear(&m_Value);
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    ES_DISPATCH(IEsEventProperty, IID_EsEventProperty)

    STDMETHODIMP get_Name(BSTR *Name) override
    {
        *Name = SysAllocString(m_Name != NULL ? m_Name : L"");
        return *Name != NULL ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP put_Name(BSTR Name) override
    {
        BSTR Copy = SysAllocString(Name != NULL ? Name : L"");

        if (Copy == NULL)
            return E_OUTOFMEMORY;
        SysFreeString(m_Name);
        m_Name = Copy;
        return S_OK;
    }
    STDMETHODIMP get_Value(VARIANT *Value) override
    {
        VariantInit(Value);
        return VariantCopy(Value, &m_Value);
    }
    STDMETHODIMP put_Value(VARIANT *Value) override
    {
        VARIANT Copy;
        HRESULT Result;

        VariantInit(&Copy);
        Result = VariantCopy(&Copy, Value);
        if (SUCCEEDED(Result))
        {
            VariantClear(&m_Value);
            m_Value = Copy;
        }
        return Result;
    }

private:
    LONG m_Refs = 1;
    BSTR m_Name = NULL;
    VARIANT m_Value;
};

/* A snapshot of collection members shared by the enumerators; Key is the member's id */
struct Snapshot
{
    LONG Refs;
    ULONG Count;
    IUnknown **Items;
};

static VOID ReleaseSnapshot(Snapshot *Shot)
{
    ULONG i;

    if (InterlockedDecrement(&Shot->Refs) != 0)
        return;
    for (i = 0; i < Shot->Count; i++)
        Shot->Items[i]->Release();
    HeapFree(GetProcessHeap(), 0, Shot->Items);
    HeapFree(GetProcessHeap(), 0, Shot);
}

/* IEnumVARIANT over a snapshot, for script "for each" */
class VariantEnum final : public IEnumVARIANT, public HeapObject
{
public:
    VariantEnum(Snapshot *Shot, ULONG Position) : m_Shot(Shot), m_Position(Position)
    {
        InterlockedIncrement(&Shot->Refs);
        InterlockedIncrement(&g_Objects);
    }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IEnumVARIANT))
        {
            *Out = static_cast<IEnumVARIANT *>(this);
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
            ReleaseSnapshot(m_Shot);
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    STDMETHODIMP Next(ULONG Count, VARIANT *Items, ULONG *Fetched) override
    {
        ULONG Done = 0;

        while (Done < Count && m_Position < m_Shot->Count)
        {
            IDispatch *Dispatch = NULL;

            VariantInit(&Items[Done]);
            if (SUCCEEDED(m_Shot->Items[m_Position]->QueryInterface(IID_IDispatch, reinterpret_cast<void **>(&Dispatch))))
            {
                Items[Done].vt = VT_DISPATCH;
                Items[Done].pdispVal = Dispatch;
            }
            else
            {
                Items[Done].vt = VT_UNKNOWN;
                Items[Done].punkVal = m_Shot->Items[m_Position];
                Items[Done].punkVal->AddRef();
            }
            Done++;
            m_Position++;
        }
        if (Fetched != NULL)
            *Fetched = Done;
        return Done == Count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG Count) override
    {
        ULONG Left = m_Shot->Count - m_Position;

        if (Count > Left)
        {
            m_Position = m_Shot->Count;
            return S_FALSE;
        }
        m_Position += Count;
        return S_OK;
    }
    STDMETHODIMP Reset() override { m_Position = 0; return S_OK; }
    STDMETHODIMP Clone(IEnumVARIANT **Result) override
    {
        *Result = new VariantEnum(m_Shot, m_Position);
        return *Result != NULL ? S_OK : E_OUTOFMEMORY;
    }

private:
    LONG m_Refs = 1;
    Snapshot *m_Shot;
    ULONG m_Position;
};

/* IEnumEventObject over the same snapshot */
class ObjectEnum final : public IEsEnumEventObject, public HeapObject
{
public:
    ObjectEnum(Snapshot *Shot, ULONG Position) : m_Shot(Shot), m_Position(Position)
    {
        InterlockedIncrement(&Shot->Refs);
        InterlockedIncrement(&g_Objects);
    }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_EsEnumEventObject))
        {
            *Out = static_cast<IEsEnumEventObject *>(this);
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
            ReleaseSnapshot(m_Shot);
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    STDMETHODIMP Next(ULONG Count, IUnknown **Items, ULONG *Fetched) override
    {
        ULONG Done = 0;

        while (Done < Count && m_Position < m_Shot->Count)
        {
            Items[Done] = m_Shot->Items[m_Position++];
            Items[Done]->AddRef();
            Done++;
        }
        if (Fetched != NULL)
            *Fetched = Done;
        return Done == Count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG Count) override
    {
        ULONG Left = m_Shot->Count - m_Position;

        if (Count > Left)
        {
            m_Position = m_Shot->Count;
            return S_FALSE;
        }
        m_Position += Count;
        return S_OK;
    }
    STDMETHODIMP Reset() override { m_Position = 0; return S_OK; }
    STDMETHODIMP Clone(IEsEnumEventObject **Result) override
    {
        *Result = new ObjectEnum(m_Shot, m_Position);
        return *Result != NULL ? S_OK : E_OUTOFMEMORY;
    }

private:
    LONG m_Refs = 1;
    Snapshot *m_Shot;
    ULONG m_Position;
};

/* The members of a result set or property list, each reachable by its id */
class ObjectCollection final : public IEsEventObjectCollection, public HeapObject
{
public:
    ObjectCollection() { InterlockedIncrement(&g_Objects); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IDispatch) || IsEqualIID(Iid, IID_EsEventObjectCollection))
        {
            *Out = static_cast<IEsEventObjectCollection *>(this);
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
            ULONG i;

            for (i = 0; i < m_Count; i++)
            {
                SysFreeString(m_Keys[i]);
                m_Items[i]->Release();
            }
            HeapFree(GetProcessHeap(), 0, m_Keys);
            HeapFree(GetProcessHeap(), 0, m_Items);
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    ES_DISPATCH(IEsEventObjectCollection, IID_EsEventObjectCollection)

    STDMETHODIMP get__NewEnum(IUnknown **Enum) override
    {
        Snapshot *Shot = TakeSnapshot();

        *Enum = NULL;
        if (Shot == NULL)
            return E_OUTOFMEMORY;
        *Enum = static_cast<IEnumVARIANT *>(new VariantEnum(Shot, 0));
        ReleaseSnapshot(Shot);
        return *Enum != NULL ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP get_NewEnum(IEsEnumEventObject **Enum) override
    {
        Snapshot *Shot = TakeSnapshot();

        *Enum = NULL;
        if (Shot == NULL)
            return E_OUTOFMEMORY;
        *Enum = new ObjectEnum(Shot, 0);
        ReleaseSnapshot(Shot);
        return *Enum != NULL ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP get_Item(BSTR Key, VARIANT *Item) override
    {
        IUnknown *Found = Find(Key);
        IDispatch *Dispatch = NULL;

        VariantInit(Item);
        if (Found == NULL)
            return E_INVALIDARG;
        if (SUCCEEDED(Found->QueryInterface(IID_IDispatch, reinterpret_cast<void **>(&Dispatch))))
        {
            Item->vt = VT_DISPATCH;
            Item->pdispVal = Dispatch;
        }
        else
        {
            Item->vt = VT_UNKNOWN;
            Item->punkVal = Found;
            Found->AddRef();
        }
        Found->Release();
        return S_OK;
    }
    STDMETHODIMP get_Count(long *Count) override { *Count = static_cast<long>(m_Count); return S_OK; }
    STDMETHODIMP Add(VARIANT *Item, BSTR Key) override
    {
        IUnknown *Object = NULL;
        HRESULT Result;

        if (Item == NULL || Key == NULL || Key[0] == L'\0')
            return E_INVALIDARG;
        if ((Item->vt == VT_DISPATCH || Item->vt == VT_UNKNOWN) && Item->punkVal != NULL)
            Object = Item->punkVal;
        else
            return E_INVALIDARG;
        Result = AddItem(Key, Object);
        return Result;
    }
    STDMETHODIMP Remove(BSTR Key) override { return RemoveItem(Key); }

    /* Takes its own reference to Object; an existing member with the same id is an error */
    HRESULT AddItem(PCWSTR Key, IUnknown *Object)
    {
        BSTR *Keys;
        IUnknown **Items;
        BSTR Copy;
        IUnknown *Existing = Find(Key);

        if (Existing != NULL)
        {
            Existing->Release();
            return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        }
        Copy = SysAllocString(Key);
        Keys = static_cast<BSTR *>(HeapAlloc(GetProcessHeap(), 0, (m_Count + 1) * sizeof(BSTR)));
        Items = static_cast<IUnknown **>(HeapAlloc(GetProcessHeap(), 0, (m_Count + 1) * sizeof(IUnknown *)));
        if (Copy == NULL || Keys == NULL || Items == NULL)
        {
            SysFreeString(Copy);
            HeapFree(GetProcessHeap(), 0, Keys);
            HeapFree(GetProcessHeap(), 0, Items);
            return E_OUTOFMEMORY;
        }
        if (m_Count != 0)
        {
            CopyMemory(Keys, m_Keys, m_Count * sizeof(BSTR));
            CopyMemory(Items, m_Items, m_Count * sizeof(IUnknown *));
        }
        HeapFree(GetProcessHeap(), 0, m_Keys);
        HeapFree(GetProcessHeap(), 0, m_Items);
        Object->AddRef();
        Keys[m_Count] = Copy;
        Items[m_Count] = Object;
        m_Keys = Keys;
        m_Items = Items;
        m_Count++;
        return S_OK;
    }

    HRESULT RemoveItem(PCWSTR Key)
    {
        ULONG i;

        for (i = 0; i < m_Count; i++)
        {
            if (Same(m_Keys[i], Key))
            {
                SysFreeString(m_Keys[i]);
                m_Items[i]->Release();
                MoveMemory(&m_Keys[i], &m_Keys[i + 1], (m_Count - i - 1) * sizeof(BSTR));
                MoveMemory(&m_Items[i], &m_Items[i + 1], (m_Count - i - 1) * sizeof(IUnknown *));
                m_Count--;
                return S_OK;
            }
        }
        return E_INVALIDARG;
    }

    /* Property names are case sensitive on Win11, subscription and class ids are not */
    BOOL m_CaseSensitive = FALSE;

    BOOL Same(PCWSTR A, PCWSTR B) const { return (m_CaseSensitive ? lstrcmpW(A, B) : lstrcmpiW(A, B)) == 0; }

    /* Returns the member with a reference, or NULL */
    IUnknown *Find(PCWSTR Key)
    {
        ULONG i;

        if (Key == NULL)
            return NULL;
        for (i = 0; i < m_Count; i++)
        {
            if (Same(m_Keys[i], Key))
            {
                m_Items[i]->AddRef();
                return m_Items[i];
            }
        }
        return NULL;
    }

private:
    Snapshot *TakeSnapshot()
    {
        Snapshot *Shot = static_cast<Snapshot *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Snapshot)));
        ULONG i;

        if (Shot == NULL)
            return NULL;
        Shot->Refs = 1;
        Shot->Items = static_cast<IUnknown **>(HeapAlloc(GetProcessHeap(), 0, (m_Count != 0 ? m_Count : 1) * sizeof(IUnknown *)));
        if (Shot->Items == NULL)
        {
            HeapFree(GetProcessHeap(), 0, Shot);
            return NULL;
        }
        for (i = 0; i < m_Count; i++)
        {
            Shot->Items[i] = m_Items[i];
            m_Items[i]->AddRef();
        }
        Shot->Count = m_Count;
        return Shot;
    }

    LONG m_Refs = 1;
    ULONG m_Count = 0;
    BSTR *m_Keys = NULL;
    IUnknown **m_Items = NULL;
};

/* ---- IEventSubscription ---------------------------------------------------------------- */

class Subscription final : public IEsEventSubscription, public HeapObject
{
public:
    Subscription() { InterlockedIncrement(&g_Objects); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (m_Loaded && IsEqualIID(Iid, IID_EsLoadedMarker))
        {
            *Out = static_cast<IEsEventSubscription *>(this);
            AddRef();
            return S_OK;
        }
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
            if (m_PublisherProps != NULL)
                m_PublisherProps->Release();
            if (m_SubscriberProps != NULL)
                m_SubscriberProps->Release();
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    ES_DISPATCH(IEsEventSubscription, IID_EsEventSubscription)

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

    STDMETHODIMP GetPublisherProperty(BSTR Name, VARIANT *Value) override { return GetProperty(m_PublisherProps, Name, Value); }
    STDMETHODIMP PutPublisherProperty(BSTR Name, VARIANT *Value) override { return PutProperty(&m_PublisherProps, Name, Value); }
    STDMETHODIMP RemovePublisherProperty(BSTR Name) override { return RemoveProperty(m_PublisherProps, Name); }
    STDMETHODIMP GetPublisherPropertyCollection(IUnknown **Collection) override { return PropertyCollection(&m_PublisherProps, Collection); }
    STDMETHODIMP GetSubscriberProperty(BSTR Name, VARIANT *Value) override { return GetProperty(m_SubscriberProps, Name, Value); }
    STDMETHODIMP PutSubscriberProperty(BSTR Name, VARIANT *Value) override { return PutProperty(&m_SubscriberProps, Name, Value); }
    STDMETHODIMP RemoveSubscriberProperty(BSTR Name) override { return RemoveProperty(m_SubscriberProps, Name); }
    STDMETHODIMP GetSubscriberPropertyCollection(IUnknown **Collection) override { return PropertyCollection(&m_SubscriberProps, Collection); }

    /* Rebuilds a subscription object from what the service keeps; a subscriber that cannot be unmarshaled yields NULL */
    static Subscription *FromRecord(const ES_SUB_INFO *Info)
    {
        Subscription *Sub = new Subscription();
        HGLOBAL Memory;
        IStream *Stream = NULL;

        if (Sub == NULL)
            return NULL;

        Memory = GlobalAlloc(GMEM_MOVEABLE, Info->cbObject);
        if (Memory != NULL)
        {
            PVOID Locked = GlobalLock(Memory);

            if (Locked != NULL)
            {
                CopyMemory(Locked, Info->pObject, Info->cbObject);
                GlobalUnlock(Memory);
                if (FAILED(CreateStreamOnHGlobal(Memory, TRUE, &Stream)))
                    Stream = NULL;
            }
            if (Stream == NULL)
                GlobalFree(Memory);
        }
        if (Stream == NULL || FAILED(CoUnmarshalInterface(Stream, IID_IUnknown, reinterpret_cast<void **>(&Sub->m_Subscriber))))
        {
            if (Stream != NULL)
                Stream->Release();
            Sub->Release();
            return NULL;
        }
        Stream->Release();

        Sub->SetText(&Sub->m_Id, Info->pszId);
        Sub->SetText(&Sub->m_EventClass, Info->pszEventClass);
        Sub->SetText(&Sub->m_Name, Info->pszName);
        Sub->SetText(&Sub->m_Publisher, Info->pszPublisher);
        Sub->SetText(&Sub->m_Method, Info->pszMethod);
        Sub->SetText(&Sub->m_SubscriberClsid, Info->pszSubscriberClsid);
        Sub->SetText(&Sub->m_Description, Info->pszDescription);
        Sub->SetText(&Sub->m_Machine, Info->pszMachine);
        Sub->SetText(&Sub->m_Interface, Info->pszInterfaceId);
        Sub->SetText(&Sub->m_Owner, Info->pszOwner);
        Sub->m_Enabled = (Info->dwFlags & 1) != 0;
        Sub->m_PerUser = (Info->dwFlags & 2) != 0;
        Sub->m_Loaded = TRUE;
        return Sub;
    }

private:
    static HRESULT GetProperty(ObjectCollection *Bag, BSTR Name, VARIANT *Value)
    {
        IUnknown *Found = Bag != NULL ? Bag->Find(Name) : NULL;
        IEsEventProperty *Prop = NULL;
        HRESULT Result;

        VariantInit(Value);
        if (Found == NULL)
            return S_OK;
        Result = Found->QueryInterface(IID_EsEventProperty, reinterpret_cast<void **>(&Prop));
        Found->Release();
        if (FAILED(Result))
            return Result;
        Result = Prop->get_Value(Value);
        Prop->Release();
        return Result;
    }
    static HRESULT PutProperty(ObjectCollection **Bag, BSTR Name, VARIANT *Value)
    {
        IUnknown *Found;
        IEsEventProperty *Prop = NULL;
        HRESULT Result;

        if (Name == NULL || Name[0] == L'\0' || Value == NULL)
            return E_INVALIDARG;
        if (*Bag == NULL)
        {
            *Bag = new ObjectCollection();
            if (*Bag == NULL)
                return E_OUTOFMEMORY;
            (*Bag)->m_CaseSensitive = TRUE;
        }
        Found = (*Bag)->Find(Name);
        if (Found != NULL)
        {
            Result = Found->QueryInterface(IID_EsEventProperty, reinterpret_cast<void **>(&Prop));
            Found->Release();
        }
        else
        {
            EventProperty *Created = new EventProperty();

            if (Created == NULL)
                return E_OUTOFMEMORY;
            Result = Created->put_Name(Name);
            if (SUCCEEDED(Result))
                Result = (*Bag)->AddItem(Name, static_cast<IEsEventProperty *>(Created));
            if (SUCCEEDED(Result))
                Prop = static_cast<IEsEventProperty *>(Created);
            else
                Created->Release();
        }
        if (FAILED(Result))
            return Result;
        Result = Prop->put_Value(Value);
        Prop->Release();
        return Result;
    }
    static HRESULT RemoveProperty(ObjectCollection *Bag, BSTR Name)
    {
        if (Bag != NULL)
            Bag->RemoveItem(Name);
        return S_OK;
    }
    static HRESULT PropertyCollection(ObjectCollection **Bag, IUnknown **Collection)
    {
        if (*Bag == NULL)
        {
            *Bag = new ObjectCollection();
            if (*Bag == NULL)
                return E_OUTOFMEMORY;
            (*Bag)->m_CaseSensitive = TRUE;
        }
        *Collection = static_cast<IEsEventObjectCollection *>(*Bag);
        (*Collection)->AddRef();
        return S_OK;
    }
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
    BOOL m_Loaded = FALSE;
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
    ObjectCollection *m_PublisherProps = NULL;
    ObjectCollection *m_SubscriberProps = NULL;
};

/* ---- IEventSystem ---------------------------------------------------------------------- */

static BOOL IsSubscriptionProgId(BSTR ProgId)
{
    return ProgId != NULL && (lstrcmpiW(ProgId, L"EventSystem.EventSubscription") == 0 ||
                              lstrcmpiW(ProgId, L"EventSystem.EventSubscriptionCollection") == 0);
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

/* An event class read from the catalog; the values are copies, the catalog itself is edited through the registry */
class EventClassRecord final : public IEsEventClass, public HeapObject
{
public:
    EventClassRecord() { InterlockedIncrement(&g_Objects); }

    STDMETHODIMP QueryInterface(REFIID Iid, void **Out) override
    {
        if (IsEqualIID(Iid, IID_IUnknown) || IsEqualIID(Iid, IID_IDispatch) || IsEqualIID(Iid, IID_EsEventClass))
        {
            *Out = static_cast<IEsEventClass *>(this);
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
            DWORD i;

            for (i = 0; i < 7; i++)
                SysFreeString(m_Text[i]);
            InterlockedDecrement(&g_Objects);
            delete this;
        }
        return Refs;
    }

    ES_DISPATCH(IEsEventClass, IID_EsEventClass)

#define ES_CLASS_PROPERTY(Prop, Slot) \
    STDMETHODIMP get_##Prop(BSTR *Value) override { return Get(Slot, Value); } \
    STDMETHODIMP put_##Prop(BSTR Value) override { return Set(Slot, Value); }

    ES_CLASS_PROPERTY(EventClassID, 0)
    ES_CLASS_PROPERTY(EventClassName, 1)
    ES_CLASS_PROPERTY(OwnerSID, 2)
    ES_CLASS_PROPERTY(FiringInterfaceID, 3)
    ES_CLASS_PROPERTY(Description, 4)
    ES_CLASS_PROPERTY(CustomConfigCLSID, 5)
    ES_CLASS_PROPERTY(TypeLib, 6)

    /* Builds the object from one catalog key; the registry value names are the ones Win11 writes */
    static EventClassRecord *FromKey(HKEY Key)
    {
        static const PCWSTR Values[7] = {L"EventClassID", L"EventClassName", L"OwnerSID", L"FiringInterfaceIID",
                                         L"Description", L"CustomConfigCLSID", L"TypeLib"};
        EventClassRecord *Record = new EventClassRecord();
        DWORD i;

        if (Record == NULL)
            return NULL;
        for (i = 0; i < 7; i++)
        {
            WCHAR Text[512];
            DWORD Type;
            DWORD Size = sizeof(Text) - sizeof(WCHAR);

            Text[0] = L'\0';
            if (RegQueryValueExW(Key, Values[i], NULL, &Type, reinterpret_cast<BYTE *>(Text), &Size) != ERROR_SUCCESS ||
                Type != REG_SZ)
                Text[0] = L'\0';
            else
                Text[Size / sizeof(WCHAR)] = L'\0';
            Record->m_Text[i] = SysAllocString(Text);
            if (Record->m_Text[i] == NULL)
            {
                Record->Release();
                return NULL;
            }
        }
        return Record;
    }

    /* Value of a field by its automation name, for the query criteria */
    static BOOL FieldSlot(PCWSTR Field, DWORD *Slot)
    {
        static const PCWSTR Names[7] = {L"EventClassID", L"EventClassName", L"OwnerSID", L"FiringInterfaceID",
                                        L"Description", L"CustomConfigCLSID", L"TypeLib"};
        DWORD i;

        for (i = 0; i < 7; i++)
        {
            if (lstrcmpiW(Field, Names[i]) == 0)
            {
                *Slot = i;
                return TRUE;
            }
        }
        return FALSE;
    }

    BSTR Text(DWORD Slot) const { return m_Text[Slot]; }

private:
    HRESULT Get(DWORD Slot, BSTR *Value)
    {
        *Value = SysAllocString(m_Text[Slot] != NULL ? m_Text[Slot] : L"");
        return *Value != NULL ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT Set(DWORD Slot, BSTR Value)
    {
        BSTR Copy = SysAllocString(Value != NULL ? Value : L"");

        if (Copy == NULL)
            return E_OUTOFMEMORY;
        SysFreeString(m_Text[Slot]);
        m_Text[Slot] = Copy;
        return S_OK;
    }

    LONG m_Refs = 1;
    BSTR m_Text[7] = {};
};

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

    ES_DISPATCH(IEsEventSystem, IID_EsEventSystem)

    STDMETHODIMP Query(BSTR ProgId, BSTR Criteria, int *ErrorIndex, IUnknown **Result) override
    {
        int Index = 0;
        HRESULT Hr = RunQuery(ProgId, Criteria, &Index, Result);

        if (ErrorIndex != NULL)
            *ErrorIndex = Index;
        return Hr;
    }

    /* Lists the stored subscriptions that match the criteria: ALL, or Field == value terms joined by AND */
    STDMETHODIMP QueryS(BSTR ProgId, BSTR Criteria, IUnknown **Result) override
    {
        int Index;

        return RunQuery(ProgId, Criteria, &Index, Result);
    }

    /* Walks the catalog's EventClasses key; every subkey is one class */
    static HRESULT QueryClasses(const QueryTerms *Query, IUnknown **Result)
    {
        HKEY Root;
        ObjectCollection *Collection;
        HRESULT Hr = S_OK;
        DWORD Index;

        Collection = new ObjectCollection();
        if (Collection == NULL)
            return E_OUTOFMEMORY;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"SOFTWARE\\Microsoft\\EventSystem\\{26c409cc-ae86-11d1-b616-00805fc79216}\\EventClasses",
                          0, KEY_READ, &Root) == ERROR_SUCCESS)
        {
            for (Index = 0; SUCCEEDED(Hr); Index++)
            {
                WCHAR Name[256];
                DWORD Chars = 256;
                HKEY Key;
                EventClassRecord *Record;

                if (RegEnumKeyExW(Root, Index, Name, &Chars, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                    break;
                if (RegOpenKeyExW(Root, Name, 0, KEY_READ, &Key) != ERROR_SUCCESS)
                    continue;
                Record = EventClassRecord::FromKey(Key);
                RegCloseKey(Key);
                if (Record == NULL)
                {
                    Hr = E_OUTOFMEMORY;
                    break;
                }
                if (Matches(NULL, Record, Query))
                    Hr = Collection->AddItem(Name, static_cast<IEsEventClass *>(Record));
                Record->Release();
            }
            RegCloseKey(Root);
        }
        if (FAILED(Hr))
        {
            Collection->Release();
            return Hr;
        }
        *Result = static_cast<IEsEventObjectCollection *>(Collection);
        return S_OK;
    }

    HRESULT RunQuery(BSTR ProgId, BSTR Criteria, int *ErrorIndex, IUnknown **Result)
    {
        QueryTerms Parsed;
        ES_SUB_INFO *Records = NULL;
        DWORD Count = 0;
        DWORD Error;
        DWORD i;
        handle_t Binding;
        ObjectCollection *Collection;
        HRESULT Hr = S_OK;

        if (Result == NULL)
            return E_POINTER;
        *Result = NULL;
        if (ProgId != NULL && lstrcmpiW(ProgId, L"EventSystem.EventClassCollection") == 0)
        {
            Hr = ParseCriteria(Criteria != NULL ? Criteria : L"", &Parsed, ErrorIndex, TRUE);
            if (FAILED(Hr))
                return Hr;
            return QueryClasses(&Parsed, Result);
        }
        if (ProgId == NULL || lstrcmpiW(ProgId, L"EventSystem.EventSubscriptionCollection") != 0)
            return E_NOTIMPL;
        Hr = ParseCriteria(Criteria != NULL ? Criteria : L"", &Parsed, ErrorIndex, FALSE);
        if (FAILED(Hr))
            return Hr;

        Binding = ConnectService();
        if (Binding == NULL)
            return HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);
        RpcTryExcept
        {
            Error = Client_EsrQuerySubscriptions(Binding, &Count, &Records);
        }
        RpcExcept(EXCEPTION_EXECUTE_HANDLER)
        {
            Error = ERROR_SERVICE_NOT_ACTIVE;
        }
        RpcEndExcept;
        RpcBindingFree(&Binding);
        if (Error != ERROR_SUCCESS)
            return HRESULT_FROM_WIN32(Error);

        Collection = new ObjectCollection();
        if (Collection == NULL)
            Hr = E_OUTOFMEMORY;
        for (i = 0; SUCCEEDED(Hr) && i < Count; i++)
        {
            Subscription *Sub;

            Sub = Subscription::FromRecord(&Records[i]);
            if (Sub == NULL)
                continue;
            if (Matches(Sub, NULL, &Parsed))
                Hr = Collection->AddItem(Records[i].pszId, static_cast<IEsEventSubscription *>(Sub));
            Sub->Release();
        }
        FreeRecords(Records, Count);
        if (FAILED(Hr))
        {
            if (Collection != NULL)
                Collection->Release();
            return Hr;
        }
        *Result = static_cast<IEsEventObjectCollection *>(Collection);
        return S_OK;
    }

    STDMETHODIMP get_EventObjectChangeEventClassID(BSTR *ClassId) override
    {
        *ClassId = SysAllocString(L"{D0565000-9DF4-11D1-A281-00C04FCA0AA7}");
        return *ClassId != NULL ? S_OK : E_OUTOFMEMORY;
    }

    STDMETHODIMP Store(BSTR ProgId, IUnknown *Object) override
    {
        IEsEventSubscription *Sub = NULL;
        IUnknown *Marker = NULL;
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

        /* A subscription found by a query cannot be stored again through the same object */
        if (SUCCEEDED(Object->QueryInterface(IID_EsLoadedMarker, reinterpret_cast<void **>(&Marker))))
        {
            Marker->Release();
            return E_UNEXPECTED;
        }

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

    static VOID FreeRecords(ES_SUB_INFO *Records, DWORD Count)
    {
        DWORD i;

        for (i = 0; i < Count; i++)
        {
            midl_user_free(Records[i].pszId);
            midl_user_free(Records[i].pszEventClass);
            midl_user_free(Records[i].pszName);
            midl_user_free(Records[i].pszPublisher);
            midl_user_free(Records[i].pszMethod);
            midl_user_free(Records[i].pszSubscriberClsid);
            midl_user_free(Records[i].pszDescription);
            midl_user_free(Records[i].pszMachine);
            midl_user_free(Records[i].pszInterfaceId);
            midl_user_free(Records[i].pszOwner);
            midl_user_free(Records[i].pObject);
        }
        midl_user_free(Records);
    }

    /* Reads one string property of a subscription by its automation name */
    static BOOL ReadField(IEsEventSubscription *Sub, PCWSTR Field, WCHAR *Out, DWORD OutChars)
    {
        BSTR Text = NULL;
        BOOL Flag;
        HRESULT Hr;

        Out[0] = L'\0';
        if (lstrcmpiW(Field, L"SubscriptionID") == 0)
            Hr = Sub->get_SubscriptionID(&Text);
        else if (lstrcmpiW(Field, L"SubscriptionName") == 0)
            Hr = Sub->get_SubscriptionName(&Text);
        else if (lstrcmpiW(Field, L"PublisherID") == 0)
            Hr = Sub->get_PublisherID(&Text);
        else if (lstrcmpiW(Field, L"EventClassID") == 0)
            Hr = Sub->get_EventClassID(&Text);
        else if (lstrcmpiW(Field, L"MethodName") == 0)
            Hr = Sub->get_MethodName(&Text);
        else if (lstrcmpiW(Field, L"SubscriberCLSID") == 0)
            Hr = Sub->get_SubscriberCLSID(&Text);
        else if (lstrcmpiW(Field, L"OwnerSID") == 0)
            Hr = Sub->get_OwnerSID(&Text);
        else if (lstrcmpiW(Field, L"Description") == 0)
            Hr = Sub->get_Description(&Text);
        else if (lstrcmpiW(Field, L"MachineName") == 0)
            Hr = Sub->get_MachineName(&Text);
        else if (lstrcmpiW(Field, L"InterfaceID") == 0)
            Hr = Sub->get_InterfaceID(&Text);
        else if (lstrcmpiW(Field, L"PerUser") == 0)
        {
            Hr = Sub->get_PerUser(&Flag);
            if (SUCCEEDED(Hr))
                lstrcpynW(Out, Flag ? L"TRUE" : L"FALSE", OutChars);
            return SUCCEEDED(Hr);
        }
        else if (lstrcmpiW(Field, L"Enabled") == 0)
        {
            Hr = Sub->get_Enabled(&Flag);
            if (SUCCEEDED(Hr))
                lstrcpynW(Out, Flag ? L"TRUE" : L"FALSE", OutChars);
            return SUCCEEDED(Hr);
        }
        else
            return FALSE;

        if (FAILED(Hr))
            return FALSE;
        lstrcpynW(Out, Text != NULL ? Text : L"", OutChars);
        SysFreeString(Text);
        return TRUE;
    }

    static BOOL IsSpace(WCHAR Ch) { return Ch == L' ' || Ch == L'\t'; }

    struct Term
    {
        WCHAR Field[64];
        WCHAR Value[256];
        BOOL Negate;
        DWORD Group;
    };

    struct QueryTerms
    {
        BOOL All;
        DWORD Count;
        Term Terms[8];
    };

    static BOOL IsBooleanField(PCWSTR Field)
    {
        return lstrcmpiW(Field, L"PerUser") == 0 || lstrcmpiW(Field, L"Enabled") == 0;
    }

    static BOOL IsKnownField(IEsEventSubscription *Probe, PCWSTR Field)
    {
        WCHAR Scratch[4];

        return ReadField(Probe, Field, Scratch, 4);
    }

    /* Field == value / Field != value terms joined by AND or OR; ALL stands alone. Failures carry the Win11 codes and text index */
    static HRESULT ParseCriteria(PCWSTR Text, QueryTerms *Out, int *ErrorIndex, BOOL Classes)
    {
        PCWSTR Cursor = Text;
        DWORD Group = 0;
        Subscription *Probe;

        ZeroMemory(Out, sizeof(*Out));
        *ErrorIndex = 0;
        while (IsSpace(*Cursor))
            Cursor++;
        if (*Cursor == L'\0')
            return E_INVALIDARG;

        if ((Cursor[0] == L'A' || Cursor[0] == L'a') && (Cursor[1] == L'L' || Cursor[1] == L'l') &&
            (Cursor[2] == L'L' || Cursor[2] == L'l') && (Cursor[3] == L'\0' || IsSpace(Cursor[3])))
        {
            PCWSTR Rest = Cursor + 3;

            while (IsSpace(*Rest))
                Rest++;
            if (*Rest != L'\0')
            {
                *ErrorIndex = static_cast<int>(Rest - Text);
                return EVENT_E_QUERY_SYNTAX;
            }
            Out->All = TRUE;
            return S_OK;
        }

        Probe = new Subscription();
        if (Probe == NULL)
            return E_OUTOFMEMORY;

        for (;;)
        {
            Term *T;
            PCWSTR Start = Cursor;
            DWORD Length = 0;

            if (Out->Count == 8)
            {
                Probe->Release();
                *ErrorIndex = static_cast<int>(Cursor - Text);
                return EVENT_E_QUERY_SYNTAX;
            }
            T = &Out->Terms[Out->Count];
            T->Group = Group;

            while (*Cursor != L'\0' && !IsSpace(*Cursor) && *Cursor != L'=' && *Cursor != L'!' && Length < 63)
                T->Field[Length++] = *Cursor++;
            T->Field[Length] = L'\0';
            while (IsSpace(*Cursor))
                Cursor++;
            if (Length == 0 || (*Cursor != L'=' && *Cursor != L'!') || Cursor[1] != L'=')
            {
                Probe->Release();
                *ErrorIndex = static_cast<int>(Start - Text);
                return EVENT_E_QUERY_SYNTAX;
            }
            DWORD ClassSlot;

            if (Classes ? !EventClassRecord::FieldSlot(T->Field, &ClassSlot) : !IsKnownField(Probe, T->Field))
            {
                Probe->Release();
                *ErrorIndex = static_cast<int>(Start - Text);
                return EVENT_E_QUERY_FIELD;
            }
            T->Negate = *Cursor == L'!';
            Cursor += 2;
            while (IsSpace(*Cursor))
                Cursor++;

            Start = Cursor;
            Length = 0;
            if (*Cursor == L'"' || *Cursor == L'\'')
            {
                WCHAR Quote = *Cursor++;

                while (*Cursor != L'\0' && *Cursor != Quote && Length < 255)
                    T->Value[Length++] = *Cursor++;
                if (*Cursor != Quote)
                {
                    Probe->Release();
                    *ErrorIndex = static_cast<int>(Start - Text);
                    return EVENT_E_QUERY_SYNTAX;
                }
                Cursor++;
            }
            else
            {
                while (*Cursor != L'\0' && !IsSpace(*Cursor) && Length < 255)
                    T->Value[Length++] = *Cursor++;
            }
            T->Value[Length] = L'\0';
            if (Length == 0 && *Start != L'"' && *Start != L'\'')
            {
                Probe->Release();
                *ErrorIndex = static_cast<int>(Start - Text);
                return EVENT_E_QUERY_SYNTAX;
            }
            if (IsBooleanField(T->Field) && lstrcmpiW(T->Value, L"TRUE") != 0 && lstrcmpiW(T->Value, L"FALSE") != 0)
            {
                Probe->Release();
                *ErrorIndex = static_cast<int>(Start - Text);
                /* Win11 rejects a number as a type mismatch and any other word as a syntax error */
                return (T->Value[0] >= L'0' && T->Value[0] <= L'9') ? TYPE_E_TYPEMISMATCH : EVENT_E_QUERY_SYNTAX;
            }
            Out->Count++;

            while (IsSpace(*Cursor))
                Cursor++;
            if (*Cursor == L'\0')
                break;
            if ((Cursor[0] == L'A' || Cursor[0] == L'a') && (Cursor[1] == L'N' || Cursor[1] == L'n') &&
                (Cursor[2] == L'D' || Cursor[2] == L'd') && IsSpace(Cursor[3]))
                Cursor += 3;
            else if ((Cursor[0] == L'O' || Cursor[0] == L'o') && (Cursor[1] == L'R' || Cursor[1] == L'r') && IsSpace(Cursor[2]))
            {
                Cursor += 2;
                Group++;
            }
            else
            {
                Probe->Release();
                *ErrorIndex = static_cast<int>(Cursor - Text);
                return EVENT_E_QUERY_SYNTAX;
            }
            while (IsSpace(*Cursor))
                Cursor++;
        }
        Probe->Release();
        return S_OK;
    }

    /* The terms of one OR group must all hold; the subscription matches when any group does */
    static BOOL Matches(IEsEventSubscription *Sub, EventClassRecord *Class, const QueryTerms *Query)
    {
        DWORD Group;
        DWORD i;

        if (Query->All)
            return TRUE;
        for (Group = 0; Group <= Query->Terms[Query->Count - 1].Group; Group++)
        {
            BOOL GroupOk = TRUE;

            for (i = 0; i < Query->Count; i++)
            {
                const Term *T = &Query->Terms[i];
                WCHAR Have[256];

                if (T->Group != Group)
                    continue;
                BOOL Readable;
                DWORD Slot;

                if (Class != NULL)
                {
                    Readable = EventClassRecord::FieldSlot(T->Field, &Slot);
                    if (Readable)
                        lstrcpynW(Have, Class->Text(Slot), 256);
                }
                else
                {
                    Readable = ReadField(Sub, T->Field, Have, 256);
                }
                if (!Readable || (lstrcmpiW(Have, T->Value) == 0) == (T->Negate != FALSE))
                {
                    GroupOk = FALSE;
                    break;
                }
            }
            if (GroupOk)
                return TRUE;
        }
        return FALSE;
    }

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
static const PCWSTR OnNowMethods[] = {L"OnACPower", L"OnBatteryPower", L"BatteryLow"};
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
        Error = FireOnWorker(Binding, m_Info->ClsidText, m_Info->Methods[Id - 1], Params->cArgs, Args, &RpcFailed);
        RpcBindingFree(&Binding);
        /* The service answers with the aggregate event HRESULT, so success and informational codes pass through */
        return RpcFailed ? HRESULT_FROM_WIN32(Error) : static_cast<HRESULT>(Error);
    }

private:
    struct FireCall
    {
        handle_t Binding;
        PCWSTR ClassId;
        PCWSTR Method;
        DWORD ArgCount;
        ES_FIRE_ARG *Args;
        HANDLE Token;
        DWORD Error;
        BOOL RpcFailed;
    };

    static DWORD WINAPI FireThread(LPVOID Context)
    {
        FireCall *Call = static_cast<FireCall *>(Context);
        BOOL Impersonating = Call->Token != NULL && SetThreadToken(NULL, Call->Token);

        RpcTryExcept
        {
            Call->Error = Client_EsrFire(Call->Binding, const_cast<PWSTR>(Call->ClassId), const_cast<PWSTR>(Call->Method),
                                         Call->ArgCount, Call->Args);
        }
        RpcExcept(EXCEPTION_EXECUTE_HANDLER)
        {
            Call->Error = ERROR_SERVICE_NOT_ACTIVE;
            Call->RpcFailed = TRUE;
        }
        RpcEndExcept;
        if (Impersonating)
            SetThreadToken(NULL, NULL);
        return 0;
    }

    /* The call runs on a worker while the caller waits in a COM wait, so a publisher on an STA thread still receives callbacks for its own subscribers */
    static DWORD FireOnWorker(handle_t Binding, PCWSTR ClassId, PCWSTR Method, DWORD ArgCount, ES_FIRE_ARG *Args, BOOL *RpcFailed)
    {
        FireCall Call = {Binding, ClassId, Method, ArgCount, Args, NULL, ERROR_SERVICE_NOT_ACTIVE, TRUE};
        HANDLE Thread;
        DWORD Index;

        /* A publisher that impersonates keeps its identity on the worker */
        if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_DUPLICATE, TRUE, &Call.Token))
            Call.Token = NULL;
        Call.RpcFailed = FALSE;
        Thread = CreateThread(NULL, 0, FireThread, &Call, 0, NULL);
        if (Thread == NULL)
        {
            if (Call.Token != NULL)
                CloseHandle(Call.Token);
            *RpcFailed = TRUE;
            return GetLastError();
        }
        if (FAILED(CoWaitForMultipleHandles(COWAIT_DISPATCH_CALLS, INFINITE, 1, &Thread, &Index)))
            WaitForSingleObject(Thread, INFINITE);
        CloseHandle(Thread);
        if (Call.Token != NULL)
            CloseHandle(Call.Token);
        *RpcFailed = Call.RpcFailed;
        return Call.Error;
    }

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
