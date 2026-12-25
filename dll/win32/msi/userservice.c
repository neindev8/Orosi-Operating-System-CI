/*
 * PROJECT:     Orosi Windows Installer
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Asks the installer service to register the products of a user
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <stdarg.h>

#define COBJMACROS

#include "windef.h"
#include "winbase.h"
#include "winerror.h"
#include "winreg.h"
#include "winsvc.h"
#include "winuser.h"
#include "objbase.h"
#include "rpc.h"
#include "wine/debug.h"
#include "wine/exception.h"
#include "msi.h"
#include "msidefs.h"
#include "msipriv.h"
#include "msiuser_c.h"

WINE_DEFAULT_DEBUG_CHANNEL(msi);

static const SID local_system = { SID_REVISION, 1, { SECURITY_NT_AUTHORITY }, { SECURITY_LOCAL_SYSTEM_RID } };

BOOL msi_registers_through_service(MSIPACKAGE *package)
{
    return package->Context == MSIINSTALLCONTEXT_USERUNMANAGED && !msi_process_is_administrator();
}

static UINT start_service(void)
{
    SERVICE_STATUS status;
    SC_HANDLE manager, service;
    UINT i, r = ERROR_SUCCESS;

    if (!(manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT)))
        return GetLastError();
    service = OpenServiceW(manager, L"MSIServer", SERVICE_START | SERVICE_QUERY_STATUS);
    if (!service)
    {
        r = GetLastError();
        CloseServiceHandle(manager);
        return r;
    }
    if (!StartServiceW(service, 0, NULL) && (r = GetLastError()) == ERROR_SERVICE_ALREADY_RUNNING)
        r = ERROR_SUCCESS;
    for (i = 0; r == ERROR_SUCCESS; i++)
    {
        if (!QueryServiceStatus(service, &status))
            r = GetLastError();
        else if (status.dwCurrentState == SERVICE_RUNNING)
            break;
        else if (status.dwCurrentState != SERVICE_START_PENDING || i == 300)
            r = ERROR_INSTALL_SERVICE_FAILURE;
        else
            Sleep(100);
    }
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return r;
}

static UINT bind_service(handle_t *binding)
{
    RPC_SECURITY_QOS_V3_W qos = { RPC_C_SECURITY_QOS_VERSION_3, RPC_C_QOS_CAPABILITIES_DEFAULT,
                                  RPC_C_QOS_IDENTITY_DYNAMIC, RPC_C_IMP_LEVEL_IMPERSONATE, 0, { NULL },
                                  (PSID)&local_system };
    WCHAR protocol[] = L"ncalrpc", endpoint[] = MSIUSER_ENDPOINT;
    RPC_WSTR text;
    UINT r;

    *binding = NULL;
    if ((r = start_service()))
    {
        WARN("the installer service does not start: %u\n", r);
        return r;
    }
    if ((r = RpcStringBindingComposeW(NULL, protocol, NULL, endpoint, NULL, &text)))
        return r;
    r = RpcBindingFromStringBindingW(text, binding);
    RpcStringFreeW(&text);
    if (r)
        return r;
    if ((r = RpcBindingSetAuthInfoExW(*binding, NULL, RPC_C_AUTHN_LEVEL_NONE, RPC_C_AUTHN_WINNT, NULL, 0,
                                      (RPC_SECURITY_QOS *)&qos)))
        RpcBindingFree(binding);
    return r;
}

static LONG WINAPI rpc_filter(EXCEPTION_POINTERS *pointers)
{
    return I_RpcExceptionFilter(pointers->ExceptionRecord->ExceptionCode);
}

static void set_string(MSIUSER_STRING *string, WCHAR *value)
{
    string->Buffer = value;
    string->Length = value ? lstrlenW(value) : 0;
    if (string->Length > MSIUSER_MAX_STRING)
        string->Length = MSIUSER_MAX_STRING;
}

static BOOL set_path(MSIUSER_PATH *path, const WCHAR *value)
{
    path->Buffer = (WCHAR *)value;
    path->Length = value ? lstrlenW(value) : 0;
    return path->Length <= MSIUSER_MAX_PATH;
}

/* The database holds the package open for writing, and the service does not read a file that can change */
static BOOL copy_package(const WCHAR *package, WCHAR *copy)
{
    WCHAR folder[MAX_PATH];

    if (!GetTempPathW(ARRAY_SIZE(folder), folder) || !GetTempFileNameW(folder, L"msi", 0, copy))
        return FALSE;
    return CopyFileW(package, copy, FALSE);
}

UINT msi_service_register_product(MSIPACKAGE *package)
{
    MSIUSER_PRODUCT product;
    const struct
    {
        const WCHAR *property;
        MSIUSER_STRING *value;
    } strings[] =
    {
        { L"ARPAUTHORIZEDCDFPREFIX", &product.AuthorizedCdfPrefix },
        { L"ARPCOMMENTS", &product.Comments },
        { L"ARPCONTACT", &product.Contact },
        { L"ARPHELPLINK", &product.HelpLink },
        { L"ARPHELPTELEPHONE", &product.HelpTelephone },
        { L"ARPINSTALLLOCATION", &product.InstallLocation },
        { L"ARPREADME", &product.Readme },
        { L"ARPSIZE", &product.Size },
        { L"ARPURLINFOABOUT", &product.UrlInfoAbout },
        { L"ARPURLUPDATEINFO", &product.UrlUpdateInfo },
        { L"COMPANYNAME", &product.RegCompany },
        { L"Manufacturer", &product.Publisher },
        { L"ProductID", &product.ProductId },
        { L"ProductName", &product.DisplayName },
        { L"ProductVersion", &product.DisplayVersion },
        { L"SourceDir", &product.InstallSource },
        { L"USERNAME", &product.RegOwner },
    };
    WCHAR *upgrade_code, copy[MAX_PATH];
    handle_t binding;
    UINT i, r;

    copy[0] = 0;
    memset(&product, 0, sizeof(product));
    if (FAILED(CLSIDFromString(package->ProductCode, &product.ProductCode)))
        return ERROR_INSTALL_PACKAGE_INVALID;
    upgrade_code = msi_dup_property(package->db, L"UpgradeCode");
    if (upgrade_code && FAILED(CLSIDFromString(upgrade_code, &product.UpgradeCode)))
        memset(&product.UpgradeCode, 0, sizeof(product.UpgradeCode));
    free(upgrade_code);

    product.Platform = package->platform == PLATFORM_INTEL ? MsiUserPlatformX86 : MsiUserPlatformX64;
    if (msi_get_property_int(package->db, L"ARPSYSTEMCOMPONENT", 0)) product.Flags |= MSIUSER_SYSTEM_COMPONENT;
    if (msi_get_property_int(package->db, L"ARPNOREMOVE", 0)) product.Flags |= MSIUSER_NO_REMOVE;
    if (msi_get_property_int(package->db, L"ARPNOREPAIR", 0)) product.Flags |= MSIUSER_NO_REPAIR;
    if (msi_get_property_int(package->db, L"ARPNOMODIFY", 0)) product.Flags |= MSIUSER_NO_MODIFY;
    product.Language = msi_get_property_int(package->db, L"ProductLanguage", 0);
    product.EstimatedSize = msi_get_estimated_size(package);
    for (i = 0; i < ARRAY_SIZE(strings); i++)
        set_string(strings[i].value, msi_dup_property(package->db, strings[i].property));
    if (product.DisplayVersion.Buffer)
        product.Version = msi_version_str_to_dword(product.DisplayVersion.Buffer);

    if (!copy_package(package->localfile, copy))
        r = GetLastError();
    else if (!(r = bind_service(&binding)))
    {
        __TRY
        {
            set_path(&product.Package, copy);
            r = RMsiUserRegisterProduct(binding, &product);
        }
        __EXCEPT(rpc_filter)
        {
            r = GetExceptionCode();
        }
        __ENDTRY
        RpcBindingFree(&binding);
    }
    if (r)
        WARN("product %s is not registered: %u\n", debugstr_w(package->ProductCode), r);
    if (copy[0])
        DeleteFileW(copy);
    for (i = 0; i < ARRAY_SIZE(strings); i++)
        free(strings[i].value->Buffer);
    return r;
}

/* Components or features on their way to the service */
struct service_batch
{
    MSIPACKAGE *package;
    UINT count;
    UINT chars;
    BOOL features;
    union
    {
        MSIUSER_COMPONENT components[MSIUSER_MAX_BATCH];
        MSIUSER_FEATURE features[MSIUSER_MAX_BATCH];
    } u;
};

struct service_batch *msi_service_open_batch(MSIPACKAGE *package, BOOL features)
{
    struct service_batch *batch = calloc(1, sizeof(*batch));

    if (batch)
    {
        batch->package = package;
        batch->features = features;
    }
    return batch;
}

static UINT send_batch(struct service_batch *batch)
{
    handle_t binding;
    GUID product;
    UINT r;

    if (FAILED(CLSIDFromString(batch->package->ProductCode, &product)))
        return ERROR_INSTALL_PACKAGE_INVALID;
    if ((r = bind_service(&binding)))
        return r;
    __TRY
    {
        if (batch->features)
            r = RMsiUserSetFeatures(binding, &product, batch->count, batch->u.features);
        else
            r = RMsiUserSetComponents(binding, &product, batch->count, batch->u.components);
    }
    __EXCEPT(rpc_filter)
    {
        r = GetExceptionCode();
    }
    __ENDTRY
    RpcBindingFree(&binding);
    if (r)
        WARN("%s of %s are not registered: %u\n", batch->features ? "features" : "components",
             debugstr_w(batch->package->ProductCode), r);
    return r;
}

UINT msi_service_flush_batch(struct service_batch *batch)
{
    UINT i, r = batch->count ? send_batch(batch) : ERROR_SUCCESS;

    for (i = 0; i < batch->count; i++)
    {
        if (batch->features)
        {
            free(batch->u.features[i].Name.Buffer);
            free(batch->u.features[i].Components.Buffer);
        }
        else
            free(batch->u.components[i].KeyPath.Buffer);
    }
    batch->count = batch->chars = 0;
    return r;
}

UINT msi_service_close_batch(struct service_batch *batch, UINT r)
{
    if (r != ERROR_SUCCESS)
    {
        UINT count = batch->count;

        while (count--)
        {
            if (batch->features)
            {
                free(batch->u.features[count].Name.Buffer);
                free(batch->u.features[count].Components.Buffer);
            }
            else
                free(batch->u.components[count].KeyPath.Buffer);
        }
    }
    else
        r = msi_service_flush_batch(batch);
    free(batch);
    return r;
}

static UINT make_room(struct service_batch *batch, UINT chars)
{
    UINT r;

    if ((batch->count == MSIUSER_MAX_BATCH || (batch->count && batch->chars + chars > 0x20000)) &&
        (r = msi_service_flush_batch(batch)))
        return r;
    batch->chars += chars;
    return ERROR_SUCCESS;
}

UINT msi_service_add_component(struct service_batch *batch, const WCHAR *component, const WCHAR *keypath, DWORD flags)
{
    MSIUSER_COMPONENT request;
    UINT r;

    if (FAILED(CLSIDFromString(component, &request.ComponentId)))
        return ERROR_INSTALL_PACKAGE_INVALID;
    if (!set_path(&request.KeyPath, keypath))
        return ERROR_FILENAME_EXCED_RANGE;
    if ((r = make_room(batch, request.KeyPath.Length)))
        return r;
    if (keypath && !(request.KeyPath.Buffer = wcsdup(keypath)))
        return ERROR_OUTOFMEMORY;
    request.Flags = flags;
    batch->u.components[batch->count++] = request;
    return ERROR_SUCCESS;
}

/* takes ownership of components */
UINT msi_service_add_feature(struct service_batch *batch, const WCHAR *feature, WCHAR *components)
{
    MSIUSER_FEATURE request;
    UINT r = ERROR_SUCCESS;

    if (!set_path(&request.Components, components))
        r = ERROR_FILENAME_EXCED_RANGE;
    else
        r = make_room(batch, request.Components.Length + lstrlenW(feature));
    if (r == ERROR_SUCCESS && !(request.Name.Buffer = wcsdup(feature)))
        r = ERROR_OUTOFMEMORY;
    if (r != ERROR_SUCCESS)
    {
        free(components);
        return r;
    }
    set_string(&request.Name, request.Name.Buffer);
    batch->u.features[batch->count++] = request;
    return ERROR_SUCCESS;
}

UINT msi_service_remove_product(MSIPACKAGE *package)
{
    handle_t binding;
    GUID product;
    UINT r;

    if (FAILED(CLSIDFromString(package->ProductCode, &product)))
        return ERROR_INSTALL_PACKAGE_INVALID;
    if ((r = bind_service(&binding)))
        return r;
    __TRY
    {
        r = RMsiUserRemoveProduct(binding, &product);
    }
    __EXCEPT(rpc_filter)
    {
        r = GetExceptionCode();
    }
    __ENDTRY
    RpcBindingFree(&binding);
    if (r)
        WARN("product %s is not removed: %u\n", debugstr_w(package->ProductCode), r);
    return r;
}
