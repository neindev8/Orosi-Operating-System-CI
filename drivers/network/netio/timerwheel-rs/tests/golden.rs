//! Replays the black-box program that was run against the reference system and compares every
//! line of its output with the recorded run (`win11-26100-twtest.txt`).

use std::fmt::Write;
use timerwheel::*;

type P = *mut u8;

struct T {
    w: P,
    _wmem: Vec<u64>,
    e: [P; 8],
    _emem: Vec<Vec<u64>>,
    out: String,
}

unsafe fn r32(p: P, o: usize) -> u32 {
    (p.add(o) as *const u32).read_unaligned()
}
unsafe fn w32(p: P, o: usize, v: u32) {
    (p.add(o) as *mut u32).write_unaligned(v)
}
unsafe fn r16(p: P, o: usize) -> u16 {
    (p.add(o) as *const u16).read_unaligned()
}
unsafe fn rp(p: P, o: usize) -> P {
    (p.add(o) as *const P).read_unaligned()
}
unsafe fn wp(p: P, o: usize, v: P) {
    (p.add(o) as *mut P).write_unaligned(v)
}

impl T {
    fn new() -> T {
        let mut wmem = vec![0u64; (0x38 + 24 * 0x8001 + 64 + 7) / 8];
        let w = wmem.as_mut_ptr() as P;
        let mut emem: Vec<Vec<u64>> = (0..8).map(|_| vec![0u64; 8]).collect();
        let mut e = [std::ptr::null_mut(); 8];
        for i in 0..8 {
            e[i] = emem[i].as_mut_ptr() as P;
        }
        T { w, _wmem: wmem, e, _emem: emem, out: String::new() }
    }
    fn eid(&self, p: P) -> i32 {
        if p.is_null() {
            return -1;
        }
        for i in 0..8 {
            if p == self.e[i] {
                return i as i32;
            }
        }
        99
    }
    unsafe fn cur(&self) -> String {
        let c = rp(self.w, 0x10);
        let first = self.w.add(0x38);
        let slots = r16(self.w, 0x18) as usize + 1;
        if c >= first && (c as usize) < first as usize + 24 * slots && ((c as usize - first as usize) % 24) == 0 {
            return format!("slot{}", (c as usize - first as usize) / 24);
        }
        if c == self.w.add(0x28) {
            return "marker".into();
        }
        format!("E{}", self.eid(c))
    }
    unsafe fn s(&mut self, what: &str) {
        let w = self.w;
        let c = self.cur();
        writeln!(
            self.out,
            "   [{}] Base={} Cur={} Cached={} flags=0x{:x} cursor={}",
            what,
            r32(w, 0),
            r32(w, 4),
            r32(w, 8),
            r16(w, 0x1e),
            c
        )
        .unwrap();
    }
    unsafe fn es(&mut self, i: usize) {
        let e = self.e[i];
        writeln!(
            self.out,
            "   E{} Due={} linked={} t0={} t1={}",
            i,
            r32(e, 0x10),
            (rp(e, 0) != e) as i32,
            r32(e, 0x14),
            r32(e, 0x18)
        )
        .unwrap();
    }
    unsafe fn sm(&mut self) {
        let n = r16(self.w, 0x18) as usize + 1;
        self.out.push_str("   slotMin:");
        for i in 0..n {
            write!(self.out, " {}", r32(self.w, 0x38 + 24 * i + 0x10)).unwrap();
        }
        self.out.push('\n');
    }
    unsafe fn drain(&mut self) {
        let mut g = 0;
        loop {
            let x = RtlGetNextExpiredTimerWheelEntry(self.w);
            if x.is_null() || g >= 20 {
                break;
            }
            g += 1;
            let i = self.eid(x);
            let e = x;
            writeln!(self.out, " GetNextExpired -> E{} (Due {}, linked {})", i, r32(e, 0x10), (rp(e, 0) != e) as i32)
                .unwrap();
            let c = r32(self.w, 4);
            for off in [0x14usize, 0x18] {
                let t = r32(e, off);
                if t != 0 && (t.wrapping_sub(c) as i32) <= 0 {
                    w32(e, off, 0);
                }
            }
            let r = RtlReturnTimerWheelEntry(self.w, x);
            writeln!(self.out, " Return(E{}) after clearing fired timers -> {}", i, r).unwrap();
            self.es(i as usize);
            self.s("after Return");
        }
        self.out.push_str(" GetNextExpired -> NULL\n");
        self.s("drained");
    }
    unsafe fn new_e(&mut self, i: usize, t0: u32, t1: u32) {
        let e = self.e[i];
        for b in 0..0x40 {
            *e.add(b) = 0;
        }
        wp(e, 0, e);
        wp(e, 8, e);
        w32(e, 0x14, t0);
        w32(e, 0x18, t1);
    }
    unsafe fn cancel(&mut self, i: usize, tag: &str, show_nx: bool) {
        let mut ch: u8 = 7;
        let r = RtlCleanupTimerWheelEntry(self.w, self.e[i], &mut ch);
        writeln!(self.out, " Cleanup(E{}) -> {} changed={}", i, r, ch).unwrap();
        self.s(tag);
        self.sm();
        if show_nx {
            let n = RtlGetNextExpirationTimerWheelTick(self.w);
            writeln!(self.out, " nx={}", n).unwrap();
        }
    }
    unsafe fn nx(&mut self) -> u32 {
        RtlGetNextExpirationTimerWheelTick(self.w)
    }
}

unsafe fn run() -> String {
    let mut t = T::new();
    let w = t.w;
    t.out.push_str("== T1 parameter validation (Slots, TimersPerEntry) -> return\n");
    let ps: [(u16, u16); 9] = [(3, 1), (4, 0), (4, 1), (0x8000, 0x4000), (0x8001, 1), (4, 0x4001), (6, 1), (0, 1), (0xFFFF, 1)];
    for (a, b) in ps {
        let r = RtlInitializeTimerWheel(w, a, b, 0, 1);
        writeln!(t.out, " Init({},{}) -> {}", a, b, r).unwrap();
    }
    t.out.push_str("== T2 layout: Init(8,2,arg4=0x12345678,start=0) on 0xCC-filled memory\n");
    for i in 0..(0x38 + 24 * 8 + 32) {
        *w.add(i) = 0xCC;
    }
    let r = RtlInitializeTimerWheel(w, 8, 2, 0x12345678, 0);
    writeln!(t.out, " ret={}", r).unwrap();
    writeln!(
        t.out,
        " u32@0={} u32@4={} u32@8={} u32@0c=0x{:x} cursorOff=0x{:x} u16@18={} u16@1a={} u16@1c={} u16@1e=0x{:x} u64@20=0x{:x}",
        r32(w, 0),
        r32(w, 4),
        r32(w, 8),
        r32(w, 0xc),
        rp(w, 0x10) as usize - w as usize,
        r16(w, 0x18),
        r16(w, 0x1a),
        r16(w, 0x1c),
        r16(w, 0x1e),
        (w.add(0x20) as *const u64).read_unaligned()
    )
    .unwrap();
    writeln!(
        t.out,
        " marker@28 Flink-self={} Blink-self={}; slot0 self={} slot7 self={} slot u32@+10={} u32@+14=0x{:x}; byte after 0x38+8*24 = 0x{:x} (0xCC = untouched)",
        (rp(w, 0x28) == w.add(0x28)) as i32,
        (rp(w, 0x30) == w.add(0x28)) as i32,
        (rp(w, 0x38) == w.add(0x38)) as i32,
        (rp(w, 0x38 + 24 * 7) == w.add(0x38 + 24 * 7)) as i32,
        r32(w, 0x38 + 0x10),
        r32(w, 0x38 + 0x14),
        *w.add(0x38 + 24 * 8)
    )
    .unwrap();
    t.out.push_str("== T3 start tick 100, Slots 8: ");
    RtlInitializeTimerWheel(w, 8, 2, 0, 100);
    t.s("init100");
    t.out.push_str("== T4 suspend/resume on an empty wheel\n");
    writeln!(t.out, " IsSuspended={}", RtlIsTimerWheelSuspended(w)).unwrap();
    writeln!(t.out, " Suspend={}", RtlSuspendTimerWheel(w)).unwrap();
    t.s("suspended");
    writeln!(t.out, " IsSuspended={}", RtlIsTimerWheelSuspended(w)).unwrap();
    writeln!(t.out, " Resume(0)={}", RtlResumeTimerWheel(w, 0)).unwrap();
    t.s("resumed0");
    writeln!(t.out, " Resume(50) when running={}", RtlResumeTimerWheel(w, 50)).unwrap();
    t.s("after");
    let a = RtlSuspendTimerWheel(w);
    let b = RtlResumeTimerWheel(w, 37);
    writeln!(t.out, " Suspend={} Resume(37)={}", a, b).unwrap();
    t.s("resumed37");

    t.out.push_str("== T5 scheduling: Init(8,2,start=1)\n");
    RtlInitializeTimerWheel(w, 8, 2, 0, 1);
    t.s("init");
    let n = t.nx();
    writeln!(t.out, " NextExpirationTick={}", n).unwrap();
    t.s("after nx");
    let e = t.e;
    t.new_e(1, 5, 0);
    let r = RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    writeln!(t.out, " Indicate(E1 t={{5,0}}) unlinked -> {}", r).unwrap();
    t.es(1);
    t.s("i1");
    t.sm();
    t.new_e(2, 3, 7);
    let r = RtlIndicateTimerWheelEntryTimerStart(w, e[2]);
    writeln!(t.out, " Indicate(E2 t={{3,7}}) -> {}", r).unwrap();
    t.es(2);
    t.s("i2");
    t.sm();
    t.new_e(3, 20, 0);
    let r = RtlIndicateTimerWheelEntryTimerStart(w, e[3]);
    writeln!(t.out, " Indicate(E3 t={{20,0}}) -> {}", r).unwrap();
    t.es(3);
    t.s("i3");
    t.sm();
    t.new_e(4, 0, 0);
    let r = RtlInitializeTimerWheelEntry(w, e[4], 0x30, 1);
    writeln!(t.out, " InitEntry(E4, Due 0x30, Insert) -> {}", r).unwrap();
    t.es(4);
    t.s("ie4");
    t.new_e(5, 9, 0);
    w32(e[5], 0x10, 0x55);
    wp(e[5], 0, std::ptr::null_mut());
    let r = RtlInitializeTimerWheelEntry(w, e[5], 9, 0);
    writeln!(t.out, " InitEntry(E5, Due 9, no insert) -> {}", r).unwrap();
    t.es(5);
    t.new_e(6, 0, 0);
    let r = RtlInitializeTimerWheelEntry(w, e[6], 0, 1);
    writeln!(t.out, " InitEntry(E6, Due 0, Insert) -> {}", r).unwrap();
    t.es(6);
    t.s("ie6");
    t.sm();
    let n = t.nx();
    writeln!(t.out, " NextExpirationTick={}", n).unwrap();
    w32(e[1], 0x14, 2);
    let r = RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    writeln!(t.out, " Indicate(E1) again with t={{2,0}} (earlier) -> {}", r).unwrap();
    t.es(1);
    t.s("i1b");
    t.sm();
    writeln!(t.out, " Suspend with entries -> {}", RtlSuspendTimerWheel(w)).unwrap();
    let a = RtlUpdateCurrentTimerWheelTick(w, 4);
    let b = RtlUpdateCurrentTimerWheelTick(w, 4);
    let c = RtlUpdateCurrentTimerWheelTick(w, 2);
    writeln!(t.out, " Update(4)={} Update(4)={} Update(2)={}", a, b, c).unwrap();
    t.s("upd4");
    let n = t.nx();
    writeln!(t.out, " NextExpirationTick={}", n).unwrap();
    t.drain();
    let n = t.nx();
    writeln!(t.out, " NextExpirationTick={}", n).unwrap();
    t.sm();
    t.new_e(7, 6, 0);
    let r = RtlIndicateTimerWheelEntryTimerStart(w, e[7]);
    writeln!(t.out, " Indicate(E7 t={{6,0}}) while idle -> {}", r).unwrap();
    t.es(7);
    t.s("i7");
    t.new_e(0, 1, 0);
    let r = RtlIndicateTimerWheelEntryTimerStart(w, e[0]);
    writeln!(t.out, " Indicate(E0 t={{1,0}}) (in the past) -> {}", r).unwrap();
    t.es(0);
    t.s("i0");
    writeln!(t.out, " Update(25)={}", RtlUpdateCurrentTimerWheelTick(w, 25)).unwrap();
    t.drain();
    let n = t.nx();
    writeln!(t.out, " NextExpirationTick={}", n).unwrap();
    t.sm();
    for i in 0..8 {
        t.es(i);
    }

    t.out.push_str("== T6 enumeration\n");
    t.new_e(1, 30, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    t.new_e(2, 31, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[2]);
    t.new_e(3, 26, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[3]);
    let a = RtlInitializeTimerWheelEnumeration(w);
    let b = RtlInitializeTimerWheelEnumeration(w);
    writeln!(t.out, " InitEnum={} InitEnum again={}", a, b).unwrap();
    t.out.push_str(" enum:");
    let mut g = 0;
    loop {
        let x = RtlEnumerateNextTimerWheelEntry(w);
        if x.is_null() || g >= 20 {
            break;
        }
        g += 1;
        write!(t.out, " E{}(Due {})", t.eid(x), r32(x, 0x10)).unwrap();
    }
    t.out.push_str(" NULL\n");
    let id = t.eid(RtlEnumerateNextTimerWheelEntry(w));
    writeln!(t.out, " after NULL, next call -> {}", id).unwrap();
    RtlEndTimerWheelEnumeration(w);
    let selfl = (rp(w, 0x28) == w.add(0x28)) as i32;
    let again = RtlInitializeTimerWheelEnumeration(w);
    writeln!(t.out, " End; marker self={}; InitEnum={}", selfl, again).unwrap();
    RtlEndTimerWheelEnumeration(w);

    t.out.push_str("== T7 cleanup\n");
    t.s("before");
    t.sm();
    let n = t.nx();
    writeln!(t.out, " NextExpirationTick={}", n).unwrap();
    for i in 0..8 {
        let mut ch: u8 = 7;
        let r2 = RtlCleanupTimerWheelEntry(w, e[i], &mut ch);
        let n = t.nx();
        writeln!(t.out, " Cleanup(E{}) -> {} changed={}; nx={}", i, r2, ch, n).unwrap();
        t.es(i);
        t.s("c");
    }
    let a = RtlSuspendTimerWheel(w);
    let b = RtlIsTimerWheelSuspended(w);
    writeln!(t.out, " Suspend={} IsSuspended={}", a, b).unwrap();
    RtlCleanupTimerWheel(w);
    t.out.push_str(" CleanupTimerWheel done\n");

    t.out.push_str("== T8 wrap: Init(8,2,start=0xFFFFFFF0)\n");
    RtlInitializeTimerWheel(w, 8, 2, 0, 0xFFFFFFF0);
    t.new_e(1, 0x10, 0);
    let r = RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    writeln!(t.out, " Indicate(E1 t={{0x10}}) -> {}", r).unwrap();
    t.es(1);
    t.s("w");
    t.new_e(2, 0xFFFFFFF8, 0);
    let r = RtlIndicateTimerWheelEntryTimerStart(w, e[2]);
    writeln!(t.out, " Indicate(E2 t={{0xFFFFFFF8}}) -> {}", r).unwrap();
    t.s("w2");
    let n = t.nx();
    writeln!(t.out, " nx={}", n).unwrap();
    writeln!(t.out, " Update(0xFFFFFFFF)={}", RtlUpdateCurrentTimerWheelTick(w, 0xFFFFFFFF)).unwrap();
    t.drain();
    writeln!(t.out, " Update(0)={}", RtlUpdateCurrentTimerWheelTick(w, 0)).unwrap();
    t.s("u0");
    writeln!(t.out, " Update(0x10)={}", RtlUpdateCurrentTimerWheelTick(w, 0x10)).unwrap();
    t.drain();
    t.es(1);

    t.out.push_str("== T9 far future: Init(8,2,1), E1 t={1000}, Update(999) then Update(1000)\n");
    RtlInitializeTimerWheel(w, 8, 2, 0, 1);
    t.new_e(1, 1000, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    let n = t.nx();
    writeln!(t.out, " nx={}", n).unwrap();
    RtlUpdateCurrentTimerWheelTick(w, 999);
    t.drain();
    RtlUpdateCurrentTimerWheelTick(w, 1000);
    t.drain();
    t.out.push_str("== T10 cleanup changed flag\n");
    RtlInitializeTimerWheel(w, 8, 2, 0, 1);
    t.new_e(1, 10, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    t.new_e(2, 18, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[2]);
    let n = t.nx();
    writeln!(t.out, " a) E1 10 and E2 18 in slot2: nx={}", n).unwrap();
    t.sm();
    t.cancel(1, "a", true);
    RtlInitializeTimerWheel(w, 8, 2, 0, 1);
    t.new_e(1, 10, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    t.new_e(3, 12, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[3]);
    let n = t.nx();
    writeln!(t.out, " b) E1 10 (slot2), E3 12 (slot4): nx={}", n).unwrap();
    t.cancel(1, "b", true);
    RtlInitializeTimerWheel(w, 8, 2, 0, 1);
    t.new_e(1, 10, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    t.new_e(3, 12, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[3]);
    let n = t.nx();
    writeln!(t.out, " c) cancel the later one E3 12: nx={}", n).unwrap();
    t.cancel(3, "c", true);
    RtlInitializeTimerWheel(w, 8, 2, 0, 1);
    t.new_e(1, 10, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[1]);
    t.new_e(2, 18, 0);
    RtlIndicateTimerWheelEntryTimerStart(w, e[2]);
    RtlUpdateCurrentTimerWheelTick(w, 3);
    t.out.push_str(" d) same as a) but not idle (Update(3)):\n");
    t.cancel(1, "d", false);
    t.out.push_str("== T10e busy wheel (Base 1, Current 3): window bounds\n");
    let cs: [(usize, usize, u32, u32, &str); 3] = [
        (1, 2, 13, 21, "slot5 (outside)"),
        (3, 4, 9, 17, "slot1 (Base slot)"),
        (5, 6, 11, 19, "slot3 (Current slot)"),
    ];
    for (a, b, da, db, n) in cs {
        RtlInitializeTimerWheel(w, 8, 2, 0, 1);
        t.new_e(a, da, 0);
        RtlIndicateTimerWheelEntryTimerStart(w, e[a]);
        t.new_e(b, db, 0);
        RtlIndicateTimerWheelEntryTimerStart(w, e[b]);
        RtlUpdateCurrentTimerWheelTick(w, 3);
        let mut ch: u8 = 7;
        let r = RtlCleanupTimerWheelEntry(w, e[a], &mut ch);
        writeln!(t.out, " {}: Cleanup(E{} Due {}, E{} Due {} stays) -> {} changed={}", n, a, da, b, db, r, ch).unwrap();
        t.s("e");
        t.sm();
    }
    t.out.push_str("== END\n");
    t.out
}

#[test]
fn matches_the_recorded_run() {
    let got = unsafe { run() };
    let want = include_str!("win11-26100-twtest.txt");
    let (g, w): (Vec<&str>, Vec<&str>) = (got.lines().collect(), want.lines().collect());
    for i in 0..g.len().max(w.len()) {
        assert_eq!(g.get(i), w.get(i), "line {}", i + 1);
    }
}
