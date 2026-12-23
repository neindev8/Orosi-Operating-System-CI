// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! audiodg.exe — Audio Renaissance Phase I, Stage B bring-up skeleton.
//!
//! Independent Orosi implementation (brief section 10). Windows 11 facts used
//! here: audiodg.exe is a separate process normally started by the audio
//! service, not by a user (documented); hand-starting the real binary is not
//! a user workflow (inferred). No audio logic lives here; the binary proves
//! the Rust user-mode build, packaging, launch and controlled-failure path.
//!
//! Lifecycle contract for this stage:
//!   `/run`          — service-launched mode (AudioSrv in Stage C). Logs start
//!                     and runs until the inherited pipe AudioSrv passed as
//!                     stdin closes, which is the stop signal; logs stop and
//!                     exits 0. Without a pipe it runs until killed (service
//!                     shape; Stage C replaces this with the control channel).
//!   `/test-panic`   — test-only build hook (feature `testhooks`): deliberate
//!                     panic to prove `panic = "abort"` ends the process
//!                     (reviewer checklist). Never compiled into the shipped
//!                     configuration.
//!   anything else   — refused: logs an error and exits non-zero, doing nothing
//!                     else (SECURITY-REVIEW.md, Stage B checklist 3).
//!
//! Panics: `panic = "abort"` in Cargo.toml (R29). The panic hook writes the
//! panic message to the event log first, so a crash leaves a record instead
//! of a silent abort. The abort itself ends the process at once.

#![cfg_attr(feature = "testhooks", allow(dead_code))]
#![windows_subsystem = "windows"]

use std::ffi::OsStr;
use std::iter::once;
use std::os::windows::ffi::OsStrExt;
use std::ptr;

const EVENT_SOURCE_NAME: &str = "audiodg";
const EVENT_ID_STARTED: u32 = 1;
const EVENT_ID_STOPPED: u32 = 2;
const EVENT_ID_REFUSED: u32 = 3;
const EVENT_ID_PANIC: u32 = 4;

const EXIT_OK: i32 = 0;
const EXIT_REFUSED: i32 = 1;

#[link(name = "kernel32")]
extern "system" {
    fn GetStdHandle(nStdHandle: u32) -> *mut core::ffi::c_void;
    fn GetFileType(hFile: *mut core::ffi::c_void) -> u32;
    fn ReadFile(
        hFile: *mut core::ffi::c_void,
        lpBuffer: *mut u8,
        nNumberOfBytesToRead: u32,
        lpNumberOfBytesRead: *mut u32,
        lpOverlapped: *mut core::ffi::c_void,
    ) -> i32;
}

const STD_INPUT_HANDLE: u32 = 0xffff_fff6;
const FILE_TYPE_PIPE: u32 = 3;

#[link(name = "advapi32")]
extern "system" {
    fn RegisterEventSourceW(lpUNCServerName: *const u16, lpSourceName: *const u16) -> *mut core::ffi::c_void;
    fn DeregisterEventSource(hEventLog: *mut core::ffi::c_void) -> i32;
    fn ReportEventW(
        hEventLog: *mut core::ffi::c_void,
        wType: u16,
        wCategory: u16,
        dwEventID: u32,
        lpUserSid: *const core::ffi::c_void,
        wNumStrings: u16,
        dwDataSize: u32,
        lpStrings: *const *const u16,
        lpRawData: *const core::ffi::c_void,
    ) -> i32;
}

fn wide(s: &str) -> Vec<u16> {
    OsStr::new(s).encode_wide().chain(once(0)).collect()
}

fn report(event_id: u32, text: &str) {
    // SAFETY: `source` and `strings` are NUL-terminated wide strings that
    // outlive the call; ReportEventW copies its inputs, so borrowing stack
    // memory is sound. The handle returned by RegisterEventSourceW is valid
    // from the null check until DeregisterEventSource releases it.
    let source = wide(EVENT_SOURCE_NAME);
    let message = wide(text);
    unsafe {
        let h = RegisterEventSourceW(ptr::null(), source.as_ptr());
        if h.is_null() {
            return;
        }
        let strings: [*const u16; 1] = [message.as_ptr()];
        ReportEventW(
            h,
            1, // EVENTLOG_ERROR_TYPE: every Stage B entry is an error-class record
            0,
            event_id,
            ptr::null(),
            1,
            0,
            strings.as_ptr(),
            ptr::null(),
        );
        DeregisterEventSource(h);
    }
}

fn install_panic_hook() {
    std::panic::set_hook(Box::new(|info| {
        let msg = format!("audiodg panic (aborting): {info}");
        report(EVENT_ID_PANIC, &msg);
    }));
}

fn pipe_close_notifier() -> Option<std::sync::mpsc::Receiver<()>> {
    // SAFETY: the stdin handle is owned by the process and outlives the
    // watcher thread; the one-byte buffer lives in the thread stack frame for
    // the whole ReadFile call. Blocking ReadFile on a pipe returns success
    // with 0 bytes read once every writer handle is closed, which is the
    // signal AudioSrv uses to stop the engine.
    let handle = unsafe { GetStdHandle(STD_INPUT_HANDLE) };
    if handle.is_null() || handle == usize::MAX as *mut core::ffi::c_void {
        return None;
    }
    if unsafe { GetFileType(handle) } != FILE_TYPE_PIPE {
        return None;
    }
    let (tx, rx) = std::sync::mpsc::channel();
    let handle_as_usize = handle as usize;
    std::thread::spawn(move || {
        let mut byte: u8 = 0;
        let mut read: u32 = 0;
        unsafe {
            ReadFile(handle_as_usize as *mut core::ffi::c_void, &mut byte, 1, &mut read, ptr::null_mut());
        }
        let _ = tx.send(());
    });
    Some(rx)
}

fn run() -> i32 {
    report(EVENT_ID_STARTED, "audiodg skeleton started (run mode)");
    match pipe_close_notifier() {
        // AudioSrv stops the engine by closing the pipe it passed as stdin.
        Some(rx) => {
            let _ = rx.recv();
        }
        // No pipe: service shape, run until killed. The Stage C control
        // channel replaces this wait.
        None => loop {
            std::thread::park();
        },
    }
    report(EVENT_ID_STOPPED, "audiodg skeleton stopped cleanly");
    EXIT_OK
}

fn main() {
    install_panic_hook();

    let mut args = std::env::args().skip(1);
    let first = args.next();

    match first.as_deref() {
        Some("/run") => std::process::exit(run()),
        #[cfg(feature = "testhooks")]
        Some("/test-panic") => panic!("deliberate test panic (testhooks build)"),
        _ => {
            report(
                EVENT_ID_REFUSED,
                "audiodg refused: not launched by AudioSrv (hand start does nothing)",
            );
            std::process::exit(EXIT_REFUSED);
        }
    }
}
