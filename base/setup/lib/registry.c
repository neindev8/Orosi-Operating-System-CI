/*
 *  ReactOS kernel
 *  Copyright (C) 2003 ReactOS Team
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with this program; if not, write to the Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */
/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Setup Library
 * FILE:            base/setup/lib/registry.c
 * PURPOSE:         Registry creation functions
 * PROGRAMMERS:     ...
 *                  Hermes Belusca-Maito (hermes.belusca@sfr.fr)
 */

/* INCLUDES *****************************************************************/

#include "precomp.h"
#include "filesup.h"
#include "infsupp.h"
#include "regutil.h"

#include "registry.h"

#define NDEBUG
#include <debug.h>


// #ifdef __REACTOS__
#if 1 // FIXME: Disable if setupapi.h is included in the code...
#define FLG_ADDREG_BINVALUETYPE           0x00000001
#define FLG_ADDREG_NOCLOBBER              0x00000002
#define FLG_ADDREG_DELVAL                 0x00000004
#define FLG_ADDREG_APPEND                 0x00000008
#define FLG_ADDREG_KEYONLY                0x00000010
#define FLG_ADDREG_OVERWRITEONLY          0x00000020
#define FLG_ADDREG_TYPE_SZ                0x00000000
#define FLG_ADDREG_TYPE_MULTI_SZ          0x00010000
#define FLG_ADDREG_TYPE_EXPAND_SZ         0x00020000
#define FLG_ADDREG_TYPE_BINARY           (0x00000000 | FLG_ADDREG_BINVALUETYPE)
#define FLG_ADDREG_TYPE_DWORD            (0x00010000 | FLG_ADDREG_BINVALUETYPE)
#define FLG_ADDREG_TYPE_NONE             (0x00020000 | FLG_ADDREG_BINVALUETYPE)
#define FLG_ADDREG_TYPE_MASK             (0xFFFF0000 | FLG_ADDREG_BINVALUETYPE)
#endif

/* GLOBALS ******************************************************************/

typedef struct _ROOT_KEY
{
    PCWSTR Name;
    PCWSTR MountPoint;
    HANDLE Handle;
} ROOT_KEY, *PROOT_KEY;

ROOT_KEY RootKeys[] =
{
    { L"HKCR", REGISTRY_SETUP_MACHINE L"SOFTWARE\\Classes\\", NULL },   /* "\\Registry\\Machine\\SOFTWARE\\Classes\\" */ // HKEY_CLASSES_ROOT
    { L"HKCU", REGISTRY_SETUP_USER    L".DEFAULT\\"         , NULL },   /* "\\Registry\\User\\.DEFAULT\\" */             // HKEY_CURRENT_USER
    { L"HKLM", REGISTRY_SETUP_MACHINE                       , NULL },   /* "\\Registry\\Machine\\"        */             // HKEY_LOCAL_MACHINE
    { L"HKU" , REGISTRY_SETUP_USER                          , NULL },   /* "\\Registry\\User\\"           */             // HKEY_USERS
#if 0
    { L"HKR", NULL, NULL },
#endif
};

/* FUNCTIONS ****************************************************************/

#define IsPredefKey(HKey)       \
    (((ULONG_PTR)(HKey) & 0xF0000000) == 0x80000000)

#define GetPredefKeyIndex(HKey) \
    ((ULONG_PTR)(HKey) & 0x0FFFFFFF)

HANDLE
GetRootKeyByPredefKey(
    IN HANDLE KeyHandle,
    OUT PCWSTR* RootKeyMountPoint OPTIONAL)
{
    ULONG_PTR Index = GetPredefKeyIndex(KeyHandle);

    if (!IsPredefKey(KeyHandle))
        return NULL;
    if (Index >= ARRAYSIZE(RootKeys))
        return NULL;

    if (RootKeyMountPoint)
        *RootKeyMountPoint = RootKeys[Index].MountPoint;
    return RootKeys[Index].Handle;
}

HANDLE
GetRootKeyByName(
    IN PCWSTR RootKeyName,
    OUT PCWSTR* RootKeyMountPoint OPTIONAL)
{
    UCHAR i;

    for (i = 0; i < ARRAYSIZE(RootKeys); ++i)
    {
        if (!_wcsicmp(RootKeyName, RootKeys[i].Name))
        {
            if (RootKeyMountPoint)
                *RootKeyMountPoint = RootKeys[i].MountPoint;
            return RootKeys[i].Handle;
        }
    }

    return NULL;
}


/***********************************************************************
 *            append_multi_sz_value
 *
 * Append a multisz string to a multisz registry value.
 */
// NOTE: Synced with setupapi/install.c ; see also mkhive/reginf.c
#if 0
static void
append_multi_sz_value (HANDLE hkey,
                       const WCHAR *value,
                       const WCHAR *strings,
                       DWORD str_size )
{
    DWORD size, type, total;
    WCHAR *buffer, *p;

    if (RegQueryValueExW( hkey, value, NULL, &type, NULL, &size )) return;
    if (type != REG_MULTI_SZ) return;

    if (!(buffer = HeapAlloc( GetProcessHeap(), 0, size + str_size * sizeof(WCHAR) ))) return;
    if (RegQueryValueExW( hkey, value, NULL, NULL, (BYTE *)buffer, &size )) goto done;

    /* compare each string against all the existing ones */
    total = size;
    while (*strings)
    {
        int len = strlenW(strings) + 1;

        for (p = buffer; *p; p += strlenW(p) + 1)
            if (!strcmpiW( p, strings )) break;

        if (!*p)  /* not found, need to append it */
        {
            memcpy( p, strings, len * sizeof(WCHAR) );
            p[len] = 0;
            total += len;
        }
        strings += len;
    }
    if (total != size)
    {
        TRACE( "setting value %s to %s\n", debugstr_w(value), debugstr_w(buffer) );
        RegSetValueExW( hkey, value, 0, REG_MULTI_SZ, (BYTE *)buffer, total );
    }
 done:
    HeapFree( GetProcessHeap(), 0, buffer );
}
#endif

/***********************************************************************
 *            delete_multi_sz_value
 *
 * Remove a string from a multisz registry value.
 */
#if 0
static void delete_multi_sz_value( HKEY hkey, const WCHAR *value, const WCHAR *string )
{
    DWORD size, type;
    WCHAR *buffer, *src, *dst;

    if (RegQueryValueExW( hkey, value, NULL, &type, NULL, &size )) return;
    if (type != REG_MULTI_SZ) return;
    /* allocate double the size, one for value before and one for after */
    if (!(buffer = HeapAlloc( GetProcessHeap(), 0, size * 2 * sizeof(WCHAR) ))) return;
    if (RegQueryValueExW( hkey, value, NULL, NULL, (BYTE *)buffer, &size )) goto done;
    src = buffer;
    dst = buffer + size;
    while (*src)
    {
        int len = strlenW(src) + 1;
        if (strcmpiW( src, string ))
        {
            memcpy( dst, src, len * sizeof(WCHAR) );
            dst += len;
        }
        src += len;
    }
    *dst++ = 0;
    if (dst != buffer + 2*size)  /* did we remove something? */
    {
        TRACE( "setting value %s to %s\n", debugstr_w(value), debugstr_w(buffer + size) );
        RegSetValueExW( hkey, value, 0, REG_MULTI_SZ,
                        (BYTE *)(buffer + size), dst - (buffer + size) );
    }
 done:
    HeapFree( GetProcessHeap(), 0, buffer );
}
#endif

/***********************************************************************
 *            do_reg_operation
 *
 * Perform an add/delete registry operation depending on the flags.
 */
static BOOLEAN
do_reg_operation(HANDLE KeyHandle,
                 PUNICODE_STRING ValueName,
                 PINFCONTEXT Context,
                 ULONG Flags)
{
  WCHAR EmptyStr = 0;
  ULONG Type;
  ULONG Size;

  /* FIXME: the deletion below is disabled, so every DelReg section is a no-op */
  if (Flags & FLG_ADDREG_DELVAL)  /* deletion */
    {
#if 0
      if (ValueName)
        {
          RegDeleteValueW( KeyHandle, ValueName );
        }
      else
        {
          RegDeleteKeyW( KeyHandle, NULL );
        }
#endif
      return TRUE;
    }

  if (Flags & FLG_ADDREG_KEYONLY)
    return TRUE;

  if (Flags & (FLG_ADDREG_NOCLOBBER | FLG_ADDREG_OVERWRITEONLY))
    {
      /* An upgrade keeps a value the installed system already has, as setupapi does */
      UNICODE_STRING DefaultName = RTL_CONSTANT_STRING(L"");
      ULONG Length;
      NTSTATUS Status = NtQueryValueKey(KeyHandle, ValueName ? ValueName : &DefaultName,
                                        KeyValueBasicInformation, NULL, 0, &Length);
      BOOLEAN Exists = (Status != STATUS_OBJECT_NAME_NOT_FOUND);

      if (Exists && (Flags & FLG_ADDREG_NOCLOBBER))
        return TRUE;
      if (!Exists && (Flags & FLG_ADDREG_OVERWRITEONLY))
        return TRUE;
    }

  switch (Flags & FLG_ADDREG_TYPE_MASK)
    {
      case FLG_ADDREG_TYPE_SZ:
        Type = REG_SZ;
        break;

      case FLG_ADDREG_TYPE_MULTI_SZ:
        Type = REG_MULTI_SZ;
        break;

      case FLG_ADDREG_TYPE_EXPAND_SZ:
        Type = REG_EXPAND_SZ;
        break;

      case FLG_ADDREG_TYPE_BINARY:
        Type = REG_BINARY;
        break;

      case FLG_ADDREG_TYPE_DWORD:
        Type = REG_DWORD;
        break;

      case FLG_ADDREG_TYPE_NONE:
        Type = REG_NONE;
        break;

      default:
        Type = Flags >> 16;
        break;
    }

  if (!(Flags & FLG_ADDREG_BINVALUETYPE) ||
      (Type == REG_DWORD && SpInfGetFieldCount(Context) == 5))
    {
      PWCHAR Str = NULL;

      if (Type == REG_MULTI_SZ)
        {
          if (!SpInfGetMultiSzField(Context, 5, NULL, 0, &Size))
            Size = 0;

          if (Size)
            {
              Str = (WCHAR*) RtlAllocateHeap(ProcessHeap, 0, Size * sizeof(WCHAR));
              if (Str == NULL)
                return FALSE;

              SpInfGetMultiSzField(Context, 5, Str, Size, NULL);
            }

          if (Flags & FLG_ADDREG_APPEND)
            {
              if (Str == NULL)
                return TRUE;

              DPRINT1("append_multi_sz_value '%S' commented out, WHY??\n", ValueName);
//            append_multi_sz_value( hkey, value, str, size );

              RtlFreeHeap (ProcessHeap, 0, Str);
              return TRUE;
            }
          /* else fall through to normal string handling */
        }
      else
        {
          if (!SpInfGetStringField(Context, 5, NULL, 0, &Size))
            Size = 0;

          if (Size)
            {
              Str = (WCHAR*)RtlAllocateHeap(ProcessHeap, 0, Size * sizeof(WCHAR));
              if (Str == NULL)
                return FALSE;

              SpInfGetStringField(Context, 5, Str, Size, NULL);
            }
        }

      if (Type == REG_DWORD)
        {
          ULONG dw = Str ? wcstoul (Str, NULL, 0) : 0;

          DPRINT("setting dword %wZ to %lx\n", ValueName, dw);

          NtSetValueKey (KeyHandle,
                         ValueName,
                         0,
                         Type,
                         (PVOID)&dw,
                         sizeof(ULONG));
        }
      else
        {
          DPRINT("setting value %wZ to %S\n", ValueName, Str);

          if (Str)
            {
              NtSetValueKey (KeyHandle,
                             ValueName,
                             0,
                             Type,
                             (PVOID)Str,
                             Size * sizeof(WCHAR));
            }
          else
            {
              NtSetValueKey (KeyHandle,
                             ValueName,
                             0,
                             Type,
                             (PVOID)&EmptyStr,
                             sizeof(WCHAR));
            }
        }
      RtlFreeHeap (ProcessHeap, 0, Str);
    }
  else  /* get the binary data */
    {
      PUCHAR Data = NULL;

      if (!SpInfGetBinaryField(Context, 5, NULL, 0, &Size))
        Size = 0;

      if (Size)
        {
          Data = (unsigned char*) RtlAllocateHeap(ProcessHeap, 0, Size);
          if (Data == NULL)
            return FALSE;

          DPRINT("setting binary data %wZ len %lu\n", ValueName, Size);
          SpInfGetBinaryField(Context, 5, Data, Size, NULL);
        }

      NtSetValueKey (KeyHandle,
                     ValueName,
                     0,
                     Type,
                     (PVOID)Data,
                     Size);

      RtlFreeHeap (ProcessHeap, 0, Data);
    }

  return TRUE;
}

/***********************************************************************
 *            registry_callback
 *
 * Called once for each AddReg and DelReg entry in a given section.
 */
static BOOLEAN
registry_callback(HINF hInf, PCWSTR Section, BOOLEAN Delete)
{
    NTSTATUS Status;
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING Name, Value;
    PUNICODE_STRING ValuePtr;
    UINT Flags;
    WCHAR Buffer[MAX_INF_STRING_LENGTH];

    INFCONTEXT Context;
    PCWSTR RootKeyName;
    HANDLE RootKeyHandle, KeyHandle;
    BOOLEAN Ok;

    Ok = SpInfFindFirstLine(hInf, Section, NULL, &Context);
    if (!Ok)
        return TRUE; /* Don't fail if the section isn't present */

    for (;Ok; Ok = SpInfFindNextLine(&Context, &Context))
    {
        /* get root */
        if (!SpInfGetStringField(&Context, 1, Buffer, sizeof(Buffer)/sizeof(WCHAR), NULL))
            continue;
        RootKeyHandle = GetRootKeyByName(Buffer, &RootKeyName);
        if (!RootKeyHandle)
            continue;

        /* get key */
        if (!SpInfGetStringField(&Context, 2, Buffer, sizeof(Buffer)/sizeof(WCHAR), NULL))
            *Buffer = 0;

        DPRINT("KeyName: <%S\\%S>\n", RootKeyName, Buffer);

        /* get flags */
        if (!SpInfGetIntField(&Context, 4, (PINT)&Flags))
            Flags = 0;

        DPRINT("Flags: %lx\n", Flags);

        RtlInitUnicodeString(&Name, Buffer);
        InitializeObjectAttributes(&ObjectAttributes,
                                   &Name,
                                   OBJ_CASE_INSENSITIVE,
                                   RootKeyHandle,
                                   NULL);

        if (Delete || (Flags & FLG_ADDREG_OVERWRITEONLY))
        {
            Status = NtOpenKey(&KeyHandle,
                               KEY_ALL_ACCESS,
                               &ObjectAttributes);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("NtOpenKey(%wZ) failed (Status %lx)\n", &Name, Status);
                continue;  /* ignore if it doesn't exist */
            }
        }
        else
        {
            Status = CreateNestedKey(&KeyHandle,
                                     KEY_ALL_ACCESS,
                                     &ObjectAttributes,
                                     REG_OPTION_NON_VOLATILE);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("CreateNestedKey(%wZ) failed (Status %lx)\n", &Name, Status);
                continue;
            }
        }

        /* get value name */
        if (SpInfGetStringField(&Context, 3, Buffer, sizeof(Buffer)/sizeof(WCHAR), NULL))
        {
            RtlInitUnicodeString(&Value, Buffer);
            ValuePtr = &Value;
        }
        else
        {
            ValuePtr = NULL;
        }

        /* and now do it */
        if (!do_reg_operation(KeyHandle, ValuePtr, &Context, Flags))
        {
            NtClose(KeyHandle);
            return FALSE;
        }

        NtClose(KeyHandle);
    }

    return TRUE;
}

BOOLEAN
ImportRegistryFile(
    IN PCWSTR SourcePath,
    IN PCWSTR FileName,
    IN PCWSTR Section,
    IN LCID LocaleId,
    IN BOOLEAN Delete)
{
    HINF hInf;
    UINT ErrorLine;
    WCHAR FileNameBuffer[MAX_PATH];
    WCHAR ArchSection[64];

    /* Load the INF file from the installation media */
    CombinePaths(FileNameBuffer, ARRAYSIZE(FileNameBuffer), 2,
                 SourcePath, FileName);

    hInf = SpInfOpenInfFile(FileNameBuffer,
                            NULL,
                            INF_STYLE_WIN4,
                            LocaleId,
                            &ErrorLine);
    if (hInf == INVALID_HANDLE_VALUE)
    {
        DPRINT1("SpInfOpenInfFile() failed\n");
        return FALSE;
    }

#if 0
    if (!registry_callback(hInf, L"DelReg", FALSE))
    {
        DPRINT1("registry_callback() failed\n");
        SpInfCloseInfFile(hInf);
        return FALSE;
    }
#endif

    /* The section the caller names (txtsetup.sif HiveInfs lines), then its architecture variant */
    if (!Section || !*Section)
        Section = L"AddReg";
    RtlStringCchPrintfW(ArchSection, ARRAYSIZE(ArchSection), L"%s.NT" INF_ARCH, Section);

    if (!registry_callback(hInf, Section, FALSE))
    {
        DPRINT1("registry_callback(%S) failed\n", Section);
        SpInfCloseInfFile(hInf);
        return FALSE;
    }

    if (!registry_callback(hInf, ArchSection, FALSE))
    {
        DPRINT1("registry_callback(%S) failed\n", ArchSection);
        SpInfCloseInfFile(hInf);
        return FALSE;
    }

    SpInfCloseInfFile(hInf);
    return TRUE;
}


typedef enum _HIVE_UPDATE_STATE
{
    Create, // Create a new hive file and save possibly existing old one with a .old extension.
    Repair, // Re-create a new hive file and save possibly existing old one with a .brk extension.
    Update  // Hive update, do not need to be recreated.
} HIVE_UPDATE_STATE;

typedef struct _HIVE_LIST_ENTRY
{
    PCWSTR HiveName;            // HiveFileName;
    PCWSTR HiveRegistryPath;    // HiveRegMountPoint;
    HANDLE PredefKeyHandle;
    PCWSTR RegSymLink;
    HIVE_UPDATE_STATE State;
    // PUCHAR SecurityDescriptor;
    // ULONG  SecurityDescriptorLength;
} HIVE_LIST_ENTRY, *PHIVE_LIST_ENTRY;

#define NUMBER_OF_STANDARD_REGISTRY_HIVES   3

HIVE_LIST_ENTRY RegistryHives[/*NUMBER_OF_STANDARD_REGISTRY_HIVES*/] =
{
    { L"SYSTEM"  , L"\\Registry\\Machine\\USetup_SYSTEM"  , HKEY_LOCAL_MACHINE, L"SYSTEM"  , Create /* , SystemSecurity  , sizeof(SystemSecurity)   */ },
    { L"SOFTWARE", L"\\Registry\\Machine\\USetup_SOFTWARE", HKEY_LOCAL_MACHINE, L"SOFTWARE", Create /* , SoftwareSecurity, sizeof(SoftwareSecurity) */ },
    { L"DEFAULT" , L"\\Registry\\User\\USetup_DEFAULT"    , HKEY_USERS        , L".DEFAULT", Create /* , SystemSecurity  , sizeof(SystemSecurity)   */ },

//  { L"BCD"     , L"\\Registry\\Machine\\USetup_BCD", HKEY_LOCAL_MACHINE, L"BCD00000000", Create /* , BcdSecurity     , sizeof(BcdSecurity)      */ },
};
C_ASSERT(_countof(RegistryHives) == NUMBER_OF_STANDARD_REGISTRY_HIVES);

#define NUMBER_OF_SECURITY_REGISTRY_HIVES   2

/** These hives are created by LSASS during 2nd stage setup */
HIVE_LIST_ENTRY SecurityRegistryHives[/*NUMBER_OF_SECURITY_REGISTRY_HIVES*/] =
{
    { L"SAM"     , L"\\Registry\\Machine\\USetup_SAM"     , HKEY_LOCAL_MACHINE, L"SAM"     , Create /* , SystemSecurity  , sizeof(SystemSecurity)   */ },
    { L"SECURITY", L"\\Registry\\Machine\\USetup_SECURITY", HKEY_LOCAL_MACHINE, L"SECURITY", Create /* , NULL            , 0                        */ },
};
C_ASSERT(_countof(SecurityRegistryHives) == NUMBER_OF_SECURITY_REGISTRY_HIVES);


NTSTATUS
VerifyRegistryHives(
    IN PUNICODE_STRING NtSystemRoot,
    OUT PBOOLEAN ShouldRepairRegistry)
{
    NTSTATUS Status;
    BOOLEAN PrivilegeSet[2] = {FALSE, FALSE};
    UINT i;

    /* Suppose first the registry hives do not have to be fully recreated */
    *ShouldRepairRegistry = FALSE;

    /* Acquire restore privilege */
    Status = RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[0]);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE) failed (Status 0x%08lx)\n", Status);
        /* Exit prematurely here.... */
        return Status;
    }

    /* Acquire backup privilege */
    Status = RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[1]);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE) failed (Status 0x%08lx)\n", Status);
        RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);
        /* Exit prematurely here.... */
        return Status;
    }

    for (i = 0; i < ARRAYSIZE(RegistryHives); ++i)
    {
        Status = VerifyRegistryHive(NtSystemRoot, RegistryHives[i].HiveName);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Registry hive '%S' needs repair!\n", RegistryHives[i].HiveName);
            RegistryHives[i].State = Repair;
            *ShouldRepairRegistry = TRUE;
        }
        else
        {
            RegistryHives[i].State = Update;
        }
    }

    /** These hives are created by LSASS during 2nd stage setup */
    for (i = 0; i < ARRAYSIZE(SecurityRegistryHives); ++i)
    {
        Status = VerifyRegistryHive(NtSystemRoot, SecurityRegistryHives[i].HiveName);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Registry hive '%S' needs repair!\n", SecurityRegistryHives[i].HiveName);
            SecurityRegistryHives[i].State = Repair;
            /*
             * Note that it's not the role of the 1st-stage installer to fix
             * the security hives. This should be done at 2nd-stage installation
             * by LSASS.
             */
        }
        else
        {
            SecurityRegistryHives[i].State = Update;
        }
    }

    /* Reset the status (we succeeded in checking all the hives) */
    Status = STATUS_SUCCESS;

    /* Remove restore and backup privileges */
    RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, PrivilegeSet[1], FALSE, &PrivilegeSet[1]);
    RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);

    return Status;
}

NTSTATUS
RegInitializeRegistry(
    IN PUNICODE_STRING NtSystemRoot)
{
    NTSTATUS Status;
    HANDLE KeyHandle;
    UNICODE_STRING KeyName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    BOOLEAN PrivilegeSet[2] = {FALSE, FALSE};
    ULONG Disposition;
    UINT i;

    /* Acquire restore privilege */
    Status = RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[0]);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE) failed (Status 0x%08lx)\n", Status);
        /* Exit prematurely here.... */
        return Status;
    }

    /* Acquire backup privilege */
    Status = RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[1]);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE) failed (Status 0x%08lx)\n", Status);
        RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);
        /* Exit prematurely here.... */
        return Status;
    }

    /*
     * Create the template proto-hive.
     *
     * Use a dummy root key name:
     * - On 2k/XP/2k3, this is "$$$PROTO.HIV"
     * - On Vista+, this is "CMI-CreateHive{guid}"
     * See https://github.com/libyal/winreg-kb/blob/main/docs/sources/windows-registry/Files.md
     * for more information.
     */
    RtlInitUnicodeString(&KeyName, L"\\Registry\\Machine\\SYSTEM\\$$$PROTO.HIV");
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
    Status = NtCreateKey(&KeyHandle,
                         KEY_ALL_ACCESS,
                         &ObjectAttributes,
                         0,
                         NULL,
                         REG_OPTION_NON_VOLATILE,
                         NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtCreateKey() failed to create the proto-hive (Status %lx)\n", Status);
        goto Quit;
    }
    NtFlushKey(KeyHandle);

    for (i = 0; i < ARRAYSIZE(RegistryHives); ++i)
    {
        if (RegistryHives[i].State != Create && RegistryHives[i].State != Repair)
            continue;

        Status = CreateRegistryFile(NtSystemRoot,
                                    RegistryHives[i].HiveName,
                                    RegistryHives[i].State != Repair, // RegistryHives[i].State == Create,
                                    KeyHandle);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("CreateRegistryFile(%S) failed, Status 0x%08lx\n", RegistryHives[i].HiveName, Status);
            /* Exit prematurely here.... */
            /* That is now done, remove the proto-hive */
            NtDeleteKey(KeyHandle);
            NtClose(KeyHandle);
            goto Quit;
        }
    }

    /* That is now done, remove the proto-hive */
    NtDeleteKey(KeyHandle);
    NtClose(KeyHandle);


    /*
     * Prepare the registry root keys. Since we cannot create real registry keys
     * inside the master keys (\Registry, \Registry\Machine or \Registry\User),
     * we need to perform some SymLink tricks instead.
     */

    /* Our offline HKLM '\Registry\Machine' is inside '\Registry\Machine\SYSTEM\USetup_Machine' */
    RtlInitUnicodeString(&KeyName, RootKeys[GetPredefKeyIndex(HKEY_LOCAL_MACHINE)].MountPoint);
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
    KeyHandle = NULL;
    Status = NtCreateKey(&KeyHandle,
                         KEY_ALL_ACCESS,
                         &ObjectAttributes,
                         0,
                         NULL,
                    // FIXME: Using REG_OPTION_VOLATILE works OK on Windows,
                    // but I need to check whether it works OK on ReactOS too.
                         REG_OPTION_NON_VOLATILE, // REG_OPTION_VOLATILE,
                         &Disposition);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtCreateKey(%wZ) failed (Status 0x%08lx)\n", &KeyName, Status);
        // return Status;
    }
    RootKeys[GetPredefKeyIndex(HKEY_LOCAL_MACHINE)].Handle = KeyHandle;

    /* Our offline HKU '\Registry\User' is inside '\Registry\Machine\SYSTEM\USetup_User' */
    RtlInitUnicodeString(&KeyName, RootKeys[GetPredefKeyIndex(HKEY_USERS)].MountPoint);
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
    KeyHandle = NULL;
    Status = NtCreateKey(&KeyHandle,
                         KEY_ALL_ACCESS,
                         &ObjectAttributes,
                         0,
                         NULL,
                    // FIXME: Using REG_OPTION_VOLATILE works OK on Windows,
                    // but I need to check whether it works OK on ReactOS too.
                         REG_OPTION_NON_VOLATILE, // REG_OPTION_VOLATILE,
                         &Disposition);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtCreateKey(%wZ) failed (Status 0x%08lx)\n", &KeyName, Status);
        // return Status;
    }
    RootKeys[GetPredefKeyIndex(HKEY_USERS)].Handle = KeyHandle;


    /*
     * Now properly mount the offline hive files
     */
    for (i = 0; i < ARRAYSIZE(RegistryHives); ++i)
    {
        Status = ConnectRegistry(NULL,
                                 RegistryHives[i].HiveRegistryPath,
                                 NtSystemRoot,
                                 RegistryHives[i].HiveName
                                 /* SystemSecurity, sizeof(SystemSecurity) */);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ConnectRegistry(%S) failed, Status 0x%08lx\n",
                    RegistryHives[i].HiveName, Status);
        }

        /* Create the registry symlink to this key */
        Status = CreateSymLinkKey(RootKeys[GetPredefKeyIndex(RegistryHives[i].PredefKeyHandle)].Handle,
                                  RegistryHives[i].RegSymLink,
                                  RegistryHives[i].HiveRegistryPath);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("CreateSymLinkKey(%S) failed, Status 0x%08lx\n",
                    RegistryHives[i].RegSymLink, Status);
        }
    }


    /* HKCU is a handle to 'HKU\.DEFAULT' */
#if 0
    RtlInitUnicodeString(&KeyName, L".DEFAULT");
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               RootKeys[GetPredefKeyIndex(HKEY_USERS)].Handle,
                               NULL);
#else
    RtlInitUnicodeString(&KeyName, RootKeys[GetPredefKeyIndex(HKEY_CURRENT_USER)].MountPoint);
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
#endif
    KeyHandle = NULL;
    Status = NtOpenKey(&KeyHandle,
                       KEY_ALL_ACCESS,
                       &ObjectAttributes);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtOpenKey(%wZ) failed (Status %lx)\n", &KeyName, Status);
    }
    RootKeys[GetPredefKeyIndex(HKEY_CURRENT_USER)].Handle = KeyHandle;


    /* HKCR is a handle to 'HKLM\Software\Classes' */
#if 0
    RtlInitUnicodeString(&KeyName, L"Software\\Classes");
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               RootKeys[GetPredefKeyIndex(HKEY_LOCAL_MACHINE)].Handle,
                               NULL);
#else
    RtlInitUnicodeString(&KeyName, RootKeys[GetPredefKeyIndex(HKEY_CLASSES_ROOT)].MountPoint);
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
#endif
    KeyHandle = NULL;
    /* We use NtCreateKey instead of NtOpenKey because Software\Classes doesn't exist originally */
    Status = NtCreateKey(&KeyHandle,
                         KEY_ALL_ACCESS,
                         &ObjectAttributes,
                         0,
                         NULL,
                         REG_OPTION_NON_VOLATILE,
                         &Disposition);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtCreateKey(%wZ) failed (Status %lx)\n", &KeyName, Status);
    }
    else
    {
        DPRINT("NtCreateKey() succeeded to %s the %wZ key (Status %lx)\n",
               Disposition == REG_CREATED_NEW_KEY ? "create" : /* REG_OPENED_EXISTING_KEY */ "open",
               &KeyName, Status);
    }
    RootKeys[GetPredefKeyIndex(HKEY_CLASSES_ROOT)].Handle = KeyHandle;


    Status = STATUS_SUCCESS;


    /* Create the 'HKLM\SYSTEM\ControlSet001' key */
    // REGISTRY_SETUP_MACHINE L"SYSTEM\\ControlSet001"
    RtlInitUnicodeString(&KeyName, L"SYSTEM\\ControlSet001");
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               RootKeys[GetPredefKeyIndex(HKEY_LOCAL_MACHINE)].Handle,
                               NULL);
    Status = NtCreateKey(&KeyHandle,
                         KEY_ALL_ACCESS,
                         &ObjectAttributes,
                         0,
                         NULL,
                         REG_OPTION_NON_VOLATILE,
                         &Disposition);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtCreateKey() failed to create the ControlSet001 key (Status %lx)\n", Status);
        // return Status;
    }
    else
    {
        DPRINT("NtCreateKey() succeeded to %s the ControlSet001 key (Status %lx)\n",
               Disposition == REG_CREATED_NEW_KEY ? "create" : /* REG_OPENED_EXISTING_KEY */ "open",
               Status);
    }
    NtClose(KeyHandle);

    /* Create the 'HKLM\SYSTEM\CurrentControlSet' symlink */
    Status = CreateSymLinkKey(RootKeys[GetPredefKeyIndex(HKEY_LOCAL_MACHINE)].Handle,
                              L"SYSTEM\\CurrentControlSet",
                              REGISTRY_SETUP_MACHINE L"SYSTEM\\ControlSet001");
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("CreateSymLinkKey(CurrentControlSet) failed, Status 0x%08lx\n", Status);
    }


    Status = STATUS_SUCCESS;


Quit:
    /* Remove restore and backup privileges */
    RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, PrivilegeSet[1], FALSE, &PrivilegeSet[1]);
    RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);

    return Status;
}

VOID
RegCleanupRegistry(
    IN PUNICODE_STRING NtSystemRoot)
{
    NTSTATUS Status;
    BOOLEAN PrivilegeSet[2] = {FALSE, FALSE};
    UINT i;
    WCHAR SrcPath[MAX_PATH];
    WCHAR DstPath[MAX_PATH];

    /* Acquire restore privilege */
    Status = RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[0]);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE) failed (Status 0x%08lx)\n", Status);
        /* Exit prematurely here.... */
        return;
    }

    /* Acquire backup privilege */
    Status = RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[1]);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE) failed (Status 0x%08lx)\n", Status);
        RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);
        /* Exit prematurely here.... */
        return;
    }

    /*
     * To keep the running system clean we need first to remove the symlinks
     * we have created and then unmounting the hives. Finally we delete the
     * master registry keys.
     */

    for (i = 0; i < ARRAYSIZE(RegistryHives); ++i)
    {
        /* Delete the registry symlink to this key */
        Status = DeleteSymLinkKey(RootKeys[GetPredefKeyIndex(RegistryHives[i].PredefKeyHandle)].Handle,
                                  RegistryHives[i].RegSymLink);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("DeleteSymLinkKey(%S) failed, Status 0x%08lx\n",
                    RegistryHives[i].RegSymLink, Status);
        }

        /* Unmount the hive */
        Status = DisconnectRegistry(NULL,
                                    RegistryHives[i].HiveRegistryPath,
                                    1 /* REG_FORCE_UNLOAD */);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Unmounting '%S' failed\n", RegistryHives[i].HiveRegistryPath);
        }

        /* Switch the hive state to 'Update' */
        RegistryHives[i].State = Update;
    }

    /*
     * FIXME: Once force-unloading keys is correctly fixed, I'll fix
     * this code that closes some of the registry keys that were opened
     * inside the hives we've just unmounted above...
     */

    /* Remove the registry root keys */
    for (i = 0; i < ARRAYSIZE(RootKeys); ++i)
    {
        if (RootKeys[i].Handle)
        {
            /**/NtFlushKey(RootKeys[i].Handle);/**/ // FIXME: Why does it hang? Answer: because we have some problems in CMAPI!
            NtDeleteKey(RootKeys[i].Handle);
            NtClose(RootKeys[i].Handle);
            RootKeys[i].Handle = NULL;
        }
    }

    //
    // RegBackupRegistry()
    //
    /* Now backup the hives into .sav files */
    for (i = 0; i < ARRAYSIZE(RegistryHives); ++i)
    {
        if (RegistryHives[i].State != Create && RegistryHives[i].State != Repair)
            continue;

        CombinePaths(SrcPath, ARRAYSIZE(SrcPath), 3,
                     NtSystemRoot->Buffer, L"System32\\config", RegistryHives[i].HiveName);
        RtlStringCchCopyW(DstPath, ARRAYSIZE(DstPath), SrcPath);
        RtlStringCchCatW(DstPath, ARRAYSIZE(DstPath), L".sav");

        DPRINT1("Copy hive: %S ==> %S\n", SrcPath, DstPath);
        Status = SetupCopyFile(SrcPath, DstPath, FALSE);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("SetupCopyFile() failed (Status %lx)\n", Status);
            // return Status;
        }
    }

    /* Remove restore and backup privileges */
    RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, PrivilegeSet[1], FALSE, &PrivilegeSet[1]);
    RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);
}

typedef enum _KEPT_KIND
{
    KeptTree,
    KeptKey,
    KeptValue,
    KeptNoValue
} KEPT_KIND;

typedef struct _KEPT_RECORD
{
    struct _KEPT_RECORD* Next;
    KEPT_KIND Kind;
    HANDLE RootKey;
    PWSTR KeyPath;
    UNICODE_STRING ValueName;
    ULONG Type;
    ULONG DataLength;
    PUCHAR Data;
} KEPT_RECORD, *PKEPT_RECORD;

typedef struct _KEPT_LIST
{
    PKEPT_RECORD Head;
    PKEPT_RECORD* Tail;
} KEPT_LIST, *PKEPT_LIST;

static VOID
InitKeptList(
    _Out_ PKEPT_LIST List)
{
    List->Head = NULL;
    List->Tail = &List->Head;
}

static VOID
FreeKeptList(
    _Inout_ PKEPT_LIST List)
{
    PKEPT_RECORD Record, Next;

    for (Record = List->Head; Record; Record = Next)
    {
        Next = Record->Next;
        RtlFreeHeap(ProcessHeap, 0, Record);
    }
    InitKeptList(List);
}

static VOID
AppendKeptList(
    _Inout_ PKEPT_LIST List,
    _Inout_ PKEPT_LIST Other)
{
    if (!Other->Head)
        return;
    *List->Tail = Other->Head;
    List->Tail = Other->Tail;
    InitKeptList(Other);
}

static BOOLEAN
AddKeptRecord(
    _Inout_ PKEPT_LIST List,
    _In_ KEPT_KIND Kind,
    _In_ HANDLE RootKey,
    _In_ PCWSTR KeyPath,
    _In_opt_ PCUNICODE_STRING ValueName,
    _In_ ULONG Type,
    _In_reads_bytes_opt_(DataLength) const VOID* Data,
    _In_ ULONG DataLength)
{
    SIZE_T cbPath = (wcslen(KeyPath) + 1) * sizeof(WCHAR);
    SIZE_T cbName = ValueName ? ValueName->Length + sizeof(WCHAR) : 0;
    PKEPT_RECORD Record;

    Record = RtlAllocateHeap(ProcessHeap, HEAP_ZERO_MEMORY, sizeof(*Record) + cbPath + cbName + DataLength);
    if (!Record)
        return FALSE;

    Record->Kind = Kind;
    Record->RootKey = RootKey;
    Record->KeyPath = (PWSTR)(Record + 1);
    RtlCopyMemory(Record->KeyPath, KeyPath, cbPath);
    if (ValueName)
    {
        Record->ValueName.Buffer = (PWSTR)((PUCHAR)Record->KeyPath + cbPath);
        Record->ValueName.Length = ValueName->Length;
        Record->ValueName.MaximumLength = (USHORT)cbName;
        RtlCopyMemory(Record->ValueName.Buffer, ValueName->Buffer, ValueName->Length);
    }
    Record->Type = Type;
    Record->DataLength = DataLength;
    Record->Data = (PUCHAR)Record->KeyPath + cbPath + cbName;
    if (DataLength)
        RtlCopyMemory(Record->Data, Data, DataLength);

    *List->Tail = Record;
    List->Tail = &Record->Next;
    return TRUE;
}

static NTSTATUS
OpenKeptKey(
    _In_ HANDLE RootKey,
    _In_ PCUNICODE_STRING KeyPath,
    _In_ ACCESS_MASK DesiredAccess,
    _Out_ PHANDLE KeyHandle)
{
    OBJECT_ATTRIBUTES ObjectAttributes;

    InitializeObjectAttributes(&ObjectAttributes, (PUNICODE_STRING)KeyPath, OBJ_CASE_INSENSITIVE, RootKey, NULL);
    return NtOpenKey(KeyHandle, DesiredAccess, &ObjectAttributes);
}

static NTSTATUS
OpenKeptKeyPath(
    _In_ HANDLE RootKey,
    _In_ PCWSTR KeyPath,
    _In_ ACCESS_MASK DesiredAccess,
    _Out_ PHANDLE KeyHandle)
{
    UNICODE_STRING Name;

    RtlInitUnicodeString(&Name, KeyPath);
    return OpenKeptKey(RootKey, &Name, DesiredAccess, KeyHandle);
}

static PVOID
QueryKeptEntry(
    _In_ HANDLE KeyHandle,
    _In_ BOOLEAN Values,
    _In_ ULONG Index,
    _Out_ PNTSTATUS Status)
{
    ULONG Size = 512, Length = 0;
    PVOID Buffer;

    for (;;)
    {
        Buffer = RtlAllocateHeap(ProcessHeap, 0, Size);
        if (!Buffer)
        {
            *Status = STATUS_NO_MEMORY;
            return NULL;
        }

        *Status = Values ? NtEnumerateValueKey(KeyHandle, Index, KeyValueFullInformation, Buffer, Size, &Length)
                         : NtEnumerateKey(KeyHandle, Index, KeyBasicInformation, Buffer, Size, &Length);
        if (NT_SUCCESS(*Status))
            return Buffer;

        RtlFreeHeap(ProcessHeap, 0, Buffer);
        if ((*Status != STATUS_BUFFER_OVERFLOW && *Status != STATUS_BUFFER_TOO_SMALL) || Length <= Size)
            return NULL;
        Size = Length;
    }
}

static BOOLEAN
CaptureKeptKey(
    _Inout_ PKEPT_LIST List,
    _In_ HANDLE RootKey,
    _In_ PCWSTR KeyPath)
{
    PKEY_VALUE_FULL_INFORMATION ValueInfo;
    PKEY_BASIC_INFORMATION KeyInfo;
    UNICODE_STRING Name;
    HANDLE KeyHandle;
    NTSTATUS Status;
    SIZE_T cchSubPath;
    PWSTR SubPath;
    BOOLEAN Ok;
    ULONG Index;

    if (!NT_SUCCESS(OpenKeptKeyPath(RootKey, KeyPath, KEY_READ, &KeyHandle)))
        return FALSE;

    Ok = AddKeptRecord(List, KeptKey, RootKey, KeyPath, NULL, REG_NONE, NULL, 0);
    for (Index = 0; Ok; Index++)
    {
        ValueInfo = QueryKeptEntry(KeyHandle, TRUE, Index, &Status);
        if (!ValueInfo)
        {
            Ok = (Status == STATUS_NO_MORE_ENTRIES);
            break;
        }

        Name.Buffer = ValueInfo->Name;
        Name.Length = Name.MaximumLength = (USHORT)ValueInfo->NameLength;
        Ok = AddKeptRecord(List, KeptValue, RootKey, KeyPath, &Name, ValueInfo->Type,
                           (PUCHAR)ValueInfo + ValueInfo->DataOffset, ValueInfo->DataLength);
        RtlFreeHeap(ProcessHeap, 0, ValueInfo);
    }

    for (Index = 0; Ok; Index++)
    {
        KeyInfo = QueryKeptEntry(KeyHandle, FALSE, Index, &Status);
        if (!KeyInfo)
        {
            Ok = (Status == STATUS_NO_MORE_ENTRIES);
            break;
        }

        cchSubPath = wcslen(KeyPath) + 1 + KeyInfo->NameLength / sizeof(WCHAR) + 1;
        SubPath = RtlAllocateHeap(ProcessHeap, 0, cchSubPath * sizeof(WCHAR));
        Ok = SubPath &&
             NT_SUCCESS(RtlStringCchPrintfW(SubPath, cchSubPath, L"%s\\%.*s", KeyPath,
                                            (int)(KeyInfo->NameLength / sizeof(WCHAR)), KeyInfo->Name)) &&
             CaptureKeptKey(List, RootKey, SubPath);
        if (SubPath)
            RtlFreeHeap(ProcessHeap, 0, SubPath);
        RtlFreeHeap(ProcessHeap, 0, KeyInfo);
    }

    NtClose(KeyHandle);
    return Ok;
}

static BOOLEAN
CaptureKeptValue(
    _Inout_ PKEPT_LIST List,
    _In_ HANDLE RootKey,
    _In_ PCWSTR KeyPath,
    _In_ PCWSTR ValueName)
{
    PKEY_VALUE_PARTIAL_INFORMATION Info = NULL;
    UNICODE_STRING Name;
    HANDLE KeyHandle;
    ULONG Length = 0;
    NTSTATUS Status;
    BOOLEAN Ok;

    RtlInitUnicodeString(&Name, ValueName);
    if (!NT_SUCCESS(OpenKeptKeyPath(RootKey, KeyPath, KEY_QUERY_VALUE, &KeyHandle)))
        return AddKeptRecord(List, KeptNoValue, RootKey, KeyPath, &Name, REG_NONE, NULL, 0);

    Status = NtQueryValueKey(KeyHandle, &Name, KeyValuePartialInformation, NULL, 0, &Length);
    if ((Status == STATUS_BUFFER_TOO_SMALL || Status == STATUS_BUFFER_OVERFLOW) && Length)
    {
        Info = RtlAllocateHeap(ProcessHeap, 0, Length);
        Status = Info ? NtQueryValueKey(KeyHandle, &Name, KeyValuePartialInformation, Info, Length, &Length)
                      : STATUS_NO_MEMORY;
    }
    NtClose(KeyHandle);

    if (NT_SUCCESS(Status) && Info)
        Ok = AddKeptRecord(List, KeptValue, RootKey, KeyPath, &Name, Info->Type, Info->Data, Info->DataLength);
    else if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
        Ok = AddKeptRecord(List, KeptNoValue, RootKey, KeyPath, &Name, REG_NONE, NULL, 0);
    else
        Ok = FALSE;

    if (Info)
        RtlFreeHeap(ProcessHeap, 0, Info);
    return Ok;
}

PVOID
RegSaveKeptSettings(
    _In_ HINF SetupInf,
    _In_ PCWSTR Section)
{
    INFCONTEXT Context;
    KEPT_LIST Tree;
    PKEPT_LIST List;
    HANDLE RootKey;
    WCHAR Root[16];
    WCHAR Key[MAX_PATH];
    WCHAR Value[MAX_PATH];
    BOOLEAN Ok;

    if (!SpInfFindFirstLine(SetupInf, Section, NULL, &Context))
        return NULL;

    List = RtlAllocateHeap(ProcessHeap, 0, sizeof(*List));
    if (!List)
        return NULL;
    InitKeptList(List);

    do
    {
        if (!SpInfGetStringField(&Context, 1, Root, ARRAYSIZE(Root), NULL) ||
            !SpInfGetStringField(&Context, 2, Key, ARRAYSIZE(Key), NULL) ||
            !(RootKey = GetRootKeyByName(Root, NULL)))
        {
            continue;
        }

        InitKeptList(&Tree);
        if (SpInfGetFieldCount(&Context) >= 3 &&
            SpInfGetStringField(&Context, 3, Value, ARRAYSIZE(Value), NULL))
        {
            Ok = CaptureKeptValue(&Tree, RootKey, Key, Value);
        }
        else
        {
            Ok = AddKeptRecord(&Tree, KeptTree, RootKey, Key, NULL, REG_NONE, NULL, 0) &&
                 CaptureKeptKey(&Tree, RootKey, Key);
        }

        if (Ok)
            AppendKeptList(List, &Tree);
        else
            DPRINT1("Setting %S\\%S is not kept\n", Root, Key);
        FreeKeptList(&Tree);
    } while (SpInfFindNextLine(&Context, &Context));

    return List;
}

static VOID
DeleteKeptChildren(
    _In_ HANDLE KeyHandle)
{
    PKEY_BASIC_INFORMATION KeyInfo;
    UNICODE_STRING Name;
    HANDLE ChildHandle;
    NTSTATUS Status;

    for (;;)
    {
        KeyInfo = QueryKeptEntry(KeyHandle, FALSE, 0, &Status);
        if (!KeyInfo)
            return;

        Name.Buffer = KeyInfo->Name;
        Name.Length = Name.MaximumLength = (USHORT)KeyInfo->NameLength;
        Status = OpenKeptKey(KeyHandle, &Name, KEY_ENUMERATE_SUB_KEYS | DELETE, &ChildHandle);
        RtlFreeHeap(ProcessHeap, 0, KeyInfo);
        if (!NT_SUCCESS(Status))
            return;

        DeleteKeptChildren(ChildHandle);
        Status = NtDeleteKey(ChildHandle);
        NtClose(ChildHandle);
        if (!NT_SUCCESS(Status))
            return;
    }
}

static VOID
RestoreKeptRecord(
    _In_ PKEPT_RECORD Record)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING Name;
    HANDLE KeyHandle;
    NTSTATUS Status = STATUS_SUCCESS;

    RtlInitUnicodeString(&Name, Record->KeyPath);
    switch (Record->Kind)
    {
        case KeptTree:
            if (NT_SUCCESS(OpenKeptKey(Record->RootKey, &Name, KEY_ENUMERATE_SUB_KEYS | DELETE, &KeyHandle)))
            {
                DeleteKeptChildren(KeyHandle);
                NtDeleteKey(KeyHandle);
                NtClose(KeyHandle);
            }
            return;

        case KeptKey:
        case KeptValue:
            InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_CASE_INSENSITIVE, Record->RootKey, NULL);
            Status = CreateNestedKey(&KeyHandle, KEY_ALL_ACCESS, &ObjectAttributes, REG_OPTION_NON_VOLATILE);
            if (!NT_SUCCESS(Status))
                break;
            if (Record->Kind == KeptValue)
                Status = NtSetValueKey(KeyHandle, &Record->ValueName, 0, Record->Type, Record->Data, Record->DataLength);
            NtClose(KeyHandle);
            break;

        case KeptNoValue:
            Status = OpenKeptKey(Record->RootKey, &Name, KEY_SET_VALUE, &KeyHandle);
            if (!NT_SUCCESS(Status))
                return;
            Status = NtDeleteValueKey(KeyHandle, &Record->ValueName);
            NtClose(KeyHandle);
            if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
                return;
            break;
    }

    if (!NT_SUCCESS(Status))
        DPRINT1("Restoring %S\\%wZ failed (Status 0x%08lx)\n", Record->KeyPath, &Record->ValueName, Status);
}

VOID
RegRestoreKeptSettings(
    _In_opt_ PVOID KeptSettings)
{
    PKEPT_LIST List = (PKEPT_LIST)KeptSettings;
    PKEPT_RECORD Record;

    if (!List)
        return;

    for (Record = List->Head; Record; Record = Record->Next)
        RestoreKeptRecord(Record);

    FreeKeptList(List);
    RtlFreeHeap(ProcessHeap, 0, List);
}

VOID
RegRemoveObsoleteSettings(
    _In_ HINF SetupInf,
    _In_ PCWSTR Section)
{
    INFCONTEXT Context;
    UNICODE_STRING Name;
    HANDLE RootKey, KeyHandle;
    WCHAR Root[16];
    WCHAR Key[MAX_PATH];
    WCHAR Value[MAX_PATH];
    NTSTATUS Status;
    ULONG Removed = 0;

    if (!SpInfFindFirstLine(SetupInf, Section, NULL, &Context))
        return;

    do
    {
        if (!SpInfGetStringField(&Context, 1, Root, ARRAYSIZE(Root), NULL) ||
            !SpInfGetStringField(&Context, 2, Key, ARRAYSIZE(Key), NULL) ||
            !(RootKey = GetRootKeyByName(Root, NULL)))
        {
            continue;
        }

        if (SpInfGetFieldCount(&Context) >= 3 &&
            SpInfGetStringField(&Context, 3, Value, ARRAYSIZE(Value), NULL))
        {
            Status = OpenKeptKeyPath(RootKey, Key, KEY_SET_VALUE, &KeyHandle);
            if (NT_SUCCESS(Status))
            {
                RtlInitUnicodeString(&Name, Value);
                Status = NtDeleteValueKey(KeyHandle, &Name);
                NtClose(KeyHandle);
            }
        }
        else
        {
            Status = OpenKeptKeyPath(RootKey, Key,
                                     KEY_ENUMERATE_SUB_KEYS | DELETE, &KeyHandle);
            if (NT_SUCCESS(Status))
            {
                DeleteKeptChildren(KeyHandle);
                Status = NtDeleteKey(KeyHandle);
                NtClose(KeyHandle);
            }
        }

        if (NT_SUCCESS(Status))
            ++Removed;
        else if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
            DPRINT1("%S\\%S is not removed (Status 0x%08lx)\n", Root, Key, Status);
    } while (SpInfFindNextLine(&Context, &Context));

    DPRINT1("Upgrade removed %lu obsolete registry item(s)\n", Removed);
}

static BOOLEAN
RestoreMissingRecord(
    _In_ PKEPT_RECORD Record,
    _In_ PCWSTR KeyPath)
{
    KEY_VALUE_BASIC_INFORMATION ValueInfo;
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING Name;
    HANDLE KeyHandle;
    NTSTATUS Status;
    ULONG Length;

    RtlInitUnicodeString(&Name, KeyPath);
    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_CASE_INSENSITIVE, Record->RootKey, NULL);
    Status = CreateNestedKey(&KeyHandle, KEY_ALL_ACCESS, &ObjectAttributes, REG_OPTION_NON_VOLATILE);
    if (!NT_SUCCESS(Status))
        return FALSE;

    if (Record->Kind == KeptValue)
    {
        Status = NtQueryValueKey(KeyHandle, &Record->ValueName, KeyValueBasicInformation,
                                 &ValueInfo, sizeof(ValueInfo), &Length);
        if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
            Status = NtSetValueKey(KeyHandle, &Record->ValueName, 0, Record->Type, Record->Data, Record->DataLength);
        else if (Status == STATUS_BUFFER_OVERFLOW || Status == STATUS_BUFFER_TOO_SMALL)
            Status = STATUS_SUCCESS;
    }

    NtClose(KeyHandle);
    return NT_SUCCESS(Status);
}

static BOOLEAN
IsWow64OwnClassesKey(
    _In_ PCWSTR SubPath)
{
    static const PCWSTR Names[] = { L"CLSID", L"DirectShow", L"Interface", L"Media Type", L"MediaFoundation" };
    SIZE_T cch = wcscspn(SubPath, L"\\");
    ULONG i;

    for (i = 0; i < ARRAYSIZE(Names); ++i)
    {
        if (cch == wcslen(Names[i]) && !_wcsnicmp(SubPath, Names[i], cch))
            return TRUE;
    }
    return FALSE;
}

/* The kernel links this key to Classes\Wow6432Node at boot and cannot while a stored key has the name */
BOOLEAN
RegMergeWow64Classes(
    _In_ HANDLE RootKey)
{
    static const WCHAR OldPath[] = L"SOFTWARE\\Wow6432Node\\Classes";
    KEPT_LIST List;
    PKEPT_RECORD Record;
    HANDLE KeyHandle;
    PCWSTR SubPath;
    PWSTR NewPath;
    SIZE_T cchNewPath;
    NTSTATUS Status;
    BOOLEAN Ok;

    Status = OpenKeptKeyPath(RootKey, OldPath, KEY_ENUMERATE_SUB_KEYS | DELETE, &KeyHandle);
    if (!NT_SUCCESS(Status))
        return Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND;

    InitKeptList(&List);
    Ok = CaptureKeptKey(&List, RootKey, OldPath);
    for (Record = List.Head; Ok && Record; Record = Record->Next)
    {
        SubPath = Record->KeyPath + ARRAYSIZE(OldPath) - 1;
        if (*SubPath == L'\\')
            ++SubPath;

        cchNewPath = wcslen(SubPath) + sizeof("SOFTWARE\\Classes\\Wow6432Node\\");
        NewPath = RtlAllocateHeap(ProcessHeap, 0, cchNewPath * sizeof(WCHAR));
        Ok = NewPath &&
             NT_SUCCESS(RtlStringCchPrintfW(NewPath, cchNewPath, L"SOFTWARE\\Classes%s%s%s",
                                            IsWow64OwnClassesKey(SubPath) ? L"\\Wow6432Node" : L"",
                                            *SubPath ? L"\\" : L"", SubPath)) &&
             RestoreMissingRecord(Record, NewPath);
        if (NewPath)
            RtlFreeHeap(ProcessHeap, 0, NewPath);
    }
    FreeKeptList(&List);

    if (Ok)
    {
        DeleteKeptChildren(KeyHandle);
        Ok = NT_SUCCESS(NtDeleteKey(KeyHandle));
    }
    NtClose(KeyHandle);

    if (!Ok)
        DPRINT1("%S is not merged\n", OldPath);
    return Ok;
}

/*
 * Upgrade migration: remove stale, legacy-encoded PCI/IDE device nodes
 * ---------------------------------------------------------------------
 * A PCI function node records its bus location in the "Address" value the bus
 * driver reports (DeviceCapabilities->Address == (DeviceNumber << 16) |
 * FunctionNumber; see drivers/bus/pci/pdo.c). The DevFn byte that ends the
 * node's instance id has been built with two different layouts:
 *
 *   legacy  : (Device & 0x1F) | ((Function & 7) << 5)   (SlotNumber.u.AsULONG)
 *   current : ((Device & 0x1F) << 3) | (Function & 7)   (the Windows 11 layout)
 *
 * An in-place upgrade carries the legacy nodes across; the bus driver then
 * re-enumerates the same devices under the current layout and builds a second
 * set of nodes. The device - most visibly the ATAPI CD-ROM - is left with a
 * duplicated stack, and its drive letter stays bound to the stale instance
 * that first boot no longer presents, so the volume is lettered but cannot be
 * read.
 *
 * The stack descends through several PnP levels, each stamping the next with a
 * fresh ParentIdPrefix, e.g.
 *
 *   PCI\VEN_8086&DEV_7010\3&..&0&21          (function node, matched here)
 *     ParentIdPrefix "4&..&0"
 *   PCIIDE\IDEChannel\4&..&0&<n>             (channel)
 *     ParentIdPrefix "5&..&0"
 *   IDE\CdRom..\5&..&0&1.0.0                 (the lettered device)
 *
 * so we start at the legacy PCI node and walk the ParentIdPrefix chain as a
 * transitive closure: every descendant node is removed and its own
 * ParentIdPrefix folded back in, until the set stops growing. Then the orphaned
 * MountedDevices bindings (whose unique id embeds a descendant prefix) are
 * dropped so the re-enumerated device reclaims its letter on first boot.
 *
 * Matching is strict: a PCI node is removed only when its recorded location
 * reproduces the legacy DevFn it currently carries AND the current layout would
 * place it elsewhere; descendants are matched only by a captured ParentIdPrefix
 * followed by '&'. Nothing that keeps its identity across the upgrade - and the
 * disk letter, which MountedDevices keys by MBR signature, not an instance path
 * - is touched.
 */

#define DEVNODE_LEGACY_DEVFN(Dev, Fn)   (((Dev) & 0x1F) | (((Fn) & 0x07) << 5))
#define DEVNODE_CURRENT_DEVFN(Dev, Fn)  ((((Dev) & 0x1F) << 3) | ((Fn) & 0x07))

#define MAX_STALE_NODES     64
/*
 * ControlSet001 is the concrete set this setup library creates and populates
 * (see RegInitializeRegistry); CurrentControlSet is only a symlink to it, so we
 * address the carried-over hive through the concrete name as the rest of this
 * file does.
 */
#define ENUM_ROOT_PATH      L"SYSTEM\\ControlSet001\\Enum"
#define ENUM_PCI_PATH       ENUM_ROOT_PATH L"\\PCI"
#define MOUNTEDDEVICES_PATH L"SYSTEM\\MountedDevices"

typedef struct _STALE_NODE_SET
{
    ULONG Count;
    WCHAR ParentIdPrefix[MAX_STALE_NODES][MAX_PATH];
} STALE_NODE_SET, *PSTALE_NODE_SET;

/* Case-insensitive: does String begin with Prefix? */
static BOOLEAN
PrefixMatchW(
    _In_ PCWSTR String,
    _In_ PCWSTR Prefix)
{
    while (*Prefix)
    {
        WCHAR a = *String++;
        WCHAR b = *Prefix++;
        if (a >= L'A' && a <= L'Z') a = a + (L'a' - L'A');
        if (b >= L'A' && b <= L'Z') b = b + (L'a' - L'A');
        if (a != b)
            return FALSE;
    }
    return TRUE;
}

/* Like PrefixMatchW, but the prefix must end on a node boundary ('&' or the
 * end of the string), so "5&7b5f5ff3&0" does not match "5&7b5f5ff3&00..". */
static BOOLEAN
PrefixMatchBoundaryW(
    _In_ PCWSTR String,
    _In_ PCWSTR Prefix)
{
    ULONG i = 0;

    while (Prefix[i])
    {
        WCHAR a = String[i];
        WCHAR b = Prefix[i];
        if (a >= L'A' && a <= L'Z') a = a + (L'a' - L'A');
        if (b >= L'A' && b <= L'Z') b = b + (L'a' - L'A');
        if (a != b)
            return FALSE;
        ++i;
    }
    return (String[i] == UNICODE_NULL || String[i] == L'&');
}

/* Does the (binary) blob contain Needle as a wide substring that ends on a node
 * boundary ('&' or end of data)? */
static BOOLEAN
ContainsWideString(
    _In_ const UCHAR *Data,
    _In_ ULONG ByteLength,
    _In_ PCWSTR Needle)
{
    const WCHAR *p = (const WCHAR *)Data;
    ULONG cchData = ByteLength / sizeof(WCHAR);
    ULONG cchNeedle = 0;
    ULONG i, j;

    while (Needle[cchNeedle])
        ++cchNeedle;
    if (cchNeedle == 0 || cchNeedle > cchData)
        return FALSE;

    for (i = 0; i + cchNeedle <= cchData; ++i)
    {
        BOOLEAN hit = TRUE;
        for (j = 0; j < cchNeedle; ++j)
        {
            WCHAR a = p[i + j];
            WCHAR b = Needle[j];
            if (a >= L'A' && a <= L'Z') a = a + (L'a' - L'A');
            if (b >= L'A' && b <= L'Z') b = b + (L'a' - L'A');
            if (a != b) { hit = FALSE; break; }
        }
        if (hit)
        {
            ULONG k = i + cchNeedle;
            if (k >= cchData || p[k] == UNICODE_NULL || p[k] == L'&')
                return TRUE;
        }
    }
    return FALSE;
}

/* Parse the trailing '&'-delimited field of an instance id as a one-byte DevFn.
 * Anything with a separator (a bridged, multi-level path) is left alone. */
static BOOLEAN
ParseTrailingDevFn(
    _In_ PCWSTR InstanceId,
    _Out_ PUCHAR DevFn)
{
    PCWSTR tok = InstanceId;
    PCWSTR p;
    ULONG val = 0;
    ULONG n = 0;

    for (p = InstanceId; *p; ++p)
    {
        if (*p == L'&')
            tok = p + 1;
    }
    for (p = tok; *p; ++p)
    {
        ULONG d;
        if (*p >= L'0' && *p <= L'9') d = *p - L'0';
        else if (*p >= L'a' && *p <= L'f') d = *p - L'a' + 10;
        else if (*p >= L'A' && *p <= L'F') d = *p - L'A' + 10;
        else return FALSE; /* a dot or other separator: not a simple DevFn token */
        val = (val << 4) | d;
        if (++n > 2)
            return FALSE;  /* more than one byte: a bridged path, leave it alone */
    }
    if (n == 0)
        return FALSE;
    *DevFn = (UCHAR)val;
    return TRUE;
}

static NTSTATUS
ReadNodeValue(
    _In_ HANDLE Key,
    _In_ PCWSTR ValueName,
    _Out_ PKEY_VALUE_PARTIAL_INFORMATION *Info)
{
    UNICODE_STRING Name;
    PKEY_VALUE_PARTIAL_INFORMATION Buffer;
    ULONG Length = 0;
    NTSTATUS Status;

    *Info = NULL;
    RtlInitUnicodeString(&Name, ValueName);
    Status = NtQueryValueKey(Key, &Name, KeyValuePartialInformation, NULL, 0, &Length);
    if (Status != STATUS_BUFFER_TOO_SMALL && Status != STATUS_BUFFER_OVERFLOW)
        return NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status;

    Buffer = RtlAllocateHeap(ProcessHeap, 0, Length);
    if (!Buffer)
        return STATUS_NO_MEMORY;

    Status = NtQueryValueKey(Key, &Name, KeyValuePartialInformation, Buffer, Length, &Length);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(ProcessHeap, 0, Buffer);
        return Status;
    }
    *Info = Buffer;
    return STATUS_SUCCESS;
}

/* Copy a node's ParentIdPrefix (a REG_SZ that may lack a terminator in the
 * hive) into Prefix, bounded by the stored length. Returns FALSE if absent. */
static BOOLEAN
ReadParentIdPrefix(
    _In_ HANDLE InstanceKey,
    _Out_writes_(cchPrefix) PWSTR Prefix,
    _In_ ULONG cchPrefix)
{
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    BOOLEAN Ok = FALSE;

    Prefix[0] = UNICODE_NULL;
    if (!NT_SUCCESS(ReadNodeValue(InstanceKey, L"ParentIdPrefix", &Info)))
        return FALSE;

    if ((Info->Type == REG_SZ || Info->Type == REG_EXPAND_SZ) &&
        Info->DataLength >= sizeof(WCHAR))
    {
        RtlStringCchCopyNW(Prefix, cchPrefix, (PCWSTR)Info->Data,
                           Info->DataLength / sizeof(WCHAR));
        Ok = (Prefix[0] != UNICODE_NULL);
    }
    RtlFreeHeap(ProcessHeap, 0, Info);
    return Ok;
}

static VOID
RememberStalePrefix(
    _Inout_ PSTALE_NODE_SET Stale,
    _In_ PCWSTR Prefix)
{
    ULONG i;

    if (!Prefix[0])
        return;
    for (i = 0; i < Stale->Count; ++i)
    {
        if (PrefixMatchW(Stale->ParentIdPrefix[i], Prefix) &&
            PrefixMatchW(Prefix, Stale->ParentIdPrefix[i]))
        {
            return; /* already recorded */
        }
    }
    if (Stale->Count >= MAX_STALE_NODES)
    {
        DPRINT1("Upgrade: stale-node set full (%u), dropping prefix '%S'\n",
                MAX_STALE_NODES, Prefix);
        return;
    }
    RtlStringCchCopyW(Stale->ParentIdPrefix[Stale->Count], MAX_PATH, Prefix);
    ++Stale->Count;
}

/* Delete a subkey tree; returns the status so callers never spin on a failure. */
static NTSTATUS
DeleteKeptSubkeyStatus(
    _In_ HANDLE Parent,
    _In_ PCWSTR SubkeyName)
{
    UNICODE_STRING Name;
    HANDLE KeyHandle;
    NTSTATUS Status;

    RtlInitUnicodeString(&Name, SubkeyName);
    Status = OpenKeptKey(Parent, &Name, KEY_ENUMERATE_SUB_KEYS | DELETE, &KeyHandle);
    if (!NT_SUCCESS(Status))
        return Status;

    DeleteKeptChildren(KeyHandle);
    Status = NtDeleteKey(KeyHandle);
    NtClose(KeyHandle);
    return Status;
}

/* Is this a legacy-encoded PCI function node that the current layout replaces?
 * Reads the recorded location ("Address") and compares the two encodings. */
static BOOLEAN
IsStaleLegacyPciNode(
    _In_ HANDLE InstanceKey,
    _In_ PCWSTR InstanceId,
    _Out_writes_(cchParentIdPrefix) PWSTR ParentIdPrefix,
    _In_ ULONG cchParentIdPrefix)
{
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    ULONG Address, Device, Function;
    UCHAR Legacy, Current, Token;

    ParentIdPrefix[0] = UNICODE_NULL;

    if (!ParseTrailingDevFn(InstanceId, &Token))
        return FALSE;

    if (!NT_SUCCESS(ReadNodeValue(InstanceKey, L"Address", &Info)))
        return FALSE;
    if (Info->Type != REG_DWORD || Info->DataLength < sizeof(ULONG))
    {
        RtlFreeHeap(ProcessHeap, 0, Info);
        return FALSE;
    }
    Address = *(PULONG)Info->Data;
    RtlFreeHeap(ProcessHeap, 0, Info);

    Device = (Address >> 16) & 0x1F;
    Function = Address & 0x07;
    Legacy = DEVNODE_LEGACY_DEVFN(Device, Function);
    Current = DEVNODE_CURRENT_DEVFN(Device, Function);

    if (Token != Legacy || Legacy == Current)
        return FALSE;

    /* It is stale. Capture its ParentIdPrefix so its children can follow. */
    ReadParentIdPrefix(InstanceKey, ParentIdPrefix, cchParentIdPrefix);
    return TRUE;
}

/* Walk HKLM\SYSTEM\ControlSet001\Enum\PCI, delete every stale legacy node,
 * and record the ParentIdPrefix of each so its descendants can be removed. */
static VOID
PurgeStalePciNodes(
    _In_ HANDLE Hklm,
    _Inout_ PSTALE_NODE_SET Stale)
{
    HANDLE PciKey, HwKey, InstKey;
    PKEY_BASIC_INFORMATION HwInfo, InstInfo;
    UNICODE_STRING Name;
    WCHAR HwName[MAX_PATH];
    WCHAR InstName[MAX_PATH];
    WCHAR Prefix[MAX_PATH];
    NTSTATUS Status;
    ULONG HwIndex, InstIndex;

    if (!NT_SUCCESS(OpenKeptKeyPath(Hklm, ENUM_PCI_PATH, KEY_ENUMERATE_SUB_KEYS, &PciKey)))
        return;

    for (HwIndex = 0; ; ++HwIndex)
    {
        HwInfo = QueryKeptEntry(PciKey, FALSE, HwIndex, &Status);
        if (!HwInfo)
            break;
        if (HwInfo->NameLength >= sizeof(HwName))
        {
            RtlFreeHeap(ProcessHeap, 0, HwInfo);
            continue;
        }
        RtlCopyMemory(HwName, HwInfo->Name, HwInfo->NameLength);
        HwName[HwInfo->NameLength / sizeof(WCHAR)] = UNICODE_NULL;
        RtlFreeHeap(ProcessHeap, 0, HwInfo);

        RtlInitUnicodeString(&Name, HwName);
        if (!NT_SUCCESS(OpenKeptKey(PciKey, &Name,
                                    KEY_ENUMERATE_SUB_KEYS | DELETE, &HwKey)))
        {
            continue;
        }

        /*
         * On a successful delete we re-read the same index without advancing:
         * the instance that follows shifts into the freed slot, the same way
         * DeleteKeptChildren keeps draining index 0. On a failed delete we must
         * advance, or setup would spin on the same node forever.
         */
        for (InstIndex = 0; ; )
        {
            InstInfo = QueryKeptEntry(HwKey, FALSE, InstIndex, &Status);
            if (!InstInfo)
                break;
            if (InstInfo->NameLength >= sizeof(InstName))
            {
                RtlFreeHeap(ProcessHeap, 0, InstInfo);
                ++InstIndex;
                continue;
            }
            RtlCopyMemory(InstName, InstInfo->Name, InstInfo->NameLength);
            InstName[InstInfo->NameLength / sizeof(WCHAR)] = UNICODE_NULL;
            RtlFreeHeap(ProcessHeap, 0, InstInfo);

            RtlInitUnicodeString(&Name, InstName);
            if (!NT_SUCCESS(OpenKeptKey(HwKey, &Name, KEY_QUERY_VALUE, &InstKey)))
            {
                ++InstIndex;
                continue;
            }

            if (IsStaleLegacyPciNode(InstKey, InstName, Prefix, ARRAYSIZE(Prefix)))
            {
                NtClose(InstKey);
                RememberStalePrefix(Stale, Prefix);
                DPRINT1("Upgrade: removing stale PCI node %S\\%S (ParentIdPrefix '%S')\n",
                        HwName, InstName, Prefix);
                if (!NT_SUCCESS(DeleteKeptSubkeyStatus(HwKey, InstName)))
                    ++InstIndex; /* could not delete: move on, never spin on it */
            }
            else
            {
                NtClose(InstKey);
                ++InstIndex;
            }
        }
        NtClose(HwKey);
    }
    NtClose(PciKey);
}

/*
 * Transitive closure: starting from the ParentIdPrefix of each removed PCI node,
 * delete every descendant device node (PCIIDE channel, IDE/SCSI disk and
 * CD-ROM) and fold each one's own ParentIdPrefix back into the set, until the
 * set stops growing. Every enumerator is walked because a storage stack can
 * descend through PCIIDE and surface under IDE or SCSI; matching stays bound to
 * a captured ParentIdPrefix, so no unrelated enumerator entry is affected.
 */
static VOID
PurgeStaleDeviceClosure(
    _In_ HANDLE Hklm,
    _Inout_ PSTALE_NODE_SET Stale)
{
    HANDLE EnumKey, EnumeratorKey, HwKey, InstKey;
    PKEY_BASIC_INFORMATION Info;
    UNICODE_STRING Name;
    WCHAR Prefix[MAX_PATH];
    WCHAR EnumeratorName[MAX_PATH];
    WCHAR HwName[MAX_PATH];
    WCHAR InstName[MAX_PATH];
    WCHAR ChildPrefix[MAX_PATH];
    NTSTATUS Status;
    ULONG Expanded, EnumIndex, HwIndex, InstIndex;

    if (!NT_SUCCESS(OpenKeptKeyPath(Hklm, ENUM_ROOT_PATH, KEY_ENUMERATE_SUB_KEYS, &EnumKey)))
        return;

    /* Each pass consumes the prefixes the previous pass appended. */
    for (Expanded = 0; Expanded < Stale->Count; ++Expanded)
    {
        RtlStringCchCopyW(Prefix, ARRAYSIZE(Prefix), Stale->ParentIdPrefix[Expanded]);

        for (EnumIndex = 0; ; ++EnumIndex)
        {
            Info = QueryKeptEntry(EnumKey, FALSE, EnumIndex, &Status);
            if (!Info)
                break;
            if (Info->NameLength >= sizeof(EnumeratorName))
            {
                RtlFreeHeap(ProcessHeap, 0, Info);
                continue;
            }
            RtlCopyMemory(EnumeratorName, Info->Name, Info->NameLength);
            EnumeratorName[Info->NameLength / sizeof(WCHAR)] = UNICODE_NULL;
            RtlFreeHeap(ProcessHeap, 0, Info);

            RtlInitUnicodeString(&Name, EnumeratorName);
            if (!NT_SUCCESS(OpenKeptKey(EnumKey, &Name, KEY_ENUMERATE_SUB_KEYS, &EnumeratorKey)))
                continue;

            for (HwIndex = 0; ; ++HwIndex)
            {
                Info = QueryKeptEntry(EnumeratorKey, FALSE, HwIndex, &Status);
                if (!Info)
                    break;
                if (Info->NameLength >= sizeof(HwName))
                {
                    RtlFreeHeap(ProcessHeap, 0, Info);
                    continue;
                }
                RtlCopyMemory(HwName, Info->Name, Info->NameLength);
                HwName[Info->NameLength / sizeof(WCHAR)] = UNICODE_NULL;
                RtlFreeHeap(ProcessHeap, 0, Info);

                RtlInitUnicodeString(&Name, HwName);
                if (!NT_SUCCESS(OpenKeptKey(EnumeratorKey, &Name,
                                            KEY_ENUMERATE_SUB_KEYS | DELETE, &HwKey)))
                {
                    continue;
                }

                for (InstIndex = 0; ; )
                {
                    Info = QueryKeptEntry(HwKey, FALSE, InstIndex, &Status);
                    if (!Info)
                        break;
                    if (Info->NameLength >= sizeof(InstName))
                    {
                        RtlFreeHeap(ProcessHeap, 0, Info);
                        ++InstIndex;
                        continue;
                    }
                    RtlCopyMemory(InstName, Info->Name, Info->NameLength);
                    InstName[Info->NameLength / sizeof(WCHAR)] = UNICODE_NULL;
                    RtlFreeHeap(ProcessHeap, 0, Info);

                    if (!PrefixMatchBoundaryW(InstName, Prefix))
                    {
                        ++InstIndex;
                        continue;
                    }

                    /* A descendant: fold its ParentIdPrefix in, then delete it. */
                    RtlInitUnicodeString(&Name, InstName);
                    if (NT_SUCCESS(OpenKeptKey(HwKey, &Name, KEY_QUERY_VALUE, &InstKey)))
                    {
                        if (ReadParentIdPrefix(InstKey, ChildPrefix, ARRAYSIZE(ChildPrefix)))
                            RememberStalePrefix(Stale, ChildPrefix);
                        NtClose(InstKey);
                    }

                    DPRINT1("Upgrade: removing stale descendant %S\\%S\\%S\n",
                            EnumeratorName, HwName, InstName);
                    if (!NT_SUCCESS(DeleteKeptSubkeyStatus(HwKey, InstName)))
                        ++InstIndex; /* could not delete: move on, never spin on it */
                }
                NtClose(HwKey);
            }
            NtClose(EnumeratorKey);
        }
    }
    NtClose(EnumKey);
}

/* Drop drive-letter and volume bindings in MountedDevices whose unique id
 * embeds a stale ParentIdPrefix. The disk's own letter is keyed by the MBR
 * signature, not an instance path, so it is not matched and C: is preserved;
 * only the orphaned removable/volume bindings go, letting the re-enumerated
 * device take its letter back on first boot. */
static VOID
PurgeStaleMountedDevices(
    _In_ HANDLE Hklm,
    _In_ PSTALE_NODE_SET Stale)
{
    HANDLE Key;
    PKEY_VALUE_FULL_INFORMATION Info;
    UNICODE_STRING Name;
    WCHAR ValueName[MAX_PATH];
    NTSTATUS Status;
    ULONG Index, i;
    BOOLEAN Match;

    if (!NT_SUCCESS(OpenKeptKeyPath(Hklm, MOUNTEDDEVICES_PATH,
                                    KEY_QUERY_VALUE | KEY_SET_VALUE, &Key)))
    {
        return;
    }

    for (Index = 0; ; )
    {
        Info = QueryKeptEntry(Key, TRUE, Index, &Status);
        if (!Info)
            break;

        Match = FALSE;
        if (Info->DataLength && Info->NameLength < sizeof(ValueName))
        {
            const UCHAR *Data = (const UCHAR *)Info + Info->DataOffset;
            for (i = 0; i < Stale->Count; ++i)
            {
                if (ContainsWideString(Data, Info->DataLength, Stale->ParentIdPrefix[i]))
                {
                    Match = TRUE;
                    break;
                }
            }
        }

        if (Match)
        {
            RtlCopyMemory(ValueName, Info->Name, Info->NameLength);
            ValueName[Info->NameLength / sizeof(WCHAR)] = UNICODE_NULL;
            RtlFreeHeap(ProcessHeap, 0, Info);

            RtlInitUnicodeString(&Name, ValueName);
            DPRINT1("Upgrade: dropping orphaned MountedDevices binding %wZ\n", &Name);
            if (NT_SUCCESS(NtDeleteValueKey(Key, &Name)))
                continue; /* entries shift down: re-read this index */
        }
        else
        {
            RtlFreeHeap(ProcessHeap, 0, Info);
        }
        ++Index;
    }
    NtClose(Key);
}

VOID
RegRemoveStaleDeviceNodes(VOID)
{
    HANDLE Hklm;
    PSTALE_NODE_SET Stale;
    ULONG i;

    Hklm = GetRootKeyByName(L"HKLM", NULL);
    if (!Hklm)
    {
        DPRINT1("RegRemoveStaleDeviceNodes: no HKLM root\n");
        return;
    }

    Stale = RtlAllocateHeap(ProcessHeap, 0, sizeof(*Stale));
    if (!Stale)
    {
        DPRINT1("RegRemoveStaleDeviceNodes: out of memory\n");
        return;
    }
    RtlZeroMemory(Stale, sizeof(*Stale));

    PurgeStalePciNodes(Hklm, Stale);

    if (Stale->Count == 0)
    {
        DPRINT("Upgrade: no stale legacy device nodes to migrate\n");
        RtlFreeHeap(ProcessHeap, 0, Stale);
        return;
    }

    PurgeStaleDeviceClosure(Hklm, Stale);
    PurgeStaleMountedDevices(Hklm, Stale);

    DPRINT1("Upgrade migrated %lu stale device-node prefix(es):\n", Stale->Count);
    for (i = 0; i < Stale->Count; ++i)
        DPRINT1("    stale prefix '%S'\n", Stale->ParentIdPrefix[i]);

    RtlFreeHeap(ProcessHeap, 0, Stale);
}

static
HANDLE
CreateTargetRootKey(
    _In_ PCWSTR KeyPath)
{
    UNICODE_STRING KeyName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE KeyHandle = NULL;
    NTSTATUS Status;

    RtlInitUnicodeString(&KeyName, KeyPath);
    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtCreateKey(&KeyHandle, KEY_ALL_ACCESS, &ObjectAttributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtCreateKey(%wZ) failed (Status 0x%08lx)\n", &KeyName, Status);
        return NULL;
    }
    return KeyHandle;
}

static
VOID
CloseTargetRootKeys(VOID)
{
    UINT i;

    for (i = 0; i < ARRAYSIZE(RootKeys); ++i)
    {
        if (RootKeys[i].Handle)
        {
            NtFlushKey(RootKeys[i].Handle);
            NtDeleteKey(RootKeys[i].Handle);
            NtClose(RootKeys[i].Handle);
            RootKeys[i].Handle = NULL;
        }
    }
}

NTSTATUS
RegMountTargetHives(
    IN PUNICODE_STRING NtSystemRoot)
{
    NTSTATUS Status;
    BOOLEAN PrivilegeSet[2] = {FALSE, FALSE};
    HANDLE KeyHandle;
    UINT i;

    Status = RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[0]);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[1]);
    if (!NT_SUCCESS(Status))
    {
        RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);
        return Status;
    }

    RootKeys[GetPredefKeyIndex(HKEY_LOCAL_MACHINE)].Handle = CreateTargetRootKey(REGISTRY_SETUP_MACHINE);
    RootKeys[GetPredefKeyIndex(HKEY_USERS)].Handle = CreateTargetRootKey(REGISTRY_SETUP_USER);

    for (i = 0; i < ARRAYSIZE(RegistryHives); ++i)
    {
        Status = ConnectRegistry(NULL,
                                 RegistryHives[i].HiveRegistryPath,
                                 NtSystemRoot,
                                 RegistryHives[i].HiveName);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ConnectRegistry(%S) failed, Status 0x%08lx\n", RegistryHives[i].HiveName, Status);
            break;
        }

        Status = CreateSymLinkKey(RootKeys[GetPredefKeyIndex(RegistryHives[i].PredefKeyHandle)].Handle,
                                  RegistryHives[i].RegSymLink,
                                  RegistryHives[i].HiveRegistryPath);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("CreateSymLinkKey(%S) failed, Status 0x%08lx\n", RegistryHives[i].RegSymLink, Status);
            DisconnectRegistry(NULL, RegistryHives[i].HiveRegistryPath, 1);
            break;
        }
    }

    if (NT_SUCCESS(Status))
    {
        RootKeys[GetPredefKeyIndex(HKEY_CURRENT_USER)].Handle =
            CreateTargetRootKey(RootKeys[GetPredefKeyIndex(HKEY_CURRENT_USER)].MountPoint);
        RootKeys[GetPredefKeyIndex(HKEY_CLASSES_ROOT)].Handle =
            CreateTargetRootKey(RootKeys[GetPredefKeyIndex(HKEY_CLASSES_ROOT)].MountPoint);

        KeyHandle = CreateTargetRootKey(REGISTRY_SETUP_MACHINE L"SYSTEM\\ControlSet001");
        if (KeyHandle)
            NtClose(KeyHandle);

        Status = CreateSymLinkKey(RootKeys[GetPredefKeyIndex(HKEY_LOCAL_MACHINE)].Handle,
                                  L"SYSTEM\\CurrentControlSet",
                                  REGISTRY_SETUP_MACHINE L"SYSTEM\\ControlSet001");
        if (!NT_SUCCESS(Status))
            DPRINT1("CreateSymLinkKey(CurrentControlSet) failed, Status 0x%08lx\n", Status);
    }
    else
    {
        while (i-- > 0)
        {
            DeleteSymLinkKey(RootKeys[GetPredefKeyIndex(RegistryHives[i].PredefKeyHandle)].Handle,
                             RegistryHives[i].RegSymLink);
            DisconnectRegistry(NULL, RegistryHives[i].HiveRegistryPath, 1);
        }
        CloseTargetRootKeys();
    }

    RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, PrivilegeSet[1], FALSE, &PrivilegeSet[1]);
    RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);

    return Status;
}

VOID
RegUnmountTargetHives(VOID)
{
    NTSTATUS Status;
    BOOLEAN PrivilegeSet[2] = {FALSE, FALSE};
    UINT i;

    Status = RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[0]);
    if (!NT_SUCCESS(Status))
        return;

    Status = RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, TRUE, FALSE, &PrivilegeSet[1]);
    if (!NT_SUCCESS(Status))
    {
        RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);
        return;
    }

    for (i = 0; i < ARRAYSIZE(RegistryHives); ++i)
    {
        DeleteSymLinkKey(RootKeys[GetPredefKeyIndex(RegistryHives[i].PredefKeyHandle)].Handle,
                         RegistryHives[i].RegSymLink);

        Status = DisconnectRegistry(NULL, RegistryHives[i].HiveRegistryPath, 1);
        if (!NT_SUCCESS(Status))
            DPRINT1("Unmounting '%S' failed, Status 0x%08lx\n", RegistryHives[i].HiveRegistryPath, Status);
    }

    CloseTargetRootKeys();

    RtlAdjustPrivilege(SE_BACKUP_PRIVILEGE, PrivilegeSet[1], FALSE, &PrivilegeSet[1]);
    RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, PrivilegeSet[0], FALSE, &PrivilegeSet[0]);
}

/* EOF */
