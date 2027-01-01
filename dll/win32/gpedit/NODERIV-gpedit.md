# gpedit / Group Policy — non-derivation (NODERIV) note

**Scope:** `sdk/include/psdk/gpedit.h`, `dll/win32/gpedit/*` (the local
`IGroupPolicyObject` coclass and the Registry.pol engine), lane
`ci/post1062-gpo`. **Author:** Leeway Open Software, 2026-12-07.

No ReactOS, Wine, Samba, or other implementation was opened or consulted. No
Microsoft header, source or documentation text was copied. The header and code
are written in this project's own style. Group Policy is scoped to the **local
GPO only**; domain methods are `E_NOTIMPL`.

## Interoperability facts and their sources

These values are bare ABI facts (a coclass cannot interoperate with any other
value) transcribed under the owner's 2026-12-07 ruling: observe at runtime where
possible, else the host SDK header for numbers only, each source recorded here.

| Fact | Value | Source |
|---|---|---|
| `CLSID_GroupPolicyObject` | `{EA502722-A23D-11D1-A7D3-0000F87571E3}` | **Runtime observation** of the host registry `HKCR\CLSID\{…}` (default = "Group Policy Object", `InprocServer32` = `GPEdit.dll`), read-only. |
| `IID_IGroupPolicyObject` | `{EA502723-A23D-11D1-A7D3-0000F87571E3}` | Host Windows SDK header `um\GPEdit.h` (26100), read-only, value only (not registered under `HKCR\Interface`, so not observable there). |
| `REGISTRY_EXTENSION_GUID` | `{35378EAC-683F-11D2-A89A-00C04FBBCFA2}` | Microsoft Learn — [MS-GPREG] Standards Assignments. |
| `IGroupPolicyObject` method set, signatures, vtable order | 18 methods after `IUnknown` | Microsoft Learn — the `gpedit` API reference pages (one per method); order is the standard declaration order. |
| `GPO_SECTION_ROOT/USER/MACHINE` | `0 / 1 / 2` | Host Windows SDK header `um\GPEdit.h` (26100), numbers only. |
| `GPO_OPEN_LOAD_REGISTRY/READ_ONLY` | `0x1 / 0x2` | Host Windows SDK header, numbers only. |
| `GPO_OPTION_DISABLE_USER/MACHINE` | `0x1 / 0x2` | Host Windows SDK header, numbers only. |
| `GROUP_POLICY_OBJECT_TYPE` | `GPOTypeLocal=0, Remote=1, DS=2, LocalUser=3, LocalGroup=4` | Host Windows SDK header, ordinals only. |

No file was copied from the host SDK into the hive; only the numeric values and
GUIDs above were transcribed, and the header's comments, macros, layout and
structure are original.

## Registry.pol (PReg) engine

The PReg parser/writer and apply engine moved to the shared static library
`sdk/lib/preglib` (2026-12-07, lane `ci/post1062-gpo2d`) so that `gpedit.dll`
and `userenv.dll` link one engine; parsing/apply behaviour is unchanged. gpedit's
exported `ApplyLocalPolicy` is now a thin wrapper (`apply_export.cpp`) over the
library's `PregApplyPolicy`. The engine's [MS-GPREG] clean-room provenance now
lives in `sdk/lib/preglib/NODERIV-preglib.md`.

## gpsvc apply scope (local GPO)

`base/system/gpsvc` applies **Machine policy only** for now. gpsvc is hosted by
`svchost -k netsvcs` as LocalSystem, so applying the User `Registry.pol` section
there would write SYSTEM's own hive (S-1-5-18, `HKEY_CURRENT_USER` of the service),
not the logged-on user's. User policy is deferred to a user-context applier
(logon / `RegOpenCurrentUser` on impersonation). The user refresh events are still
created so userenv's `RefreshPolicy(FALSE)` IPC succeeds, but their signals are not
acted on until the user-context applier lands. (GPO-2 review MUST 2, option b.)
