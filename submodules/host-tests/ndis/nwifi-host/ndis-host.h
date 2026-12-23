/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel definitions needed to build the Native WiFi supplicant on the host
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Keep these real headers out: they need the whole NDIS and kernel header set. */
#define _NWIFI_H_
#define _NTDDNDIS_

#define VOID void
#define NTAPI
#define CONST const
#define TRUE 1
#define FALSE 0
#define FAR
#define _In_
#define _In_opt_
#define _Out_
#define _Out_opt_
#define _Inout_
#define _In_reads_bytes_(x)
#define _In_reads_bytes_opt_(x)
#define _Out_writes_bytes_(x)
#define _Inout_updates_bytes_(x)
#define _Field_range_(a, b)
#define _Field_size_(x)
#define _Field_size_part_(a, b)
#define _Field_size_bytes_(x)
#define __inline inline
#define WINAPI_FAMILY_PARTITION(x) 1
#define DEFINE_GUID(...)
#define CTL_CODE(...) 0
#define ANYSIZE_ARRAY 1

typedef void *PVOID, *NDIS_HANDLE, *HANDLE;
typedef uint8_t UCHAR, *PUCHAR, BOOLEAN, *PBOOLEAN;
typedef char CHAR;
typedef uint16_t USHORT, *PUSHORT, WCHAR;
typedef uint32_t ULONG, *PULONG, UINT32, DWORD, NDIS_OID;
typedef unsigned int UINT;
typedef int32_t LONG, INT32, BOOL, NTSTATUS, NDIS_STATUS;
typedef uint64_t ULONG64, ULONGLONG, UINT64;
typedef int64_t LONGLONG;
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef size_t SIZE_T;
typedef union _LARGE_INTEGER { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct _GUID { ULONG Data1; USHORT Data2, Data3; UCHAR Data4[8]; } GUID;
typedef struct _NDIS_OBJECT_HEADER { UCHAR Type, Revision; USHORT Size; } NDIS_OBJECT_HEADER;
typedef struct _NDIS_STATUS_INDICATION *PNDIS_STATUS_INDICATION;
typedef VOID (*NDIS_IO_WORKITEM_ROUTINE)(PVOID Context, NDIS_HANDLE WorkItem);
typedef enum _NDIS_REQUEST_TYPE { NdisRequestQueryInformation, NdisRequestSetInformation } NDIS_REQUEST_TYPE;
typedef int NDIS_SPIN_LOCK, KSPIN_LOCK, KEVENT, KTIMER, KDPC;
typedef ULONG NDIS_PORT_NUMBER, *PNDIS_PORT_NUMBER;

#define NDIS_STATUS_SUCCESS             ((NDIS_STATUS)0)
#define NDIS_STATUS_FAILURE             ((NDIS_STATUS)0xC0000001)
#define NDIS_STATUS_RESOURCES           ((NDIS_STATUS)0xC000009A)
#define NDIS_STATUS_NOT_SUPPORTED       ((NDIS_STATUS)0xC00000BB)
#define NDIS_STATUS_INVALID_LENGTH      ((NDIS_STATUS)0xC0010014)
#define NDIS_STATUS_INVALID_DATA        ((NDIS_STATUS)0xC0010015)
#define NDIS_OBJECT_TYPE_DEFAULT        0x80
#define NT_SUCCESS(s)                   ((s) >= 0)
#define ARRAYSIZE(a)                    (sizeof(a) / sizeof((a)[0]))
#define FIELD_OFFSET(t, f)              ((ULONG)offsetof(t, f))
#define UNREFERENCED_PARAMETER(p)       ((void)(p))
#define ASSERT                          assert
#define DPRINT1(...)                    ((void)0)
#define DPRINT(...)                     ((void)0)
#define RtlCopyMemory                   memcpy
#define RtlZeroMemory(p, n)             memset(p, 0, n)
#define RtlSecureZeroMemory(p, n)       memset(p, 0, n)
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 2

static inline SIZE_T RtlCompareMemory(const void *A, const void *B, SIZE_T Length)
{
    SIZE_T Index;

    for (Index = 0; Index < Length && ((const UCHAR *)A)[Index] == ((const UCHAR *)B)[Index]; Index++);
    return Index;
}

/* The lock must be free when taken and held when released. */
static inline void NdisAcquireSpinLock(NDIS_SPIN_LOCK *Lock) { assert(*Lock == 0); *Lock = 1; }
static inline void NdisReleaseSpinLock(NDIS_SPIN_LOCK *Lock) { assert(*Lock == 1); *Lock = 0; }

NTSTATUS BCryptGenRandom(PVOID Algorithm, PUCHAR Buffer, ULONG Length, ULONG Flags);

#include <windot11.h>
#include <reactos/nwifi_ioctl.h>

#define IEEE80211_ADDR_LEN              6
#define IEEE80211_ELEMENT_RSN           48
#define IEEE80211_ELEMENT_RSNXE         244
#define IEEE80211_ELEMENT_EXTENSION     255
#define IEEE80211_EXT_ANTI_CLOGGING_TOKEN 93
#define IEEE80211_RSNXE_SAE_H2E         0x20
#define IEEE80211_STATUS_SAE_ANTI_CLOGGING 76
#define IEEE80211_STATUS_SAE_UNSUPPORTED_GROUP 77
#define IEEE80211_STATUS_SAE_HASH_TO_ELEMENT 126

typedef struct _NWIFI_ADAPTER
{
    ULONG InterfaceIndex;
    UCHAR MacAddress[IEEE80211_ADDR_LEN];
} NWIFI_ADAPTER, *PNWIFI_ADAPTER;

#include <msm.h>

PVOID NwifiAllocate(SIZE_T Size);
VOID NwifiFree(PVOID Buffer);
NDIS_STATUS NwifiDoRequest(PNWIFI_ADAPTER Adapter, NDIS_REQUEST_TYPE Type, NDIS_OID Oid, PVOID Buffer, ULONG Length, PULONG Processed);
VOID NwifiQueueNotification(ULONG InterfaceIndex, NWIFI_NOTIFICATION_CODE Code, NDIS_STATUS StatusCode);
NDIS_STATUS NwifiInjectL2Frame(PNWIFI_ADAPTER Adapter, PUCHAR DestMac, USHORT EtherType, PUCHAR Payload, ULONG PayloadLength, BOOLEAN SendUnencrypted);
