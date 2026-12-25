/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Keyed mutex of a Direct3D 11 texture
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <initguid.h>
#include <d3d11.h>
#include <dxgi1_2.h>

typedef HRESULT (WINAPI *CREATE_DEVICE)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *,
                                         UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

struct WAITER
{
    IDXGIKeyedMutex *Mutex;
    UINT64 Key;
    DWORD Timeout;
    HRESULT Result;
};

static DWORD WINAPI AcquireThread(PVOID Context)
{
    WAITER *Waiter = static_cast<WAITER *>(Context);
    Waiter->Result = Waiter->Mutex->AcquireSync(Waiter->Key, Waiter->Timeout);
    return 0;
}

static ID3D11Texture2D *CreateTexture(ID3D11Device *Device, UINT Misc)
{
    D3D11_TEXTURE2D_DESC Desc = {32, 32, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, Misc};
    ID3D11Texture2D *Texture = NULL;
    HRESULT Hr = Device->CreateTexture2D(&Desc, NULL, &Texture);

    ok(Hr == S_OK, "misc %#x: CreateTexture2D %#lx\n", Misc, Hr);
    return Texture;
}

static void TestKeys(IDXGIKeyedMutex *Mutex)
{
    DWORD Start, Elapsed;
    HRESULT Hr;

    Hr = Mutex->ReleaseSync(0);
    ok(Hr == DXGI_ERROR_INVALID_CALL, "release of a free mutex %#lx\n", Hr);
    Hr = Mutex->AcquireSync(1, 0);
    ok(Hr == static_cast<HRESULT>(WAIT_TIMEOUT), "wrong first key %#lx\n", Hr);
    Hr = Mutex->AcquireSync(0, 0);
    ok(Hr == S_OK, "first key %#lx\n", Hr);
    Hr = Mutex->AcquireSync(0, 0);
    ok(Hr == DXGI_ERROR_INVALID_CALL, "second acquire %#lx\n", Hr);
    Hr = Mutex->AcquireSync(1, 0);
    ok(Hr == DXGI_ERROR_INVALID_CALL, "second acquire with another key %#lx\n", Hr);
    Hr = Mutex->ReleaseSync(5);
    ok(Hr == S_OK, "release %#lx\n", Hr);
    Start = GetTickCount();
    Hr = Mutex->AcquireSync(0, 200);
    Elapsed = GetTickCount() - Start;
    ok(Hr == static_cast<HRESULT>(WAIT_TIMEOUT), "old key %#lx\n", Hr);
    ok(Elapsed >= 150 && Elapsed < 5000, "waited %lu ms\n", Elapsed);
    Hr = Mutex->AcquireSync(5, INFINITE);
    ok(Hr == S_OK, "new key %#lx\n", Hr);
    Hr = Mutex->ReleaseSync(0);
    ok(Hr == S_OK, "second release %#lx\n", Hr);
}

static void TestThreads(IDXGIKeyedMutex *Mutex)
{
    WAITER Waiter = {Mutex, 9, 10000, E_FAIL};
    HANDLE Thread;
    HRESULT Hr;

    Hr = Mutex->AcquireSync(0, 0);
    ok(Hr == S_OK, "acquire %#lx\n", Hr);
    Thread = CreateThread(NULL, 0, AcquireThread, &Waiter, 0, NULL);
    ok(WaitForSingleObject(Thread, 1000) == WAIT_OBJECT_0, "acquire in a second thread waits while the mutex is held\n");
    WaitForSingleObject(Thread, INFINITE);
    CloseHandle(Thread);
    ok(Waiter.Result == DXGI_ERROR_INVALID_CALL, "second thread %#lx\n", Waiter.Result);
    Hr = Mutex->ReleaseSync(0);
    ok(Hr == S_OK, "release %#lx\n", Hr);
}

static void TestDevice(ID3D11Device *Device)
{
    static const GUID Tag = {0x5e0c1a35, 0x1b0f, 0x4d0e, {0x90, 0x11, 0x4b, 0x1c, 0x2a, 0x33, 0x07, 0x61}};
    UINT Value = 7, Read = 0, Size = sizeof(Read);
    IDXGIKeyedMutex *Mutex = NULL, *Again = NULL;
    ID3D11Texture2D *Texture, *Back = NULL;
    IDXGIDevice *Dxgi = NULL;
    HRESULT Hr;

    Texture = CreateTexture(Device, 0);
    if (Texture)
    {
        Mutex = reinterpret_cast<IDXGIKeyedMutex *>(0xdead);
        Hr = Texture->QueryInterface(IID_IDXGIKeyedMutex, reinterpret_cast<void **>(&Mutex));
        ok(Hr == E_NOINTERFACE && !Mutex, "texture without the flag %#lx %p\n", Hr, Mutex);
        Texture->Release();
    }

    Mutex = NULL;
    Texture = CreateTexture(Device, D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE);
    if (!Texture)
        return;
    Hr = Texture->QueryInterface(IID_IDXGIKeyedMutex, reinterpret_cast<void **>(&Mutex));
    ok(Hr == S_OK && Mutex, "keyed mutex %#lx\n", Hr);
    if (!Mutex)
    {
        Texture->Release();
        return;
    }
    Hr = Mutex->QueryInterface(IID_ID3D11Texture2D, reinterpret_cast<void **>(&Back));
    ok(Hr == S_OK && Back == Texture, "texture of the mutex %#lx\n", Hr);
    if (Back)
        Back->Release();
    Hr = Mutex->QueryInterface(IID_IDXGIKeyedMutex, reinterpret_cast<void **>(&Again));
    ok(Hr == S_OK && Again == Mutex, "mutex of the mutex %#lx\n", Hr);
    if (Again)
        Again->Release();
    Hr = Mutex->GetDevice(IID_IDXGIDevice, reinterpret_cast<void **>(&Dxgi));
    ok(Hr == S_OK && Dxgi, "GetDevice %#lx\n", Hr);
    if (Dxgi)
        Dxgi->Release();
    Hr = Mutex->SetPrivateData(Tag, sizeof(Value), &Value);
    ok(Hr == S_OK, "SetPrivateData %#lx\n", Hr);
    Hr = Mutex->GetPrivateData(Tag, &Size, &Read);
    ok(Hr == S_OK && Read == Value, "GetPrivateData %#lx %u\n", Hr, Read);

    TestKeys(Mutex);
    TestThreads(Mutex);

    /* The mutex keeps the texture alive. */
    Texture->Release();
    Hr = Mutex->AcquireSync(0, 0);
    ok(Hr == S_OK, "acquire after the last release of the texture %#lx\n", Hr);
    Mutex->ReleaseSync(0);
    ok(Mutex->Release() == 0, "references are left\n");
}

START_TEST(keyed_mutex)
{
    static const D3D_DRIVER_TYPE Types[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};
    HMODULE Module = LoadLibraryW(L"d3d11.dll");
    CREATE_DEVICE Create = Module ? reinterpret_cast<CREATE_DEVICE>(GetProcAddress(Module, "D3D11CreateDevice")) : NULL;

    if (!Create)
    {
        skip("d3d11.dll is unavailable\n");
        return;
    }
    for (UINT i = 0; i < ARRAYSIZE(Types); i++)
    {
        ID3D11Device *Device = NULL;
        D3D_FEATURE_LEVEL Level = static_cast<D3D_FEATURE_LEVEL>(0);
        HRESULT Hr = Create(NULL, Types[i], NULL, 0, NULL, 0, D3D11_SDK_VERSION, &Device, &Level, NULL);

        trace("driver type %d: device %#lx, level %#x\n", Types[i], Hr, Level);
        if (FAILED(Hr) || Level < D3D_FEATURE_LEVEL_10_0)
            skip("driver type %d cannot share\n", Types[i]);
        else
            TestDevice(Device);
        if (Device)
            Device->Release();
    }
    FreeLibrary(Module);
}
