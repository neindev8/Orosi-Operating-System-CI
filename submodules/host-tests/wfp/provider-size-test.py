# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     A provider whose size computation overflows is refused, not allocated short
# COPYRIGHT:   Copyright 2027 LiberNT contributors
#
# The provider add folds a header, a management record and a service name into one SIZE_T and
# allocates the result. WfpMgmtSize bounds the management figure only at MAXULONG, and the
# provider data size inside that figure is the caller's. Where SIZE_T is four bytes, MAXULONG is
# the whole of it, so the sum wraps and the block is far smaller than the copies that follow fill.
#
# The width of SIZE_T is the whole bug, so this compiles the real code twice with SIZE_T set to
# each width, rather than building the fixture itself for another architecture. That needs no
# -m32 and no multilib on the runner, and it still exercises the arithmetic that wraps. It does
# not pretend to be a 32-bit kernel: pointers stay the host's width. Only the size arithmetic -
# which is what overflows - changes.
import argparse
import pathlib
import re
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--root', required=True)
parser.add_argument('--cc', required=True)
parser.add_argument('--source', help='engine.c to test instead of the one under --root')
args = parser.parse_args()
source = pathlib.Path(args.source or
                      pathlib.Path(args.root) / 'drivers/network/netio/wfp/engine.c').read_text()

mgmtsize = re.search(r'(?ms)^WfpMgmtSize\(\n.*?^\}\n', source)
add = re.search(r'(?ms)^FwpmProviderAdd0\(\n.*?^\}\n', source)
assert mgmtsize, 'WfpMgmtSize was not found in engine.c'
assert add, 'FwpmProviderAdd0 was not found in engine.c'

FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if WFP_SIZE_BITS == 32
typedef unsigned int SIZE_T;
#else
typedef unsigned long long SIZE_T;
#endif
typedef SIZE_T *PSIZE_T;

typedef int NTSTATUS;
typedef unsigned char BOOLEAN, UCHAR, *PUCHAR, KIRQL;
typedef unsigned short WCHAR, *PWSTR;
typedef unsigned int UINT32, ULONG;
typedef unsigned long long UINT64;
typedef void *PVOID, *HANDLE, *PSECURITY_DESCRIPTOR;

#define _In_
#define _In_opt_
#define _Out_
#define NTAPI
#define TRUE 1
#define FALSE 0
#define NULL ((void *)0)
#define MAXULONG 0xFFFFFFFFu
#define WFP_TAG 0x21706677
#define NonPagedPoolNx 512
#define FWPM_SESSION_FLAG_DYNAMIC 1
#define WFP_STATE_UNCOMMITTED 0x01
#define ALIGN_UP_BY(s, a) (((SIZE_T)(s) + ((a) - 1)) & ~(SIZE_T)((a) - 1))
#define NT_SUCCESS(s) ((s) >= 0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))

#define STATUS_SUCCESS               0
#define STATUS_INVALID_PARAMETER     ((NTSTATUS)0xC000000D)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009A)
#define STATUS_INTEGER_OVERFLOW      ((NTSTATUS)0xC0000095)
#define STATUS_FWP_NULL_POINTER      ((NTSTATUS)0xC022001C)
#define STATUS_FWP_ALREADY_EXISTS    ((NTSTATUS)0xC0220009)

typedef struct { unsigned int d1; unsigned short d2, d3; unsigned char d4[8]; } GUID;
typedef struct _LIST_ENTRY { struct _LIST_ENTRY *Flink, *Blink; } LIST_ENTRY, *PLIST_ENTRY;
typedef struct { PWSTR name, description; } FWPM_DISPLAY_DATA0;
typedef struct { UINT32 size; UCHAR *data; } FWP_BYTE_BLOB;
typedef struct { GUID providerKey; FWPM_DISPLAY_DATA0 displayData; UINT32 flags;
                 FWP_BYTE_BLOB providerData; PWSTR serviceName; } FWPM_PROVIDER0;
typedef struct { LIST_ENTRY Link; UINT32 Flags; } WFP_MGMT, *PWFP_MGMT;
typedef struct { LIST_ENTRY Link; GUID Key; PWFP_MGMT Mgmt; PWSTR ServiceName;
                 ULONG ServiceNameBytes; UCHAR State; UINT64 OwnerSession; } WFP_PROVIDER,
                 *PWFP_PROVIDER;
typedef struct { UINT32 Flags; UINT64 Id; } WFP_SESSION, *PWFP_SESSION;

/* The block the add asked for, and the length the copies that follow it believe they have.
 * A real pool hands back exactly what was asked for, so a wrapped request gives a short block
 * and the fill runs off the end. Here the request is recorded instead, and checked against the
 * length worked out in full width below. */
static SIZE_T LastAllocBytes;
static int AllocCalls;
/* Above this the stub refuses, as a nonpaged pool refuses a multi-gigabyte request. That is how
 * a full-width build reaches its refusal, and it must not be mistaken for the check under test. */
#define STUB_POOL_LIMIT (64u * 1024u * 1024u)

static PVOID ExAllocatePoolWithTag(int Pool, SIZE_T Bytes, unsigned Tag)
{
    (void)Pool; (void)Tag;
    AllocCalls++;
    LastAllocBytes = Bytes;
    if (Bytes > STUB_POOL_LIMIT) { return NULL; }
    /* Hand back more room than was asked for, while recording what was asked for. A real pool
     * gives exactly the wrapped size and the writes that follow run off the end, which ends the
     * run with a signal and no output - a true failure, but an illegible one. The slack lets the
     * code under test finish so the check below can say plainly what went wrong. */
    return calloc(1, (size_t)Bytes + (1u << 20));
}
static void ExFreePoolWithTag(PVOID P, unsigned Tag) { (void)Tag; free(P); }
static void RtlZeroMemory(PVOID D, SIZE_T N) { memset(D, 0, (size_t)N); }
static void RtlCopyMemory(PVOID D, const void *S, SIZE_T N) { memcpy(D, S, (size_t)N); }
static void InitializeListHead(PLIST_ENTRY H) { H->Flink = H->Blink = H; }
static void InsertTailList(PLIST_ENTRY H, PLIST_ENTRY E)
{ E->Flink = H; E->Blink = H->Blink; H->Blink->Flink = E; H->Blink = E; }
static SIZE_T wcslen(const WCHAR *S) { SIZE_T n = 0; while (S[n]) { n++; } return n; }

static LIST_ENTRY WfpProviders;
static int WfpLock;
static WFP_SESSION TheSession;
static void KeAcquireSpinLock(int *L, KIRQL *I) { (void)L; *I = 0; }
static void KeReleaseSpinLock(int *L, KIRQL I) { (void)L; (void)I; }
static PWFP_PROVIDER WfpFindProviderLocked(const GUID *K) { (void)K; return NULL; }
static NTSTATUS WfpBeginOperation(HANDLE H, PWFP_SESSION *S, BOOLEAN *Implicit)
{ (void)H; *S = &TheSession; *Implicit = FALSE; return STATUS_SUCCESS; }
static NTSTATUS WfpEndOperation(BOOLEAN Implicit, NTSTATUS S) { (void)Implicit; return S; }

/* WfpMgmtFill would be the first thing to run off the end of a short block. It is not the code
 * under test, so it only reports how much it was asked to write. */
static SIZE_T LastFillBytes;
static void WfpMgmtFill(PWFP_MGMT M, const FWPM_DISPLAY_DATA0 *D, UINT32 F, const GUID *K,
                        const FWP_BYTE_BLOB *B)
{ (void)D; (void)F; (void)K; RtlZeroMemory(M, sizeof(*M)); LastFillBytes = B->size; }

static NTSTATUS WfpMgmtSize(const FWPM_DISPLAY_DATA0 *Display, const FWP_BYTE_BLOB *ProviderData,
                            PSIZE_T Size);

/* ---- real code, taken from engine.c ---- */
static NTSTATUS
@MGMTSIZE@
NTSTATUS NTAPI
@ADD@
/* ---- end of the real code ---- */

static int Failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); Failures++; } } while (0)

int main(void)
{
    static WCHAR Name[] = { 'p', 0 };
    static WCHAR Svc[] = { 's', 0 };
    static UCHAR Small[4] = { 1, 2, 3, 4 };
    FWPM_PROVIDER0 Provider;
    NTSTATUS Status;
    SIZE_T MgmtBytes;
    unsigned long long TrueNeed, Header, Mgmt;

    InitializeListHead(&WfpProviders);
    memset(&Provider, 0, sizeof(Provider));
    Provider.displayData.name = Name;
    Provider.serviceName = Svc;
    /* WfpMgmtSize refuses anything that would carry its own total past MAXULONG, so the largest
     * management figure a caller can reach is MAXULONG exactly. Ask for precisely that, behind a
     * buffer of four real bytes: the add then has only a header and a service name left to add,
     * and where SIZE_T is four bytes there is no room left for them. Picking a round number
     * instead leaves headroom and the sum never wraps - the first version of this test did that
     * and passed on the unfixed code, which is the one result a red must never give. */
    MgmtBytes = ALIGN_UP_BY(sizeof(WFP_MGMT), sizeof(UINT64))
              + (wcslen(Name) + 1) * sizeof(WCHAR);
    Provider.providerData.size = (UINT32)(MAXULONG - MgmtBytes);
    Provider.providerData.data = Small;

    LastAllocBytes = 0; AllocCalls = 0; LastFillBytes = 0;
    Status = FwpmProviderAdd0((HANDLE)1, &Provider, NULL);

    /* What the block would have to hold, worked out where nothing can wrap. */
    Header = ((unsigned long long)sizeof(WFP_PROVIDER) + 7ull) & ~7ull;
    Mgmt = (unsigned long long)MgmtBytes + (unsigned long long)Provider.providerData.size;
    TrueNeed = Header + Mgmt + 2ull * 2ull;  /* and the service name */

    printf("SIZE_T is %u bits; add returned 0x%08X; asked the pool for %llu bytes "
           "(%d call(s)); a full-width sum needs %llu\n",
           (unsigned)(8 * sizeof(SIZE_T)), (unsigned)Status,
           (unsigned long long)LastAllocBytes, AllocCalls, TrueNeed);

    /* The point of the whole test. Refusing is right, whichever refusal it is. Succeeding is only
     * right if the block really was big enough - which, once the sum has wrapped, it never is. */
    if (NT_SUCCESS(Status))
    {
        CHECK((unsigned long long)LastAllocBytes >= TrueNeed);
        CHECK((unsigned long long)LastFillBytes <= (unsigned long long)LastAllocBytes);
    }
    else
    {
        printf("  refused, so nothing was allocated short\n");
    }

    if (Failures != 0) { printf("%d failure(s)\n", Failures); return 1; }
    printf("ok\n");
    return 0;
}
'''

fixture = FIXTURE.replace('@MGMTSIZE@', mgmtsize.group(0)).replace('@ADD@', add.group(0))

failed = []
with tempfile.TemporaryDirectory() as tmp:
    tmp = pathlib.Path(tmp)
    src = tmp / 'provider-size.c'
    src.write_text(fixture)
    for bits in (64, 32):
        exe = tmp / ('t%d' % bits)
        build = subprocess.run([args.cc, '-std=c11', '-Wno-attributes',
                                '-DWFP_SIZE_BITS=%d' % bits, str(src), '-o', str(exe)],
                               capture_output=True, text=True)
        if build.returncode != 0:
            print('SIZE_T %d bits: the fixture did not build' % bits)
            print(build.stderr[-3000:])
            failed.append(bits)
            continue
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        print('SIZE_T %d bits: %s' % (bits, run.stdout.strip()))
        if run.returncode != 0:
            # A run that dies on a signal prints nothing, and silence is the one thing a failing
            # test must not be: say how it ended and what it said on the way out.
            if run.returncode < 0:
                print('  the run was killed by signal %d - the short block was written past its end'
                      % -run.returncode)
            else:
                print('  the run exited %d' % run.returncode)
            if run.stderr.strip():
                print('  stderr: %s' % run.stderr.strip()[-500:])
            failed.append(bits)

if failed:
    raise SystemExit('the provider size computation is wrong at %s'
                     % ', '.join('%d-bit SIZE_T' % b for b in failed))
print('both widths refuse an oversized provider')
