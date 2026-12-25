// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Starting the engine from the service
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! The engine runs as LocalService with low integrity and without privileges, in a job that ends it together with the
//! service and lets it start nothing. It inherits its two pipe ends and nothing else.

use crate::ffi::{self, Raw};
use crate::handle::{Event, Handle, SystemError};
use crate::text::{Descriptor, Text};
use core::ffi::c_void;
use core::num::NonZeroU32;
use core::ptr::{null, null_mut};

/// What the engine may do with a handle that it is given.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Rights {
    ReadSection,
    WriteSection,
    SetEvent,
}

/// Everything here belongs to SYSTEM alone; administrators may see that the process exists and ends.
pub(crate) const ONLY_SYSTEM: &str = "O:SYG:SYD:P(A;;GA;;;SY)";
const PROCESS_ACCESS: &str = "O:SYG:SYD:P(A;;GA;;;SY)(A;;0x101000;;;BA)";
/// For objects that the engine makes: SYSTEM, and the engine as their owner may read the access list.
const DEFAULT_ACCESS: &str = "D:P(A;;GA;;;SY)(A;;RC;;;OW)";
const LOW_LABEL: &str = "S:(ML;;NW;;;LW)";

/// The exit code of a process that `end` has ended.
const ENDED: u32 = 0x4F41_5544;

const ERROR_IO_PENDING: u32 = 997;
const ERROR_INVALID_DATA: u32 = 13;

pub struct Child {
    process: Handle,
    /// Closing it ends the process.
    _job: Handle,
    requests: Handle,
    answers: Handle,
    done: Event,
}

impl Child {
    /// Starts a program of the system directory.
    pub fn start(program: &str, arguments: &str) -> Result<Self, SystemError> {
        // SAFETY: a buffer with its length.
        let directory = Text::<260>::fill(|p, n| unsafe { ffi::GetSystemDirectoryW(p, n) })?;
        let mut path = Text::<300>::new("");
        directory.units().iter().for_each(|u| path.push(*u));
        path.add("\\");
        path.add(program);
        let mut line = Text::<400>::new("\"");
        path.units().iter().for_each(|u| line.push(*u));
        line.add("\"");
        line.add(arguments);

        let token = token()?;
        let job = job()?;
        let (requests, input) = pipe(true)?;
        let (answers, output) = pipe(false)?;
        let access = Descriptor::new(PROCESS_ACCESS)?;
        let security = access.attributes(false);
        let environment = environment();
        let done = Event::new()?;
        let inherited = [input.raw(), output.raw()];
        let list = AttributeList::new(&inherited)?;
        let startup = ffi::StartupInfoEx {
            info: ffi::StartupInfo {
                bytes: size_of::<ffi::StartupInfoEx>() as u32,
                flags: ffi::STARTF_USESTDHANDLES,
                input: input.raw(),
                output: output.raw(),
                ..ffi::StartupInfo::EMPTY
            },
            attributes: list.pointer(),
        };
        let mut made = ffi::ProcessInformation { process: null_mut(), thread: null_mut(), process_id: 0, thread_id: 0 };
        let flags = ffi::CREATE_SUSPENDED | ffi::CREATE_UNICODE_ENVIRONMENT | ffi::EXTENDED_STARTUPINFO_PRESENT | ffi::CREATE_NO_WINDOW;
        // SAFETY: every pointer is valid during the call, strings and environment end with zero, the command line is writable.
        let ok = unsafe {
            ffi::CreateProcessAsUserW(token.raw(), path.pointer()?, line.pointer_mut()?, &security, &security, 1, flags,
                environment.pointer()?.cast(), directory.pointer()?, &startup, &mut made)
        };
        if ok == 0 {
            return Err(SystemError::last());
        }
        let (process, thread) = (Handle::new(made.process)?, Handle::new(made.thread)?);
        let child = Self { process, _job: job, requests, answers, done };
        // SAFETY: open handles. The process has not run yet, so it is in the job before its first instruction.
        let started = unsafe { ffi::AssignProcessToJobObject(child._job.raw(), child.process.raw()) != 0 && ffi::ResumeThread(thread.raw()) != u32::MAX };
        if !started {
            let e = SystemError::last();
            child.end();
            return Err(e);
        }
        Ok(child)
    }

    /// Ends the process at once.
    pub fn end(&self) {
        // SAFETY: open handle. It fails only if the process has ended already.
        unsafe { ffi::TerminateProcess(self.process.raw(), ENDED) };
    }

    /// The exit code, if the process has ended by itself.
    pub fn own_exit(&self) -> Option<u32> {
        let mut code = 0;
        // SAFETY: open handle, and `code` lives here.
        let known = self.has_ended(0) && unsafe { ffi::GetExitCodeProcess(self.process.raw(), &mut code) } != 0;
        (known && code != ENDED).then_some(code)
    }

    pub fn process(&self) -> &Handle {
        &self.process
    }

    /// `true` if the process has ended. Waits at most `ms` milliseconds.
    pub fn has_ended(&self, ms: u32) -> bool {
        // SAFETY: one open handle.
        unsafe { ffi::WaitForMultipleObjects(1, &self.process.raw(), 0, ms) == ffi::WAIT_OBJECT_0 }
    }

    /// Makes a handle inside the process. The process has to close it.
    pub fn give(&self, h: &Handle, rights: Rights) -> Result<NonZeroU32, SystemError> {
        let access = match rights {
            Rights::ReadSection => ffi::FILE_MAP_READ,
            Rights::WriteSection => ffi::FILE_MAP_READ | ffi::FILE_MAP_WRITE,
            Rights::SetEvent => ffi::EVENT_MODIFY_STATE,
        };
        let mut there = null_mut();
        // SAFETY: open handles, and `there` lives here.
        if unsafe { ffi::DuplicateHandle(ffi::GetCurrentProcess(), h.raw(), self.process.raw(), &mut there, access, 0, 0) } == 0 {
            return Err(SystemError::last());
        }
        NonZeroU32::new(there as usize as u32).ok_or(SystemError(ERROR_INVALID_DATA))
    }

    /// `Ok(false)` if the time is over: `slices` pieces of `ms` milliseconds, of which the used ones are taken away.
    pub fn send(&self, message: &[u8], ms: u32, slices: &mut u32) -> Result<bool, SystemError> {
        self.transfer(&self.requests, ms, slices, message.len(), |h, o| {
            // SAFETY: `transfer` does not return before the operation has ended, so `message` outlives it.
            unsafe { ffi::WriteFile(h, message.as_ptr(), message.len() as u32, null_mut(), o) }
        })
    }

    pub fn receive(&self, message: &mut [u8], ms: u32, slices: &mut u32) -> Result<bool, SystemError> {
        let (to, bytes) = (message.as_mut_ptr(), message.len());
        self.transfer(&self.answers, ms, slices, bytes, |h, o| {
            // SAFETY: as above, and nobody else uses `message` meanwhile.
            unsafe { ffi::ReadFile(h, to, bytes as u32, null_mut(), o) }
        })
    }

    /// The pipes carry whole messages, so a shorter transfer is an error.
    fn transfer(&self, pipe: &Handle, ms: u32, slices: &mut u32, bytes: usize, begin: impl FnOnce(Raw, *mut c_void) -> i32) -> Result<bool, SystemError> {
        let mut o = ffi::Overlapped { internal: 0, internal_high: 0, offset: 0, offset_high: 0, event: self.done.handle().raw() };
        let o: *mut ffi::Overlapped = &mut o;
        if begin(pipe.raw(), o.cast()) == 0 {
            let e = SystemError::last();
            if e.0 != ERROR_IO_PENDING {
                return Err(e);
            }
        }
        let mut late = true;
        while *slices > 0 {
            // SAFETY: two open handles.
            match unsafe { ffi::WaitForMultipleObjects(2, [self.done.handle().raw(), self.process.raw()].as_ptr(), 0, ms) } {
                ffi::WAIT_TIMEOUT => *slices = slices.saturating_sub(1),
                _ => {
                    late = false;
                    break;
                }
            }
        }
        let mut n = 0;
        // SAFETY: the operation is stopped if it still runs, and the second call waits until the system is done with the buffers.
        let ok = unsafe {
            ffi::CancelIoEx(pipe.raw(), o.cast());
            ffi::GetOverlappedResult(pipe.raw(), o.cast(), &mut n, 1) != 0
        };
        match (ok, late) {
            (true, _) if n as usize == bytes => Ok(true),
            (true, _) => Err(SystemError(ERROR_INVALID_DATA)),
            (false, true) => Ok(false),
            (false, false) => Err(SystemError::last()),
        }
    }
}

/// LocalService with low integrity, no privilege but passing through directories, and a default access list for new objects.
fn token() -> Result<Handle, SystemError> {
    let (user, domain) = (Text::<16>::new("LocalService"), Text::<16>::new("NT AUTHORITY"));
    let (mut full, mut token) = (null_mut(), null_mut());
    // SAFETY: strings that end with zero, and places for the results.
    if unsafe { ffi::LogonUserW(user.pointer()?, domain.pointer()?, null(), ffi::LOGON32_LOGON_SERVICE, 0, &mut full) } == 0 {
        return Err(SystemError::last());
    }
    let full = Handle::new(full)?;
    // SAFETY: open handle; the empty lists have no pointers.
    if unsafe { ffi::CreateRestrictedToken(full.raw(), ffi::DISABLE_MAX_PRIVILEGE, 0, null(), 0, null(), 0, null(), &mut token) } == 0 {
        return Err(SystemError::last());
    }
    let token = Handle::new(token)?;

    let label = Descriptor::new(LOW_LABEL)?;
    let (mut present, mut defaulted, mut list) = (0, 0, null_mut());
    let mut ace = null_mut();
    // SAFETY: the descriptor is valid and lives until the end of the function; the label ACE has its SID at offset 8.
    unsafe {
        if ffi::GetSecurityDescriptorSacl(label.raw(), &mut present, &mut list, &mut defaulted) == 0 || present == 0 || ffi::GetAce(list, 0, &mut ace) == 0 {
            return Err(SystemError::last());
        }
        let sid = ace.cast::<u8>().add(8).cast();
        let value = ffi::SidAndAttributes { sid, attributes: ffi::SE_GROUP_INTEGRITY };
        let bytes = size_of::<ffi::SidAndAttributes>() as u32;
        if ffi::SetTokenInformation(token.raw(), ffi::TOKEN_INTEGRITY_LEVEL, (&raw const value).cast(), bytes) == 0 {
            return Err(SystemError::last());
        }
    }
    let access = Descriptor::new(DEFAULT_ACCESS)?;
    // SAFETY: as above; the token copies the list.
    unsafe {
        if ffi::GetSecurityDescriptorDacl(access.raw(), &mut present, &mut list, &mut defaulted) == 0
            || ffi::SetTokenInformation(token.raw(), ffi::TOKEN_DEFAULT_DACL, (&raw const list).cast(), size_of::<Raw>() as u32) == 0
        {
            return Err(SystemError::last());
        }
    }
    Ok(token)
}

/// One process, no window on errors, and it ends when the last handle of the job is closed.
fn job() -> Result<Handle, SystemError> {
    let access = Descriptor::new(ONLY_SYSTEM)?;
    let security = access.attributes(false);
    // SAFETY: the attributes are valid during the call, and there is no name.
    let job = Handle::new(unsafe { ffi::CreateJobObjectW(&security, null()) })?;
    let limits = ffi::ExtendedLimits {
        flags: ffi::JOB_ACTIVE_PROCESS | ffi::JOB_DIE_ON_UNHANDLED_EXCEPTION | ffi::JOB_KILL_ON_CLOSE,
        active_processes: 1,
        ..ffi::ExtendedLimits::EMPTY
    };
    // SAFETY: open handle and a structure of the right size.
    if unsafe { ffi::SetInformationJobObject(job.raw(), ffi::JOB_EXTENDED_LIMITS, (&raw const limits).cast(), size_of::<ffi::ExtendedLimits>() as u32) } == 0 {
        return Err(SystemError::last());
    }
    Ok(job)
}

/// Our end, which does not block, and the end for the engine, which it inherits. Both are connected before it starts.
fn pipe(to_child: bool) -> Result<(Handle, Handle), SystemError> {
    let mut random = [0u8; 16];
    // SAFETY: writes the buffer.
    if unsafe { ffi::SystemFunction036(random.as_mut_ptr(), random.len() as u32) } == 0 {
        return Err(SystemError(ERROR_INVALID_DATA));
    }
    let mut name = Text::<64>::new("\\\\.\\pipe\\OrosiAudio-");
    for b in random {
        for d in [b >> 4, b & 15] {
            name.push(char::from_digit(u32::from(d), 16).map_or(0, |c| c as u16));
        }
    }
    let access = Descriptor::new(ONLY_SYSTEM)?;
    let (mode, other) = if to_child { (ffi::PIPE_ACCESS_OUTBOUND, ffi::GENERIC_READ) } else { (ffi::PIPE_ACCESS_INBOUND, ffi::GENERIC_WRITE) };
    let mode = mode | ffi::FILE_FLAG_OVERLAPPED | ffi::FILE_FLAG_FIRST_PIPE_INSTANCE;
    // SAFETY: a name that ends with zero, attributes that are valid during the call.
    let ours = Handle::new(unsafe { ffi::CreateNamedPipeW(name.pointer()?, mode, ffi::PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, &access.attributes(false)) })?;
    // SAFETY: as above.
    let theirs = Handle::new(unsafe { ffi::CreateFileW(name.pointer()?, other, 0, &access.attributes(true), ffi::OPEN_EXISTING, 0, null_mut()) })?;
    Ok((ours, theirs))
}

/// Only what every program expects, not the variables of the service.
fn environment() -> Text<300> {
    let mut all = Text::new("");
    let name = Text::<16>::new("SystemRoot");
    // SAFETY: a name that ends with zero, and a buffer with its length.
    let value = name.pointer().and_then(|name| Text::<260>::fill(|p, n| unsafe { ffi::GetEnvironmentVariableW(name, p, n) }));
    if let Ok(v) = value {
        all.add("SystemRoot=");
        v.units().iter().for_each(|u| all.push(*u));
        all.push(0);
    }
    all.push(0);
    all
}

/// The list of handles that a new process inherits.
struct AttributeList<'a> {
    memory: [usize; 32],
    made: bool,
    _handles: &'a [Raw],
}

impl<'a> AttributeList<'a> {
    fn new(handles: &'a [Raw]) -> Result<Self, SystemError> {
        let mut list = Self { memory: [0; 32], made: false, _handles: handles };
        let mut bytes = size_of_val(&list.memory);
        let p = list.memory.as_mut_ptr().cast();
        // SAFETY: the memory comes with its size.
        if unsafe { ffi::InitializeProcThreadAttributeList(p, 1, 0, &mut bytes) } == 0 {
            return Err(SystemError::last());
        }
        list.made = true;
        // SAFETY: `handles` lives as long as the list, and the list may move, because it only points to the handles.
        if unsafe { ffi::UpdateProcThreadAttribute(p, 0, ffi::ATTRIBUTE_HANDLE_LIST, handles.as_ptr().cast(), size_of_val(handles), null_mut(), null()) } == 0 {
            return Err(SystemError::last());
        }
        Ok(list)
    }

    fn pointer(&self) -> *const c_void {
        self.memory.as_ptr().cast()
    }
}

impl Drop for AttributeList<'_> {
    fn drop(&mut self) {
        if self.made {
            // SAFETY: the list was initialised.
            unsafe { ffi::DeleteProcThreadAttributeList(self.memory.as_mut_ptr().cast()) };
        }
    }
}
