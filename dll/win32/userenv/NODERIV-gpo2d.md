# GPO-2d (user policy at logon) — non-derivation (NODERIV) note

**Scope:** `dll/win32/userenv/gppol.c` (`ApplyLocalUserPolicy`) and the winlogon
call site in `base/system/winlogon/sas.c` added for it. **Author:**
Leeway Open Software, 2026-12-07, lane `ci/post1062-gpo2d`.

These additions are clean-room. No ReactOS, Wine, Samba, or other implementation
was opened or consulted, and no Microsoft header/source/doc text was copied. The
pre-existing `gpolicy.c` carries its own upstream (ReactOS) header and is not
touched by this work; `gppol.c` is a new, independently written file.

**What it does.** `gppol.c` reads `%SystemRoot%\System32\GroupPolicy\User\Registry.pol`
and applies it with the shared clean-room PReg engine `sdk/lib/preglib`
(`PregApplyPolicy`). winlogon calls it once per logon, right after
`LoadUserProfileW`, passing `PROFILEINFO.hProfile` — the user's just-loaded hive
root — so the User policy lands in that user's hive with no impersonation. This
is the Option 1 design (userenv/winlogon applier); the Win11-parity Option 2
(gpsvc impersonating the user) is deferred per the GPO-2d design note.

The behaviour (Registry.pol path, [MS-GPREG] apply semantics) is specified in
`sdk/lib/preglib/NODERIV-preglib.md`; nothing new about the format is decided here.
