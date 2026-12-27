# orosi-nt

Shared `no_std` support crate for NT kernel-mode Rust (amd64 and i386). One place that talks to
ntoskrnl and the HAL, so drivers written in Rust do not repeat unsafe code and cannot express the
common kernel mistakes. First user: `drivers/network/netio/rust` (a self-test, no networking behaviour).
License GPL-3.0-or-later.

## What it gives

| Module | Contents |
|---|---|
| `pool` | `NonPagedBox<T>` (`NonPagedPoolNx`), `PagedBox<T>` (`PagedPool`), `Tag`, `PoolBudget`. Allocation is fallible: `Err(AllocError)` when the pool or the budget is spent, never an abort. |
| `irql` | `Irql<Passive/Apc/Dispatch>` tokens. Paged allocation needs a token of level APC or lower. |
| `lock` | `SpinLock<T>` over `KSPIN_LOCK`. `lock(&mut Irql<L>)` raises to DISPATCH_LEVEL; the guard offers an `Irql<Dispatch>` and restores the old level on drop. |
| `refcount` | `PoolArc<T>` (counted nonpaged object, destroyed deterministically with the last handle) and `ObjRef` (one reference of an Object Manager object). |
| `layout` | `LIST_ENTRY`, `UNICODE_STRING`, `IO_STATUS_BLOCK`, `DISPATCHER_HEADER`, `KEVENT`, `GUID`; sizes and offsets are `const` asserts for the architecture being built. |
| `status` | `NtStatus`. |

## Rules

1. **No panic path.** The crate has no `unwrap`, `expect`, indexing or `unreachable` in kernel-reachable
   code (clippy denies them). A kernel staticlib is built with `FORBID_PANIC` (sdk/cmake/rust.cmake): the
   build fails when a relocation against the panic machinery survives. `panic = "abort"` in every
   profile, so nothing unwinds across the FFI boundary. The `#[panic_handler]` of a consumer comes from
   `kernel_panic_handler!` and only forwards to a C shim that raises `LEEWAY_RUST_PANIC`.
2. **No allocator, no `alloc`.** Memory is a typed pool box with a tag; a `PoolBudget` bounds what one
   component may hold (the limit is in the allocator API, not in each caller).
3. **IRQL is a type.** A token proves the level; a held spin lock lends only a DISPATCH token, so a paged
   allocation or a wait inside the lock does not compile (doc tests in `lock.rs` check that with
   `compile_fail`). The token is borrowed mutably while the lock is held, so the lower level's operations
   cannot run meanwhile.
4. **Layouts are checked.** A wrong size or offset is a compile error on that architecture.
5. **i386.** Imports use the right convention per architecture (see `sys.rs`): `Ex*` stdcall, `Kf*`
   spin lock routines and `Obf*` fastcall on i386. i386 kernel staticlibs are built without SSE/SSE2 and with
   frame pointers by `rust-build.cmake`.

## The unsafe boundary

All unsafe code is in four places; each block carries a `// SAFETY:` comment (clippy denies a block without one).

| Where | What the caller must guarantee |
|---|---|
| `sys.rs` (real) | The only calls into the kernel: pool allocate/free, `KeGetCurrentIrql`, `KfAcquireSpinLock`/`KfReleaseSpinLock`, `ObfReferenceObject`/`ObfDereferenceObject`. Wrapped once; nothing else in the crate names a kernel routine. |
| `pool.rs` `alloc_value` | The pool type is allowed at the current IRQL. Safe callers get this from the token (`AtMostApc`/`AtMostDispatch`). |
| `irql.rs` `Irql::assume` | The code that holds the token runs at that level. Created at an entry point from the driver's contract, or checked with `Irql::current`. |
| `refcount.rs` `ObjRef::from_referenced`, `new_referencing` | The pointer is a live object body and the reference count is owned as documented. |

Everything else (`PoolArc`, boxes, `SpinLock`) is safe to use.

Known limits: `PagedBox` dropped above APC_LEVEL keeps the block and counts it in `pool::paged_leaked()`
instead of freeing (a paged free there is a bug check); the check in a correct driver is that the counter
stays 0. No WDF/KMDF client, no event/wait wrappers, no IRQL raise API other than the spin lock.

## Tests

* `cargo test --features host` (any host): model of the kernel in `sys.rs` (pool counters, IRQL, lock state);
  12 unit tests and 2 `compile_fail` doc tests.
* `drivers/network/netio/rust`: `NetioRsSelfTest` runs the same checks inside the real kernel; the kmtest
  `NetioRs` (modules/rostests/kmtests/netio/rust) loads a driver that calls it through the `netio` export.
