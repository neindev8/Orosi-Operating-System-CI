/*
 * PROJECT:     Orosi software management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Installer products of the current user and the machine
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "detail.h"

namespace orosi::software::detail {

namespace {

constexpr DWORD ctx_user_managed = 1;
constexpr DWORD ctx_user_unmanaged = 2;
constexpr DWORD ctx_machine = 4;

using EnumProductsExW = UINT(WINAPI*)(LPCWSTR, LPCWSTR, DWORD, DWORD, WCHAR*, DWORD*, LPWSTR, LPDWORD);
using GetProductInfoExW = UINT(WINAPI*)(LPCWSTR, LPCWSTR, DWORD, LPCWSTR, LPWSTR, LPDWORD);

struct MsiApi {
    HMODULE module = nullptr;
    EnumProductsExW enum_products = nullptr;
    GetProductInfoExW product_info = nullptr;
};

const MsiApi& msi_api()
{
    static const MsiApi api = [] {
        MsiApi a;
        a.module = LoadLibraryExW(L"msi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (a.module)
        {
            a.enum_products = reinterpret_cast<EnumProductsExW>(
                reinterpret_cast<void*>(GetProcAddress(a.module, "MsiEnumProductsExW")));
            a.product_info = reinterpret_cast<GetProductInfoExW>(
                reinterpret_cast<void*>(GetProcAddress(a.module, "MsiGetProductInfoExW")));
        }
        return a;
    }();
    return api;
}

std::optional<MsiContext> context_from(DWORD native)
{
    switch (native)
    {
    case ctx_user_managed: return MsiContext::user_managed;
    case ctx_user_unmanaged: return MsiContext::user_unmanaged;
    case ctx_machine: return MsiContext::machine;
    default: return std::nullopt;
    }
}

DWORD native_context(MsiContext context)
{
    switch (context)
    {
    case MsiContext::user_managed: return ctx_user_managed;
    case MsiContext::user_unmanaged: return ctx_user_unmanaged;
    default: return ctx_machine;
    }
}

bool same_sid(const std::wstring& a, const std::wstring& b)
{
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

} // namespace

MsiView query_msi_products()
{
    MsiView view;
    const MsiApi& api = msi_api();

    if (!api.enum_products || !api.product_info)
    {
        view.error = make_error_code(errc::source_unavailable);
        return view;
    }

    DWORD damaged = 0;
    for (DWORD index = 0; index < 100000; index++)
    {
        WCHAR code[39] = {};
        WCHAR sid[256] = {};
        DWORD sid_chars = static_cast<DWORD>(std::size(sid));
        DWORD context = 0;

        UINT rc = api.enum_products(nullptr, nullptr, ctx_user_managed | ctx_user_unmanaged | ctx_machine,
                                    index, code, &context, sid, &sid_chars);
        if (rc == ERROR_NO_MORE_ITEMS)
        {
            view.available = true;
            return view;
        }
        if (rc == ERROR_MORE_DATA)
            continue;
        if (rc == ERROR_BAD_CONFIGURATION && damaged < 64)
        {
            damaged++;
            view.error = std::error_code(static_cast<int>(rc), std::system_category());
            continue;
        }
        if (rc != ERROR_SUCCESS)
        {
            view.error = std::error_code(static_cast<int>(rc), std::system_category());
            return view;
        }
        std::optional<GUID> guid = parse_guid(code);
        std::optional<MsiContext> ctx = context_from(context);
        if (guid && ctx)
            view.products.push_back({*guid, *ctx, *ctx == MsiContext::machine ? std::wstring() : std::wstring(sid)});
    }
    view.error = make_error_code(errc::partial_inventory);
    return view;
}

std::optional<MsiContext> msi_context_for(const MsiView& msi, const GUID& code, Scope scope, const std::wstring& sid)
{
    std::optional<MsiContext> found;

    for (const MsiProduct& p : msi.products)
    {
        if (!IsEqualGUID(p.code, code))
            continue;
        if (scope == Scope::machine && p.context == MsiContext::machine)
            return MsiContext::machine;
        if (scope == Scope::current_user && p.context != MsiContext::machine && same_sid(p.user_sid, sid))
        {
            if (p.context == MsiContext::user_managed)
                return MsiContext::user_managed;
            found = p.context;
        }
    }
    return found;
}

bool msi_product_known(const GUID& code, MsiContext context, const std::wstring& sid, std::error_code& error)
{
    const MsiApi& api = msi_api();

    error.clear();
    if (!api.product_info)
    {
        error = make_error_code(errc::source_unavailable);
        return false;
    }
    std::wstring text = guid_text(code);
    WCHAR state[16] = {};
    DWORD chars = static_cast<DWORD>(std::size(state));
    UINT rc = api.product_info(text.c_str(), context == MsiContext::machine ? nullptr : sid.c_str(),
                               native_context(context), L"State", state, &chars);
    if (rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA || rc == ERROR_UNKNOWN_PROPERTY)
        return true;
    if (rc != ERROR_UNKNOWN_PRODUCT)
        error = std::error_code(static_cast<int>(rc), std::system_category());
    return false;
}

} // namespace orosi::software::detail
