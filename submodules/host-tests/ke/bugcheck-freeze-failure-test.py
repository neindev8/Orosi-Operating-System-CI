# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Bugcheck ownership and incomplete-freeze debugger regression
# COPYRIGHT:   Copyright 2026 LiberNT contributors
import argparse
import pathlib
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--root', required=True)
parser.add_argument('--cc', required=True)
args = parser.parse_args()
root = pathlib.Path(args.root)
bug = (root / 'ntoskrnl/ke/bug.c').read_text()
freeze = (root / 'ntoskrnl/ke/freeze.c').read_text()
kd = (root / 'ntoskrnl/kd64/kdapi.c').read_text()


def body(source, name):
    start = source.index('\n' + name + '(')
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[opening + 1:end - 1]


start = bug.index('    if (!KiClaimBugCheckEntry(Prcb))', bug.index('KeBugCheckWithTf('))
end = bug.index('    IsDoubleFault =', start)
prologue = bug[start:end]
trap = (root / 'ntoskrnl/kd64/kdtrap.c').read_text()
assert 'KdEnterDebugger(TrapFrame, ExceptionFrame);\n    if (KiHasFreezeFailure()) return TRUE;' in trap
assert 'KdExitDebugger(Enable);\n    if (KiHasFreezeFailure()) return TRUE;' in trap
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <sched.h>
#define VOID void
#define TRUE 1
#define FALSE 0
#define NULLPTR ((void *)0)
typedef int BOOLEAN, LONG, KIRQL;
typedef unsigned long ULONG;
typedef uintptr_t ULONG_PTR;
typedef void *PVOID;
typedef struct { int DebuggerSavedIRQL; } KPRCB, *PKPRCB;
typedef void *PKTRAP_FRAME, *PKEXCEPTION_FRAME;
typedef struct { long long QuadPart; } LARGE_INTEGER;
static PVOID volatile KiBugCheckEntryOwner;
static volatile LONG KiFreezeFailure;
static ULONG KeBugCheckActive;
static ULONG_PTR KiBugCheckData[5];
static KPRCB Cpus[8];
static _Thread_local PKPRCB Current;
static jmp_buf Jump;
static int Disabled, SimulateFailure, FreezeCalls, PortCalls, InterruptTimeCalls;
static int KdEnteredDebugger, KdpDebuggerNestedDepth, KiFreezeFlag;
static int KdpDebuggerLock, KdpPortLocked;
static LARGE_INTEGER KdTimerStop, KdTimerStart, KdTimerDifference;
static volatile int Start, Winners;
#define InterlockedCompareExchangePointer(p,v,c) __sync_val_compare_and_swap((p),(c),(v))
#define InterlockedCompareExchange(p,v,c) __sync_val_compare_and_swap((p),(c),(v))
#define InterlockedExchange(p,v) __sync_lock_test_and_set((p),(v))
#define InterlockedIncrement(p) __sync_add_and_fetch((p),1)
static PKPRCB KeGetCurrentPrcb(void) { return Current; }
static int KeGetCurrentIrql(void) { return 0; }
static void HalHaltSystem(void) { longjmp(Jump, 1); }
static void Disable(void) { Disabled++; }
static int Restarts;
static void KiRestartAfterBugCheck(void) { assert(Disabled); Restarts++; }
#define _disable() Disable()
static int NestedEntries;
/* the restart after a stop whose callbacks fault every time */
static ULONG KeBugCheckOwnerRecursionCount;
static BOOLEAN KiCrashFrameDrawn, KiCrashRenderActive, DrawFaults;
static int Draws, Callbacks, Fallbacks, Halts;
static ULONG Waited;
static unsigned long long Uptime;
static BOOLEAN RestartOff;
static BOOLEAN KiIsRestartWanted(void) { return !RestartOff; }
static unsigned long long KeQueryInterruptTime(void) { return Uptime; }
static void KeStallExecutionProcessor(ULONG Us) { Waited += Us / 1000; }
#define HalRebootRoutine 3
typedef long long LONG64;
#define InterlockedExchange64(p,v) __atomic_exchange_n((p),(v),__ATOMIC_SEQ_CST)
#define InterlockedCompareExchange64(p,v,c) __sync_val_compare_and_swap((p),(c),(v))
static long long Clock;
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *f) { LARGE_INTEGER r = {Clock}; if (f) f->QuadPart = 1000; return r; }
@LIMITS@
static volatile LONG64 KiRestartDeadline;
static void HalReturnToFirmware(int r) { (void)r; longjmp(Jump, 2); }
static void KiSetRestartDeadline(ULONG Seconds) { @ARM@ }
static void KiCheckRestartDeadline(void) { @CHECK@ }
static void KiCrashDumpBlockWritten(void) { @BLOCK@ }
static void Nested(void);
static void KiDrawRestart(ULONG s) { (void)s; Draws++; if (DrawFaults) Nested(); }
static void RestartReal(void) { @RESTART@ }
#define KeRaiseIrql(a,b) ((void)(b))
#define RtlStringCbPrintfA(b,c,...) snprintf((b),(c),__VA_ARGS__)
#define KiLogBugCheckString(l) ((void)(l))
#define KiCrashFallbackScreen(l) (Fallbacks++)
#define KdEnableBugCheckDebugger() ((void)0)
#define KiBugCheckDebugBreak(s) ((void)0)
#define KiRestartAfterBugCheck RestartReal
#define HalHaltSystem() do { Halts++; longjmp(Jump, 1); } while (0)
typedef char CHAR;
static void KiDoBugCheckCallbacks(void) { Callbacks++; Nested(); }
static void NestedReal(ULONG BugCheckCode, ULONG_PTR BugCheckParameter1, ULONG_PTR BugCheckParameter2,
                       ULONG_PTR BugCheckParameter3, ULONG_PTR BugCheckParameter4) { @NESTED@ }
static void Nested(void) { NestedReal(1, 2, 3, 4, 5); }
#undef KiRestartAfterBugCheck
#undef HalHaltSystem
static void KiHandleNestedBugCheck(ULONG c, ULONG_PTR p1, ULONG_PTR p2, ULONG_PTR p3, ULONG_PTR p4) {
    (void)c; (void)p1; (void)p2; (void)p3; (void)p4;
    NestedEntries++;
    HalHaltSystem();
}
static BOOLEAN KiClaimBugCheckEntry(PKPRCB Prcb) { @CLAIM@ }
static BOOLEAN KiIsBugCheckEntryOwner(PKPRCB Prcb) { @OWNER@ }
static VOID KiSetFreezeFailure(void) { @SET@ }
static BOOLEAN KiHasFreezeFailure(void) { @HAS@ }
static void CrashPrologue(ULONG BugCheckCode, ULONG_PTR BugCheckParameter1,
                          ULONG_PTR BugCheckParameter2, ULONG_PTR BugCheckParameter3,
                          ULONG_PTR BugCheckParameter4) {
    PKPRCB Prcb = KeGetCurrentPrcb();
    @PROLOGUE@
    assert(!"continued beyond crash prologue");
}
static BOOLEAN KdpDebuggerLockOwnedByCurrentThread(void) { return FALSE; }
static LARGE_INTEGER KdpQueryPerformanceCounter(PKTRAP_FRAME t) { LARGE_INTEGER r = {0}; (void)t; return r; }
static BOOLEAN KeFreezeExecution(PKTRAP_FRAME t, PKEXCEPTION_FRAME e) {
    (void)t; (void)e; FreezeCalls++;
    if (SimulateFailure) KiSetFreezeFailure();
    return TRUE;
}
static void KiFreezeInterruptTime(void) { InterruptTimeCalls++; }
static BOOLEAN KeTryToAcquireSpinLockAtDpcLevel(int *p) { (void)p; PortCalls++; return TRUE; }
static void KdSave(BOOLEAN b) { (void)b; PortCalls++; }
static void KdpDprintf(const char *f, ...) { (void)f; PortCalls++; }
static BOOLEAN KdEnterDebugger(PKTRAP_FRAME TrapFrame, PKEXCEPTION_FRAME ExceptionFrame) { @ENTER@ }
static void *claim(void *p) {
    Current = p;
    while (!__atomic_load_n(&Start, __ATOMIC_ACQUIRE)) sched_yield();
    if (KiClaimBugCheckEntry(Current)) __atomic_fetch_add(&Winners, 1, __ATOMIC_RELAXED);
    return NULL;
}
int main(void) {
    pthread_t threads[8];
    int i;
    for (i=0; i<8; i++) assert(pthread_create(&threads[i], NULL, claim, &Cpus[i]) == 0);
    __atomic_store_n(&Start, 1, __ATOMIC_RELEASE);
    for (i=0; i<8; i++) assert(pthread_join(threads[i], NULL) == 0);
    assert(Winners == 1);
    for (i=0; i<8; i++) assert(KiIsBugCheckEntryOwner(&Cpus[i]) == ((PVOID)&Cpus[i] == KiBugCheckEntryOwner));

    KiBugCheckEntryOwner = NULL;
    Current = &Cpus[0];
    KiSetFreezeFailure();
    if (setjmp(Jump) == 0) CrashPrologue(0x1db, 11, 22, 33, 44);
    assert(KeBugCheckActive && Disabled == 1 && KiIsBugCheckEntryOwner(Current));
    assert(Restarts == 1);
    assert(KiBugCheckData[0] == 0x1db && KiBugCheckData[1] == 11 && KiBugCheckData[4] == 44);
    Current = &Cpus[1];
    if (setjmp(Jump) == 0) CrashPrologue(0x101, 1, 2, 3, 4);
    assert(Restarts == 1);
    assert(KiBugCheckData[0] == 0x1db && KiBugCheckData[1] == 11);
    if (setjmp(Jump) == 0) { (void)KdEnterDebugger(NULLPTR, NULLPTR); assert(!"nonowner returned"); }

    Current = &Cpus[0];
    assert(KdEnterDebugger(NULLPTR, NULLPTR) == FALSE);
    assert(FreezeCalls == 0 && PortCalls == 0 && InterruptTimeCalls == 0);
    KiFreezeFailure = FALSE;
    SimulateFailure = TRUE;
    assert(KdEnterDebugger(NULLPTR, NULLPTR) == TRUE);
    assert(FreezeCalls == 1 && KiHasFreezeFailure());
    assert(PortCalls == 0 && InterruptTimeCalls == 0 && !KdEnteredDebugger);

    Uptime = 200 * 10000000ULL; KiCrashFrameDrawn = TRUE;
    if (setjmp(Jump) == 0) RestartReal();
    assert(Draws == 10 && Waited == 10000);
    Uptime = 0; Draws = Waited = 0;
    if (setjmp(Jump) == 0) RestartReal();
    assert(Draws == 60 && Waited == 60000);
    Draws = 0; DrawFaults = TRUE;
    i = setjmp(Jump);
    if (i == 0) KiDoBugCheckCallbacks();
    assert(i == 2 && Callbacks == 2 && Draws == 0 && Halts == 0 && KeBugCheckOwnerRecursionCount == 2);

    /* a third fault, or a driver that never returns: the waiting processors restart the system */
    i = setjmp(Jump);
    if (i == 0) Nested();
    assert(i == 1 && Halts == 1 && KiRestartDeadline != 0);
    if (setjmp(Jump) == 0) { KiCheckRestartDeadline(); i = 9; }
    assert(i == 9);
    Clock += 30 * 1000 - 1;
    if (setjmp(Jump) == 0) { KiCheckRestartDeadline(); i = 10; }
    assert(i == 10);
    Clock++;
    RestartOff = TRUE; KiCheckRestartDeadline(); RestartOff = FALSE;
    i = setjmp(Jump);
    if (i == 0) KiCheckRestartDeadline();
    assert(i == 2);
    KiCheckRestartDeadline(); /* only one processor does it */
    RestartOff = TRUE; KiSetRestartDeadline(1); assert(KiRestartDeadline == 0);

    /* a slow dump goes on as long as blocks are written, a disk that stops answering ends it */
    RestartOff = FALSE;
    KiCrashDumpBlockWritten(); assert(KiRestartDeadline == 0); /* outside a stop */
    KiSetRestartDeadline(KI_RESTART_DUMP_TIME_LIMIT);
    for (int n = 0; n < 100; n++) {
        Clock += KI_RESTART_DUMP_TIME_LIMIT * 1000 - 1;
        i = setjmp(Jump);
        if (i == 0) KiCheckRestartDeadline();
        assert(i == 0);
        KiCrashDumpBlockWritten();
    }
    Clock += KI_RESTART_DUMP_TIME_LIMIT * 1000;
    i = setjmp(Jump);
    if (i == 0) KiCheckRestartDeadline();
    assert(i == 2);
    puts("bugcheck ownership and failed debugger freeze passed");
    return 0;
}
'''
for marker, source, name in [
    ('CLAIM', bug, 'KiClaimBugCheckEntry'),
    ('OWNER', bug, 'KiIsBugCheckEntryOwner'),
    ('SET', freeze, 'KiSetFreezeFailure'),
    ('HAS', freeze, 'KiHasFreezeFailure'),
    ('RESTART', bug, 'KiRestartAfterBugCheck'),
    ('NESTED', bug, 'KiHandleNestedBugCheck'),
    ('ARM', bug, 'KiSetRestartDeadline'),
    ('CHECK', bug, 'KiCheckRestartDeadline'),
    ('BLOCK', bug, 'KiCrashDumpBlockWritten'),
    ('ENTER', kd, 'KdEnterDebugger'),
]:
    fixture = fixture.replace('@' + marker + '@', body(source, name))
fixture = fixture.replace('@PROLOGUE@', prologue)
fixture = fixture.replace('@LIMITS@', '\n'.join(l for l in bug.splitlines() if l.startswith('#define KI_RESTART_')))
assert 'KiSetRestartDeadline(KI_RESTART_TIME_LIMIT);\n    KiDoBugCheckCallbacks();' in bug
dump = (root / 'ntoskrnl/kd64/kddump.c').read_text().split('static NTSTATUS KdpWriteStoragePhysical(', 1)[1].split('\n}\n', 1)[0]
assert dump.index('KiCrashDumpBlockWritten();') > dump.index('Storage.WriteRoutine(')
assert 'KiCheckRestartDeadline();' in body((root / 'ntoskrnl/ke/amd64/freeze.c').read_text(), 'KiFreezeWaitForThaw')
with tempfile.TemporaryDirectory(prefix='ke-bugcheck-freeze-') as tmp:
    path = pathlib.Path(tmp)
    (path / 'test.c').write_text(fixture)
    subprocess.run([args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True, timeout=10)