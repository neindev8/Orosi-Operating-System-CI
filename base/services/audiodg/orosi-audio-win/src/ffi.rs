// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Declarations of the system functions that are used
// COPYRIGHT:   Copyright 2026 Leeway Open Software

use core::ffi::c_void;
use core::ptr::null_mut;

pub type Raw = *mut c_void;

pub const FILE_MAP_WRITE: u32 = 2;
pub const FILE_MAP_READ: u32 = 4;
pub const WAIT_OBJECT_0: u32 = 0;
pub const WAIT_TIMEOUT: u32 = 258;
pub const EVENT_MODIFY_STATE: u32 = 2;
pub const INFINITE: u32 = u32::MAX;
pub const THREAD_PRIORITY_HIGHEST: i32 = 2;
pub const THREAD_PRIORITY_TIME_CRITICAL: i32 = 15;

pub const STARTF_USESTDHANDLES: u32 = 0x100;
pub const CREATE_SUSPENDED: u32 = 4;
pub const CREATE_UNICODE_ENVIRONMENT: u32 = 0x400;
pub const EXTENDED_STARTUPINFO_PRESENT: u32 = 0x8_0000;
pub const CREATE_NO_WINDOW: u32 = 0x800_0000;
pub const ATTRIBUTE_HANDLE_LIST: usize = 0x2_0002;
pub const LOGON32_LOGON_SERVICE: u32 = 5;
pub const DISABLE_MAX_PRIVILEGE: u32 = 1;
pub const TOKEN_DEFAULT_DACL: u32 = 6;
pub const TOKEN_INTEGRITY_LEVEL: u32 = 25;
pub const SE_GROUP_INTEGRITY: u32 = 0x20;
pub const JOB_EXTENDED_LIMITS: u32 = 9;
pub const JOB_ACTIVE_PROCESS: u32 = 8;
pub const JOB_DIE_ON_UNHANDLED_EXCEPTION: u32 = 0x400;
pub const JOB_KILL_ON_CLOSE: u32 = 0x2000;
pub const PIPE_ACCESS_INBOUND: u32 = 1;
pub const PIPE_ACCESS_OUTBOUND: u32 = 2;
pub const FILE_FLAG_OVERLAPPED: u32 = 0x4000_0000;
pub const FILE_FLAG_FIRST_PIPE_INSTANCE: u32 = 0x8_0000;
pub const PIPE_REJECT_REMOTE_CLIENTS: u32 = 8;
pub const GENERIC_READ: u32 = 0x8000_0000;
pub const GENERIC_WRITE: u32 = 0x4000_0000;
pub const OPEN_EXISTING: u32 = 3;

pub const TOKEN_DUPLICATE: u32 = 2;
pub const TOKEN_QUERY: u32 = 8;
pub const TOKEN_USER: u32 = 1;
pub const TOKEN_SESSION_ID: u32 = 12;
pub const TOKEN_IS_APP_CONTAINER: u32 = 29;
pub const PROCESS_DUP_HANDLE: u32 = 0x40;
pub const PROCESS_QUERY_INFORMATION: u32 = 0x400;
pub const SYNCHRONIZE: u32 = 0x10_0000;
pub const DUPLICATE_SAME_ACCESS: u32 = 2;
pub const PAGE_READWRITE: u32 = 4;
pub const DUPLICATE_CLOSE_SOURCE: u32 = 1;
pub const FILE_SHARE_READ: u32 = 1;
pub const FILE_SHARE_WRITE: u32 = 2;
pub const ERROR_IO_INCOMPLETE: u32 = 996;
pub const ERROR_IO_PENDING: u32 = 997;

#[repr(C, align(4))]
pub struct Guid(pub [u8; 16]);

#[repr(C)]
pub struct UnicodeString {
    pub bytes: u16,
    pub room: u16,
    pub text: *const u16,
}

#[repr(C)]
pub struct SecurityAttributes {
    pub bytes: u32,
    pub descriptor: Raw,
    pub inherit: i32,
}

#[repr(C)]
pub struct StartupInfo {
    pub bytes: u32,
    pub strings: [Raw; 3],
    pub numbers: [u32; 7],
    pub flags: u32,
    pub show: u16,
    pub reserved_bytes: u16,
    pub reserved: Raw,
    pub input: Raw,
    pub output: Raw,
    pub error: Raw,
}

impl StartupInfo {
    pub const EMPTY: Self = Self {
        bytes: 0,
        strings: [null_mut(); 3],
        numbers: [0; 7],
        flags: 0,
        show: 0,
        reserved_bytes: 0,
        reserved: null_mut(),
        input: null_mut(),
        output: null_mut(),
        error: null_mut(),
    };
}

#[repr(C)]
pub struct StartupInfoEx {
    pub info: StartupInfo,
    pub attributes: *const c_void,
}

#[repr(C)]
pub struct ProcessInformation {
    pub process: Raw,
    pub thread: Raw,
    pub process_id: u32,
    pub thread_id: u32,
}

#[repr(C)]
pub struct SidAndAttributes {
    pub sid: *const c_void,
    pub attributes: u32,
}

#[repr(C)]
pub struct Overlapped {
    pub internal: usize,
    pub internal_high: usize,
    pub offset: u32,
    pub offset_high: u32,
    pub event: Raw,
}

/// JOBOBJECT_EXTENDED_LIMIT_INFORMATION
#[repr(C)]
pub struct ExtendedLimits {
    pub times: [i64; 2],
    pub flags: u32,
    pub working_set: [usize; 2],
    pub active_processes: u32,
    pub affinity: usize,
    pub classes: [u32; 2],
    pub io: [u64; 6],
    pub memory: [usize; 4],
}

impl ExtendedLimits {
    pub const EMPTY: Self =
        Self { times: [0; 2], flags: 0, working_set: [0; 2], active_processes: 0, affinity: 0, classes: [0; 2], io: [0; 6], memory: [0; 4] };
}

#[cfg(target_pointer_width = "64")]
const _: () = assert!(size_of::<StartupInfoEx>() == 112 && size_of::<ExtendedLimits>() == 144 && size_of::<Overlapped>() == 32);
#[cfg(target_pointer_width = "32")]
const _: () = assert!(size_of::<StartupInfoEx>() == 72 && size_of::<ExtendedLimits>() == 112 && size_of::<Overlapped>() == 20);

#[link(name = "advapi32")]
extern "system" {
    pub fn AccessCheck(descriptor: *const c_void, token: Raw, access: u32, mapping: *const u32, privileges: *mut c_void, bytes: *mut u32, granted: *mut u32, passed: *mut i32) -> i32;
    pub fn DuplicateToken(h: Raw, level: u32, copy: *mut Raw) -> i32;
    pub fn ConvertStringSecurityDescriptorToSecurityDescriptorW(text: *const u16, revision: u32, to: *mut Raw, bytes: *mut u32) -> i32;
    pub fn CreateProcessAsUserW(token: Raw, program: *const u16, line: *mut u16, process: *const SecurityAttributes, thread: *const SecurityAttributes,
        inherit: i32, flags: u32, environment: *const c_void, directory: *const u16, startup: *const StartupInfoEx, made: *mut ProcessInformation) -> i32;
    pub fn CopySid(bytes: u32, to: Raw, from: Raw) -> i32;
    pub fn CreateRestrictedToken(token: Raw, flags: u32, disable: u32, d: *const c_void, delete: u32, p: *const c_void, restrict: u32, r: *const c_void, made: *mut Raw) -> i32;
    pub fn DeregisterEventSource(log: Raw) -> i32;
    pub fn GetAce(list: Raw, index: u32, ace: *mut Raw) -> i32;
    pub fn GetLengthSid(sid: Raw) -> u32;
    pub fn GetSecurityDescriptorDacl(d: Raw, present: *mut i32, list: *mut Raw, defaulted: *mut i32) -> i32;
    pub fn GetSecurityDescriptorSacl(d: Raw, present: *mut i32, list: *mut Raw, defaulted: *mut i32) -> i32;
    pub fn GetTokenInformation(token: Raw, class: u32, to: *mut c_void, bytes: u32, got: *mut u32) -> i32;
    pub fn IsTokenRestricted(token: Raw) -> i32;
    pub fn LogonUserW(user: *const u16, domain: *const u16, password: *const u16, kind: u32, provider: u32, token: *mut Raw) -> i32;
    pub fn OpenProcessToken(process: Raw, access: u32, token: *mut Raw) -> i32;
    pub fn OpenThreadToken(thread: Raw, access: u32, as_self: i32, token: *mut Raw) -> i32;
    pub fn RegisterEventSourceW(server: *const u16, source: *const u16) -> Raw;
    pub fn ReportEventW(log: Raw, kind: u16, category: u16, id: u32, user: Raw, texts: u16, bytes: u32, text: *const *const u16, data: *const c_void) -> i32;
    pub fn SetTokenInformation(token: Raw, class: u32, value: *const c_void, bytes: u32) -> i32;
    /// RtlGenRandom
    pub fn SystemFunction036(to: *mut u8, bytes: u32) -> u8;
}

#[link(name = "ntdll")]
extern "system" {
    pub fn RtlDllShutdownInProgress() -> u8;
    pub fn NtQueryObject(h: Raw, class: u32, to: *mut c_void, bytes: u32, got: *mut u32) -> i32;
}

#[link(name = "avrt")]
extern "system" {
    pub fn AvRevertMmThreadCharacteristics(h: Raw) -> i32;
    pub fn AvSetMmThreadCharacteristicsW(task: *const u16, index: *mut u32) -> Raw;
}

/// CM_NOTIFY_FILTER for a handle. The rest is room for the name of a device.
#[repr(C)]
pub struct NotifyFilter {
    pub bytes: u32,
    pub flags: u32,
    pub kind: u32,
    pub reserved: u32,
    /// a handle, or a GUID
    pub target: [usize; 2],
    pub rest: [u8; 400 - 2 * size_of::<usize>()],
}
const _: () = assert!(size_of::<NotifyFilter>() == 416);

pub type NotifyCall = extern "system" fn(n: Raw, context: *const c_void, action: u32, data: *const c_void, bytes: u32) -> u32;

#[link(name = "cfgmgr32")]
extern "system" {
    pub fn CM_Register_Notification(filter: *const NotifyFilter, context: *const c_void, call: NotifyCall, made: *mut Raw) -> u32;
    pub fn CM_Unregister_Notification(n: Raw) -> u32;
    pub fn CM_Get_Device_Interface_ListW(class: *const Guid, instance: *const u16, to: *mut u16, chars: u32, flags: u32) -> u32;
}

/// RPC_SECURITY_QOS_V3_W
#[repr(C)]
pub struct ServerQuality {
    pub version: u32,
    pub capabilities: u32,
    pub identity: u32,
    pub impersonation: u32,
    pub kind: u32,
    pub credentials: *const c_void,
    pub server: *const c_void,
}

#[link(name = "rpcrt4")]
extern "system" {
    pub fn RpcBindingFree(binding: *mut Raw) -> i32;
    pub fn RpcBindingFromStringBindingW(text: *const u16, binding: *mut Raw) -> i32;
    pub fn RpcBindingSetAuthInfoExW(binding: Raw, name: *const u16, level: u32, kind: u32, identity: *const c_void, authority: u32, quality: *const ServerQuality) -> i32;
    pub fn RpcSsDestroyClientContext(context: *mut Raw) -> i32;
    pub fn I_RpcServerSetConnectionLimits(endpoint: *const u16, process: u32, user: u32, weak_user: u32, all: u32) -> i32;
    pub fn I_RpcOpenClientProcess(binding: Raw, access: u32, process: *mut Raw) -> i32;
    pub fn RpcImpersonateClient(binding: Raw) -> i32;
    pub fn RpcRevertToSelfEx(binding: Raw) -> i32;
    pub fn RpcMgmtStopServerListening(binding: Raw) -> i32;
    pub fn RpcServerListen(threads: u32, calls: u32, no_wait: u32) -> i32;
    pub fn RpcServerRegisterIfEx(interface: Raw, manager: *const c_void, table: *mut c_void, flags: u32, calls: u32, callback: *const c_void) -> i32;
    pub fn RpcServerUnregisterIf(interface: Raw, manager: *const c_void, wait: u32) -> i32;
    pub fn RpcServerUseProtseqEpW(kind: *const u16, calls: u32, endpoint: *const u16, security: Raw) -> i32;
}

#[link(name = "kernel32")]
extern "system" {
    pub fn AcquireSRWLockExclusive(lock: *mut Raw);
    pub fn AssignProcessToJobObject(job: Raw, process: Raw) -> i32;
    pub fn CancelIoEx(h: Raw, overlapped: *const c_void) -> i32;
    pub fn CreateFileMappingW(file: Raw, security: *const SecurityAttributes, protect: u32, high: u32, low: u32, name: *const u16) -> Raw;
    pub fn CreateFileW(name: *const u16, access: u32, share: u32, security: *const SecurityAttributes, how: u32, flags: u32, template: Raw) -> Raw;
    pub fn CreateJobObjectW(security: *const SecurityAttributes, name: *const u16) -> Raw;
    pub fn CreateNamedPipeW(name: *const u16, open: u32, mode: u32, instances: u32, out: u32, into: u32, ms: u32, security: *const SecurityAttributes) -> Raw;
    pub fn DeleteProcThreadAttributeList(list: *mut c_void);
    pub fn DeviceIoControl(h: Raw, code: u32, from: *const c_void, bytes: u32, to: *mut c_void, room: u32, got: *mut u32, overlapped: *mut c_void) -> i32;
    pub fn DuplicateHandle(from: Raw, h: Raw, to: Raw, made: *mut Raw, access: u32, inherit: i32, options: u32) -> i32;
    pub fn GetCurrentProcess() -> Raw;
    pub fn GetCurrentThread() -> Raw;
    pub fn GetEnvironmentVariableW(name: *const u16, to: *mut u16, chars: u32) -> u32;
    pub fn GetOverlappedResult(h: Raw, overlapped: *const c_void, bytes: *mut u32, wait: i32) -> i32;
    pub fn GetProcessHeap() -> Raw;
    pub fn GetProcessId(h: Raw) -> u32;
    pub fn GetSystemDirectoryW(to: *mut u16, chars: u32) -> u32;
    pub fn GetTickCount64() -> u64;
    pub fn HeapAlloc(heap: Raw, flags: u32, bytes: usize) -> Raw;
    pub fn GetExitCodeProcess(h: Raw, code: *mut u32) -> i32;
    pub fn HeapFree(heap: Raw, flags: u32, p: Raw) -> i32;
    pub fn InitializeProcThreadAttributeList(list: *mut c_void, count: u32, flags: u32, bytes: *mut usize) -> i32;
    pub fn LocalFree(p: Raw) -> Raw;
    pub fn ReleaseSRWLockExclusive(lock: *mut Raw);
    pub fn ResumeThread(h: Raw) -> u32;
    pub fn SetInformationJobObject(job: Raw, class: u32, value: *const c_void, bytes: u32) -> i32;
    pub fn TerminateProcess(h: Raw, code: u32) -> i32;
    pub fn UpdateProcThreadAttribute(list: *mut c_void, flags: u32, which: usize, value: *const c_void, bytes: usize, old: *mut c_void, back: *const usize) -> i32;
    pub fn CloseHandle(h: Raw) -> i32;
    pub fn CreateEventW(security: *const c_void, manual: i32, set: i32, name: *const u16) -> Raw;
    pub fn CreateThread(security: *const c_void, stack: usize, run: unsafe extern "system" fn(*mut c_void) -> u32, arg: *mut c_void, flags: u32, id: *mut u32) -> Raw;
    pub fn CreateWaitableTimerW(security: *const c_void, manual: i32, name: *const u16) -> Raw;
    pub fn GetLastError() -> u32;
    pub fn GetStdHandle(which: u32) -> Raw;
    pub fn MapViewOfFile(section: Raw, access: u32, high: u32, low: u32, bytes: usize) -> *mut c_void;
    pub fn QueryPerformanceCounter(v: *mut i64) -> i32;
    pub fn QueryPerformanceFrequency(v: *mut i64) -> i32;
    pub fn ReadFile(h: Raw, to: *mut u8, bytes: u32, done: *mut u32, overlapped: *mut c_void) -> i32;
    pub fn SetEvent(h: Raw) -> i32;
    pub fn SetThreadPriority(h: Raw, priority: i32) -> i32;
    pub fn SetWaitableTimer(h: Raw, due: *const i64, period: i32, routine: *const c_void, arg: *const c_void, resume: i32) -> i32;
    pub fn UnmapViewOfFile(p: *const c_void) -> i32;
    pub fn WaitForMultipleObjects(n: u32, h: *const Raw, all: i32, ms: u32) -> u32;
    pub fn WriteFile(h: Raw, from: *const u8, bytes: u32, done: *mut u32, overlapped: *mut c_void) -> i32;
}
