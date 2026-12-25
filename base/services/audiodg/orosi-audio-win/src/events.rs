// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Entries in the event log
// COPYRIGHT:   Copyright 2026 Leeway Open Software

use crate::ffi;
use crate::text::Text;
use core::fmt::{Arguments, Write};
use core::ptr::{null, null_mut};

/// Event type, with the numbers of ReportEventW.
#[derive(Clone, Copy)]
pub enum Kind {
    Error = 1,
    Information = 4,
}

/// Writes an entry into the application log. Waits for the event log, so no thread that others wait for may call it.
pub fn report(source: &str, kind: Kind, id: u32, what: Arguments) {
    let (source, mut text) = (Text::<32>::new(source), Text::<300>::new(""));
    if text.write_fmt(what).is_err() {
        return;
    }
    let (Ok(source), Ok(text)) = (source.pointer(), text.pointer()) else { return };
    // SAFETY: both texts end with zero and live until the end of the function; the handle is closed once.
    unsafe {
        let log = ffi::RegisterEventSourceW(null(), source);
        if !log.is_null() {
            ffi::ReportEventW(log, kind as u16, 0, id, null_mut(), 1, 0, &text, null());
            ffi::DeregisterEventSource(log);
        }
    }
}
