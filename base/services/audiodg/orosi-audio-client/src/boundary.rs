// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     The functions that mmdevapi calls
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! The names and parameters of reactos_render_engine.h, until mmdevapi itself is Rust. The table of functions for the
//! device is not used here, because the service opens the device.
#![allow(unsafe_code, non_snake_case)]

use crate::program::{Alone, Recorder, Stream};
use core::ffi::c_void;
use core::ptr::NonNull;
use orosi_audio_proto::format::{known_fields_only, MAX_BYTES};
use orosi_audio_proto::message::VOLUMES;
use orosi_audio_win::calls::{hand_out, take_back};
use orosi_audio_win::rpc::{allocate, free};

const S_FALSE: i32 = 1;
const E_POINTER: i32 = 0x8007_0057_u32 as i32; // E_INVALIDARG
const OUT_OF_MEMORY: i32 = 0x8007_000E_u32 as i32;
const INVALIDATED: i32 = 0x8889_0004_u32 as i32;

#[no_mangle]
pub extern "system" fn MIDL_user_allocate(bytes: usize) -> *mut c_void {
    allocate(bytes)
}

/// # Safety
/// Called by the generated file with memory from `MIDL_user_allocate`.
#[no_mangle]
pub unsafe extern "system" fn MIDL_user_free(p: *mut c_void) {
    // SAFETY: as promised by the caller.
    unsafe { free(p) }
}

fn code(r: Result<(), i32>) -> i32 {
    r.err().unwrap_or(0)
}

/// # Safety
/// `format` is a WAVEFORMATEXTENSIBLE, and there is a place for both results.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_create(index: u32, format: *const [u8; MAX_BYTES], frames: u32, _: *const c_void, client: *mut *mut Stream, capacity: *mut u32) -> i32 {
    if format.is_null() || client.is_null() || capacity.is_null() {
        return E_POINTER;
    }
    // SAFETY: as promised by the caller; bytes need no alignment.
    let format = known_fields_only(unsafe { format.read() });
    match Stream::open(index, &format, frames) {
        Ok((stream, frames)) => match hand_out(stream) {
            Some(p) => {
                // SAFETY: as promised by the caller.
                unsafe {
                    client.write(p.as_ptr());
                    capacity.write(frames);
                }
                0
            }
            None => OUT_OF_MEMORY,
        },
        Err(e) => e,
    }
}

/// # Safety
/// `client` came from `reactos_shared_render_create` and is not used any more.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_release(client: *mut Stream) {
    if let Some(p) = NonNull::new(client) {
        // SAFETY: as promised by the caller.
        unsafe { take_back(p) };
    }
}

/// # Safety
/// `client` came from `reactos_shared_render_create` and lives.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_start(client: *const Stream) -> i32 {
    // SAFETY: as promised by the caller.
    unsafe { client.as_ref() }.map_or(INVALIDATED, |s| code(s.start()))
}

/// # Safety
/// As for `reactos_shared_render_start`.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_stop(client: *const Stream) -> i32 {
    // SAFETY: as promised by the caller.
    unsafe { client.as_ref() }.map_or(INVALIDATED, |s| match s.stop() {
        Ok(ran) => if ran { 0 } else { S_FALSE },
        Err(e) => e,
    })
}

/// # Safety
/// As for `reactos_shared_render_start`.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_reset(client: *const Stream) -> i32 {
    // SAFETY: as promised by the caller.
    unsafe { client.as_ref() }.map_or(INVALIDATED, |s| code(s.reset()))
}

/// # Safety
/// As for `reactos_shared_render_start`, and `volumes` has `channels` factors from 0 to 1.
#[no_mangle]
pub unsafe extern "C" fn orosi_audio_set_volumes(client: *const Stream, volumes: *const f32, channels: u32) -> i32 {
    // SAFETY: as promised by the caller.
    let Some(s) = (unsafe { client.as_ref() }) else { return E_POINTER };
    if volumes.is_null() || channels as usize > VOLUMES {
        return E_POINTER;
    }
    let mut all = [1.0; VOLUMES];
    // SAFETY: as promised by the caller, and nobody writes there during the call.
    all.iter_mut().zip(unsafe { core::slice::from_raw_parts(volumes, channels as usize) }).for_each(|(to, from)| *to = *from);
    code(s.set_volumes(&all))
}

/// # Safety
/// As for `reactos_shared_render_start`, and `data` has that many frames of the stream's format.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_write(client: *const Stream, data: *const u8, frames: u32) -> i32 {
    // SAFETY: as promised by the caller.
    let Some(s) = (unsafe { client.as_ref() }) else { return E_POINTER };
    let Some(bytes) = (frames as usize).checked_mul(s.frame_bytes()) else { return E_POINTER };
    if bytes == 0 {
        return code(s.write(&[]));
    }
    if data.is_null() || isize::try_from(bytes).is_err() {
        return E_POINTER;
    }
    // SAFETY: as promised by the caller, and nobody writes there during the call.
    code(s.write(unsafe { core::slice::from_raw_parts(data, bytes) }))
}

/// # Safety
/// As for `reactos_shared_render_start`, and there is a place for the result.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_get_padding(client: *const Stream, padding: *mut u32) -> i32 {
    // SAFETY: as promised by the caller.
    match (unsafe { client.as_ref() }, NonNull::new(padding)) {
        (Some(s), Some(to)) => code(s.padding().map(|n| {
            // SAFETY: as promised by the caller.
            unsafe { to.as_ptr().write(n) }
        })),
        _ => E_POINTER,
    }
}

/// # Safety
/// As for `reactos_shared_render_start`. There is a place for `position`, and one for `time` unless it is null.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_get_position(client: *const Stream, position: *mut u64, time: *mut u64) -> i32 {
    // SAFETY: as promised by the caller.
    match (unsafe { client.as_ref() }, NonNull::new(position)) {
        (Some(s), Some(to)) => code(s.position().map(|(frames, at)| {
            // SAFETY: as promised by the caller.
            unsafe {
                to.as_ptr().write(frames);
                if !time.is_null() {
                    time.write(at);
                }
            }
        })),
        _ => E_POINTER,
    }
}

/// # Safety
/// As for `reactos_shared_render_start`. The event lives as long as the stream.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_get_event(client: *const Stream) -> *mut c_void {
    // SAFETY: as promised by the caller.
    unsafe { client.as_ref() }.map_or(core::ptr::null_mut(), |s| s.event().pointer())
}

/// # Safety
/// There is a place for the result.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_open_exclusive(index: u32, _: *const c_void, _: *const c_void, exclusive: *mut *mut Alone) -> i32 {
    if exclusive.is_null() {
        return E_POINTER;
    }
    match Alone::take(index) {
        Ok(a) => match hand_out(a) {
            Some(p) => {
                // SAFETY: as promised by the caller.
                unsafe { exclusive.write(p.as_ptr()) };
                0
            }
            None => OUT_OF_MEMORY,
        },
        Err(e) => e,
    }
}

/// # Safety
/// `exclusive` came from `reactos_shared_render_open_exclusive` and is not used any more.
#[no_mangle]
pub unsafe extern "C" fn reactos_shared_render_close_exclusive(exclusive: *mut Alone) {
    if let Some(p) = NonNull::new(exclusive) {
        // SAFETY: as promised by the caller.
        unsafe { take_back(p) };
    }
}

/// `reactos_shared_capture_read_result` in reactos_capture_engine.h.
#[repr(C)]
pub struct ReadResult {
    lost: u64,
    discontinuity: i32,
    invalidated: i32,
    look: i32,
}

/// # Safety
/// `format` is a WAVEFORMATEXTENSIBLE, and there is a place for the result.
#[no_mangle]
pub unsafe extern "C" fn orosi_audio_record_create(index: u32, format: *const [u8; MAX_BYTES], frames: u32, client: *mut *mut Recorder) -> i32 {
    if format.is_null() || client.is_null() {
        return E_POINTER;
    }
    // SAFETY: as promised by the caller; bytes need no alignment.
    let format = known_fields_only(unsafe { format.read() });
    match Recorder::open(index, &format, frames) {
        Ok(r) => match hand_out(r) {
            Some(p) => {
                // SAFETY: as promised by the caller.
                unsafe { client.write(p.as_ptr()) };
                0
            }
            None => OUT_OF_MEMORY,
        },
        Err(e) => e,
    }
}

/// # Safety
/// `client` came from `orosi_audio_record_create` and is not used any more.
#[no_mangle]
pub unsafe extern "C" fn orosi_audio_record_release(client: *mut Recorder) {
    if let Some(p) = NonNull::new(client) {
        // SAFETY: as promised by the caller.
        unsafe { take_back(p) };
    }
}

/// # Safety
/// `client` came from `orosi_audio_record_create` and lives.
#[no_mangle]
pub unsafe extern "C" fn orosi_audio_record_start(client: *const Recorder) -> i32 {
    // SAFETY: as promised by the caller.
    unsafe { client.as_ref() }.map_or(INVALIDATED, |r| code(r.start()))
}

/// # Safety
/// As for `orosi_audio_record_start`.
#[no_mangle]
pub unsafe extern "C" fn orosi_audio_record_stop(client: *const Recorder) {
    // SAFETY: as promised by the caller.
    if let Some(r) = unsafe { client.as_ref() } {
        // one that does not run is stopped
        let _ = r.stop();
    }
}

/// # Safety
/// As for `orosi_audio_record_start`.
#[no_mangle]
pub unsafe extern "C" fn orosi_audio_record_look(client: *const Recorder) {
    // SAFETY: as promised by the caller.
    if let Some(r) = unsafe { client.as_ref() } {
        r.look();
    }
}

/// # Safety
/// As for `orosi_audio_record_start`.
#[no_mangle]
pub unsafe extern "C" fn orosi_audio_record_is_over(client: *const Recorder) -> i32 {
    // SAFETY: as promised by the caller.
    unsafe { client.as_ref() }.map_or(1, |r| i32::from(r.is_over()))
}

/// Returns the number of frames.
///
/// # Safety
/// As for `orosi_audio_record_start`. `data` has room for that many frames, and there is a place for the result.
#[no_mangle]
pub unsafe extern "C" fn orosi_audio_record_read(client: *const Recorder, data: *mut u8, frames: u32, result: *mut ReadResult) -> u32 {
    let over = ReadResult { lost: 0, discontinuity: 0, invalidated: 1, look: 0 };
    // SAFETY: as promised by the caller.
    let (Some(r), Some(to)) = (unsafe { client.as_ref() }, NonNull::new(result)) else { return 0 };
    let bytes = (frames as usize).checked_mul(r.frame_bytes()).filter(|b| *b > 0 && isize::try_from(*b).is_ok() && !data.is_null());
    let got = bytes.map(|n| {
        // SAFETY: as promised by the caller, and nobody else uses it during the call.
        r.read(unsafe { core::slice::from_raw_parts_mut(data, n) })
    });
    let (n, out) = got.map_or((0, over), |g| (g.frames, ReadResult { lost: g.lost, discontinuity: i32::from(g.lost > 0), invalidated: i32::from(g.over), look: i32::from(g.quiet) }));
    // SAFETY: as promised by the caller.
    unsafe { to.as_ptr().write(out) };
    n
}
