/*
 * PROJECT:     LiberNT PacketMon provider
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The NPI the PacketMon provider offers, as measured on Windows 11 26100
 *
 * The client half of this interface lives in
 * drivers/network/netadaptercx/inc/pktmonclnt.h and is the source of truth for
 * these shapes; that header also carries the client globals, so a provider
 * cannot include it. The definitions are therefore repeated here, and every
 * size the specification measured is pinned with a C_ASSERT below: if either
 * side is edited without the other, the build stops rather than producing two
 * drivers that disagree about a structure at runtime.
 *
 * Measured shapes: net/spec/PKTMON-NMR-SPEC.md sections 3 and 6.
 */

#ifndef _PKTMONP_H_
#define _PKTMONP_H_

/* {2227E815-8D8B-11D4-ABAD-009027719E09} */
static const NPIID PktMonNpiId =
    { 0x2227e815, 0x8d8b, 0x11d4, { 0xab, 0xad, 0x00, 0x90, 0x27, 0x71, 0x9e, 0x09 } };

typedef enum _PKTMON_COMPONENT_TYPE
{
    PktMonComp_Unknown = 0,
    PktMonComp_NetCx = 11,
} PKTMON_COMPONENT_TYPE;

typedef enum _PKTMON_COMP_PROPERTY_ID
{
    PktMonCompProp_IfIndex = 1,
    PktMonCompProp_NdisMedium = 2,
    PktMonCompProp_PhysAddress = 3,
} PKTMON_COMP_PROPERTY_ID;

typedef struct _PKTMON_COMPONENT_IN
{
    ULONG Size;
    PVOID ClientComponentContext;
    PCUNICODE_STRING DriverName;
    PCUNICODE_STRING Name;
    ULONG Type;
    ULONG DirTagIn;
    ULONG DirTagOut;
} PKTMON_COMPONENT_IN;

typedef struct _PKTMON_COMP_PROPERTY_IN
{
    ULONG Size;
    ULONG PropertyId;
    void const * Value;
    ULONG ValueLength;
} PKTMON_COMP_PROPERTY_IN;

typedef struct _PKTMON_EDGE_IN
{
    ULONG Size;
    PCUNICODE_STRING Name;
    ULONG DirTagIn;
    ULONG DirTagOut;
} PKTMON_EDGE_IN;

typedef struct _PKTMON_PACKET_LOG_IN
{
    ULONG Size;
    PNET_BUFFER_LIST Nbl;
    ULONG PacketType;
    ULONG Direction;
    ULONG Reserved;
    PVOID HeaderInfo;
} PKTMON_PACKET_LOG_IN;

typedef struct _PKTMON_COMP_ENABLE_IN
{
    ULONG Size;
    PVOID ClientComponentContext;
    BOOLEAN FlowEnabled;
    BOOLEAN DropEnabled;
} PKTMON_COMP_ENABLE_IN;

typedef NTSTATUS PKTMON_PROVIDER_COMPONENT_REGISTER(PVOID, PKTMON_COMPONENT_IN const *, PVOID *);
typedef void PKTMON_PROVIDER_COMPONENT_UNREGISTER(PVOID, PVOID);
typedef NTSTATUS PKTMON_PROVIDER_SET_COMP_PROPERTY(PVOID, PVOID, PKTMON_COMP_PROPERTY_IN const *);
typedef NTSTATUS PKTMON_PROVIDER_ADD_EDGE(PVOID, PVOID, PKTMON_EDGE_IN const *, PVOID *);
typedef void PKTMON_PROVIDER_NBL_LOG(PVOID, PVOID, PKTMON_PACKET_LOG_IN const *, PVOID);
typedef void PKTMON_PROVIDER_NBL_DROP(PVOID, PVOID, PKTMON_PACKET_LOG_IN const *, PVOID, PVOID);

typedef struct _PKTMON_PROVIDER_DISPATCH
{
    USHORT Version;
    USHORT Size;
    PKTMON_PROVIDER_COMPONENT_REGISTER * ComponentRegister;
    PKTMON_PROVIDER_COMPONENT_UNREGISTER * ComponentUnregister;
    PKTMON_PROVIDER_SET_COMP_PROPERTY * SetCompProperty;
    PKTMON_PROVIDER_ADD_EDGE * AddEdge;
    PKTMON_PROVIDER_NBL_LOG * NblLog;
    PKTMON_PROVIDER_NBL_DROP * NblDrop;
} PKTMON_PROVIDER_DISPATCH;

typedef void PKTMON_CLIENT_ENABLE(BOOLEAN);
typedef void PKTMON_CLIENT_COMPONENT_ENABLE(PKTMON_COMP_ENABLE_IN const *);
typedef void PKTMON_CLIENT_COMPONENT_CLOSE(PVOID);

typedef struct _PKTMON_CLIENT_DISPATCH
{
    USHORT Version;
    USHORT Size;
    PKTMON_CLIENT_ENABLE * ClientEnable;
    PKTMON_CLIENT_COMPONENT_ENABLE * ComponentEnable;
    PKTMON_CLIENT_COMPONENT_CLOSE * ComponentClose;
} PKTMON_CLIENT_DISPATCH;

/*
 * Every block below carries its own Size and every entry point refuses one whose
 * Size is not sizeof(*In), so a client built against a drifted header is refused
 * rather than misread. These asserts pin the layout at build time instead.
 *
 * The 64-bit column is what the specification measured on Windows 11 26100.
 * The 32-bit column is NOT measured - 26100 is a 64-bit system and there is no
 * 32-bit Windows to measure - it is DERIVED from the member list at the pointer
 * width, and it is written out rather than left to the compiler so that a member
 * added or reordered breaks the build on both architectures instead of only on
 * amd64. Every one of these structures contains at least one pointer, which is
 * why the two columns differ at all; asserting the 64-bit numbers
 * unconditionally is what broke the i386 build (C2118: negative subscript).
 */
#ifdef _WIN64
C_ASSERT(sizeof(PKTMON_COMPONENT_IN) == 0x30);
C_ASSERT(sizeof(PKTMON_COMP_PROPERTY_IN) == 0x18);
C_ASSERT(sizeof(PKTMON_EDGE_IN) == 0x18);
C_ASSERT(sizeof(PKTMON_PACKET_LOG_IN) == 0x28);
C_ASSERT(sizeof(PKTMON_COMP_ENABLE_IN) == 0x18);
C_ASSERT(sizeof(PKTMON_PROVIDER_DISPATCH) == 0x38);
C_ASSERT(sizeof(PKTMON_CLIENT_DISPATCH) == 0x20);
#else
C_ASSERT(sizeof(PKTMON_COMPONENT_IN) == 0x1C);
C_ASSERT(sizeof(PKTMON_COMP_PROPERTY_IN) == 0x10);
C_ASSERT(sizeof(PKTMON_EDGE_IN) == 0x10);
C_ASSERT(sizeof(PKTMON_PACKET_LOG_IN) == 0x18);
C_ASSERT(sizeof(PKTMON_COMP_ENABLE_IN) == 0x0C);
C_ASSERT(sizeof(PKTMON_PROVIDER_DISPATCH) == 0x1C);
C_ASSERT(sizeof(PKTMON_CLIENT_DISPATCH) == 0x10);
#endif

#endif /* _PKTMONP_H_ */
