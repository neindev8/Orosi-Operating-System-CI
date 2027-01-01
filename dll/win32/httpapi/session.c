/*
 * PROJECT:     LiberNT HTTP Server API
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Process initialization, server sessions and URL group ownership
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <http.h>
#include <windows.h>

#define HTTP_MAX_OBJECTS 4096

typedef struct _HTTP_OBJECT
{
    HTTP_OPAQUE_ID Id;
    HTTP_SERVER_SESSION_ID Parent;
} HTTP_OBJECT;

static SRWLOCK HttpLock = SRWLOCK_INIT;
static ULONG ServerReferences, ConfigReferences;
static HTTP_OBJECT Objects[HTTP_MAX_OBJECTS];
static HTTP_OPAQUE_ID NextId = 1;

static BOOL
HttpValidVersion(HTTPAPI_VERSION Version)
{
    return Version.HttpApiMinorVersion == 0 &&
           (Version.HttpApiMajorVersion == 1 || Version.HttpApiMajorVersion == 2);
}

ULONG WINAPI
HttpInitialize(HTTPAPI_VERSION Version, ULONG Flags, void *Reserved)
{
    ULONG Error = ERROR_SUCCESS;

    if (!HttpValidVersion(Version))
        return ERROR_INVALID_DLL;
    if (Reserved || (Flags & ~(HTTP_INITIALIZE_SERVER | HTTP_INITIALIZE_CONFIG)))
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&HttpLock);
    if (((Flags & HTTP_INITIALIZE_SERVER) && ServerReferences == MAXDWORD) ||
        ((Flags & HTTP_INITIALIZE_CONFIG) && ConfigReferences == MAXDWORD))
        Error = ERROR_ARITHMETIC_OVERFLOW;
    else
    {
        if (Flags & HTTP_INITIALIZE_SERVER)
            ServerReferences++;
        if (Flags & HTTP_INITIALIZE_CONFIG)
            ConfigReferences++;
    }
    ReleaseSRWLockExclusive(&HttpLock);
    return Error;
}

ULONG WINAPI
HttpTerminate(ULONG Flags, void *Reserved)
{
    if (Reserved || (Flags & ~(HTTP_INITIALIZE_SERVER | HTTP_INITIALIZE_CONFIG)))
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&HttpLock);
    if ((Flags & HTTP_INITIALIZE_CONFIG) && ConfigReferences)
        ConfigReferences--;
    if ((Flags & HTTP_INITIALIZE_SERVER) && ServerReferences && !--ServerReferences)
        ZeroMemory(Objects, sizeof(Objects));
    ReleaseSRWLockExclusive(&HttpLock);
    return ERROR_SUCCESS;
}

static HTTP_OBJECT *
HttpLookupLocked(HTTP_OPAQUE_ID Id, BOOL Group)
{
    ULONG Index;

    if (Id)
    {
        for (Index = 0; Index < HTTP_MAX_OBJECTS; Index++)
        {
            if (Objects[Index].Id == Id && (Objects[Index].Parent != 0) == Group)
                return &Objects[Index];
        }
    }
    return NULL;
}

static ULONG
HttpCreateObject(HTTP_SERVER_SESSION_ID Parent, HTTP_OPAQUE_ID *Id, BOOL ValidVersion)
{
    ULONG Index;
    ULONG Error = ERROR_NO_SYSTEM_RESOURCES;
    HTTP_OPAQUE_ID Created = 0;

    if (!Id)
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&HttpLock);
    if (!ServerReferences)
        Error = ERROR_INVALID_HANDLE;
    else if (!ValidVersion)
        Error = ERROR_REVISION_MISMATCH;
    else if (Parent && !HttpLookupLocked(Parent, FALSE))
        Error = ERROR_INVALID_PARAMETER;
    else if (NextId)
    {
        for (Index = 0; Index < HTTP_MAX_OBJECTS; Index++)
        {
            if (!Objects[Index].Id)
            {
                Objects[Index].Parent = Parent;
                Objects[Index].Id = Created = NextId++;
                Error = ERROR_SUCCESS;
                break;
            }
        }
    }
    ReleaseSRWLockExclusive(&HttpLock);
    if (!Error)
        *Id = Created;
    return Error;
}

ULONG WINAPI
HttpCreateServerSession(HTTPAPI_VERSION Version, HTTP_SERVER_SESSION_ID *Id, ULONG Reserved)
{
    if (Reserved)
        return ERROR_INVALID_PARAMETER;
    return HttpCreateObject(0, Id, HttpValidVersion(Version));
}

ULONG WINAPI
HttpCreateUrlGroup(HTTP_SERVER_SESSION_ID Session, HTTP_URL_GROUP_ID *Id, ULONG Reserved)
{
    if (!Session || Reserved)
        return ERROR_INVALID_PARAMETER;
    return HttpCreateObject(Session, Id, TRUE);
}

static ULONG
HttpCloseObject(HTTP_OPAQUE_ID Id, BOOL Group)
{
    HTTP_OBJECT *Object;
    ULONG Index, Error;

    AcquireSRWLockExclusive(&HttpLock);
    Object = HttpLookupLocked(Id, Group);
    if (!Object)
        Error = ServerReferences ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE;
    else
    {
        if (!Group)
        {
            for (Index = 0; Index < HTTP_MAX_OBJECTS; Index++)
            {
                if (Objects[Index].Parent == Id)
                    ZeroMemory(&Objects[Index], sizeof(Objects[Index]));
            }
        }
        ZeroMemory(Object, sizeof(*Object));
        Error = ERROR_SUCCESS;
    }
    ReleaseSRWLockExclusive(&HttpLock);
    return Error;
}

ULONG WINAPI
HttpCloseServerSession(HTTP_SERVER_SESSION_ID Id)
{
    return HttpCloseObject(Id, FALSE);
}

ULONG WINAPI
HttpCloseUrlGroup(HTTP_URL_GROUP_ID Id)
{
    return HttpCloseObject(Id, TRUE);
}
