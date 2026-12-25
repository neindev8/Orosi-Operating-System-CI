// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Test: starts the engine as the service does. Has to run as LocalSystem; writes to the file in its argument
// COPYRIGHT:   Copyright 2026 Leeway Open Software

#[cfg(any(not(windows), build_machine))]
fn main() {}

#[cfg(all(windows, not(build_machine)))]
fn main() {
    use orosi_audio_proto::message::{Answer, Command, MESSAGE_BYTES};
    use orosi_audiosrv::engine::{Engine, Fault};
    use std::fmt::Write;
    use std::num::NonZeroU64;
    use std::time::Instant;

    let path = std::env::args().nth(1).unwrap_or_else(|| "C:\\service_test.txt".into());
    let mut out = String::new();
    let id = |n| NonZeroU64::new(n).unwrap();
    let t = Instant::now();
    match Engine::start() {
        Err(e) => writeln!(out, "FAIL start: error {}", e.0).unwrap(),
        Ok(mut e) => {
            writeln!(out, "ok   started in {} ms", t.elapsed().as_millis()).unwrap();
            let t = Instant::now();
            let a = e.ask(Command::Start(id(7)));
            writeln!(out, "{} first request: {a:?} after {} ms", if a == Ok(Answer::UnknownStream) { "ok  " } else { "FAIL" }, t.elapsed().as_millis()).unwrap();
            let t = Instant::now();
            let good = (0..1000).filter(|_| e.ask(Command::Stop(id(7))) == Ok(Answer::UnknownStream)).count();
            writeln!(out, "{} 1000 requests: {good} answered in {} ms", if good == 1000 { "ok  " } else { "FAIL" }, t.elapsed().as_millis()).unwrap();
            match std::process::Command::new("englook.exe").arg("token").output() {
                Ok(o) => out.push_str(&String::from_utf8_lossy(&o.stdout)),
                Err(e) => writeln!(out, "token: {e}").unwrap(),
            }
            // the look from outside needs a moment
            std::fs::write(&path, &out).ok();
            std::fs::write(format!("{path}.go"), "").ok();
            std::thread::sleep(std::time::Duration::from_secs(12));
            let a = e.ask(Command::Stop(id(7)));
            writeln!(out, "{} still there: {a:?}", if a == Ok(Answer::UnknownStream) { "ok  " } else { "FAIL" }).unwrap();
            e.child().end();
            let ended = e.child().has_ended(3000);
            let t = Instant::now();
            let a = e.ask(Command::Stop(id(7)));
            writeln!(out, "{} ended: {ended}, request after that: {a:?} after {} ms", if ended && a == Err(Fault::Ended) { "ok  " } else { "FAIL" }, t.elapsed().as_millis()).unwrap();
        }
    }
    let t = Instant::now();
    for i in 0..20 {
        match Engine::start() {
            Ok(mut e) => {
                let a = e.ask(Command::Stop(id(7)));
                if a != Ok(Answer::UnknownStream) {
                    writeln!(out, "FAIL round {i}: {a:?}").unwrap();
                }
            }
            Err(e) => writeln!(out, "FAIL round {i}: error {}", e.0).unwrap(),
        }
    }
    writeln!(out, "ok   20 starts more in {} ms", t.elapsed().as_millis()).unwrap();
    // a request that is not valid: the engine ends by itself, and the exit code has to be seen although it is told to end at once
    let codes: Vec<_> = (0..20)
        .map(|_| {
            let e = Engine::start().ok()?;
            let mut left = 30;
            let _ = e.child().send(&[0xFF; MESSAGE_BYTES], 100, &mut left);
            let _ = e.child().receive(&mut [0; MESSAGE_BYTES], 100, &mut left);
            e.child().end();
            e.child().has_ended(1000);
            e.child().own_exit()
        })
        .collect();
    writeln!(out, "{} exit codes after a bad request: {codes:?}", if codes.iter().all(|c| *c == Some(4)) { "ok  " } else { "FAIL" }).unwrap();
    // a program that looks at its own surroundings and says what it sees, in pieces of 96 bytes
    match orosi_audio_win::child::Child::start("englook.exe", " in") {
        Err(e) => writeln!(out, "FAIL look: error {}", e.0).unwrap(),
        Ok(c) => {
            let mut b = [0u8; 96];
            let mut left = 100;
            while let Ok(true) = c.receive(&mut b, 100, &mut left) {
                out.push_str(String::from_utf8_lossy(&b).trim_end_matches(['\0', ' ']));
            }
            writeln!(out, "\nlook ended: {}", c.has_ended(3000)).unwrap();
        }
    }
    let t = Instant::now();
    match orosi_audio_win::child::Child::start("englook.exe", " sleep") {
        Err(e) => writeln!(out, "FAIL sleeper: error {}", e.0).unwrap(),
        Ok(c) => {
            let mut left = 5;
            let r = c.receive(&mut [0; 96], 100, &mut left);
            writeln!(out, "{} no answer: {r:?} after {} ms", if r == Ok(false) { "ok  " } else { "FAIL" }, t.elapsed().as_millis()).unwrap();
        }
    }
    std::fs::write(&path, &out).ok();
    std::fs::write(format!("{path}.end"), "").ok();
}
