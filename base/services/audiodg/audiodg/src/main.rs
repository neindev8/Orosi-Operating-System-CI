// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! audiodg.exe: the audio engine of Orosi, the one process that mixes all shared sound.
//!
//! Independent Orosi implementation. AudioSrv starts it with `/run`, sends requests through the pipe that is the standard
//! input, and reads the answers from the standard output. When AudioSrv closes the pipe, the engine ends. Started in any
//! other way it does nothing.
//!
//! The engine runs with low integrity and may not write into the event log. The exit code says why it has ended, and
//! AudioSrv writes it into the log.
//!
//! `/test-panic` exists only in builds with the feature `testhooks` and proves that a panic ends the process.

#![cfg_attr(feature = "testhooks", allow(dead_code))]
#![windows_subsystem = "windows"]

mod control;
mod endpoint;

use orosi_audio_win::pipe::{Pipe, Standard};

/// Exit codes. A panic ends the process with the code of `abort` (R29).
#[derive(Clone, Copy)]
#[repr(i32)]
pub enum Exit {
    /// The audio service has closed its connection.
    Done = 0,
    /// Not started by the audio service.
    Refused = 1,
    NoPipe = 2,
    Reading = 3,
    /// The service sent a request that is not valid.
    BadRequest = 4,
    Answering = 5,
}

/// Exits while both pipes are open: the service ends the engine as soon as one closes, and the exit code would be lost.
fn run() -> ! {
    let (requests, answers) = (Pipe::standard(Standard::Input), Pipe::standard(Standard::Output));
    let exit = match (&requests, &answers) {
        (Ok(requests), Ok(answers)) => control::serve(requests, answers).err().unwrap_or(Exit::Done),
        _ => Exit::NoPipe,
    };
    std::process::exit(exit as i32)
}

fn main() {
    let first = std::env::args().nth(1);
    let exit = match first.as_deref() {
        Some("/run") => run(),
        #[cfg(feature = "testhooks")]
        Some("/test-panic") => panic!("deliberate test panic (testhooks build)"),
        _ => Exit::Refused,
    };
    std::process::exit(exit as i32);
}
