# preglib (Registry.pol / PReg engine) — non-derivation (NODERIV) note

**Scope:** `sdk/lib/preglib/*` — the Registry Policy File (PReg) reader/writer
(`pol.{hpp,cpp}`) and the apply engine (`apply.{hpp,cpp}`, `PregApplyPolicy`).
**Author:** Leeway Open Software. Written 2026-12-07 for gpedit
(lane `ci/post1062-gpo`); moved verbatim into this shared static library
2026-12-07 (lane `ci/post1062-gpo2d`) so both `gpedit.dll` and `userenv.dll`
link one engine. The move changed no parsing/apply behaviour.

No ReactOS, Wine, Samba, or other implementation was opened or consulted. No
Microsoft header, source or documentation text was copied. The code is written
in this project's own style.

## [MS-GPREG] facts and their source

`pol.{hpp,cpp}` implement the parser and writer only from [MS-GPREG] §2.2.1
(Registry Policy File Format), read on Microsoft Learn: signature `0x67655250`
('PReg', little-endian), version `1`, UTF-16LE strings, instructions
`[KeyPath\0;Value\0;Type(u32);Size(u32);Data]` with literal `[` `;` `]`, type
codes `0x01`–`0x0B`, `Size ≤ 0xFFFF`, order significant.

`apply.{hpp,cpp}` implement the apply directives only from [MS-GPREG] §3.2.5.1:
`**DeleteValues`, `**DeleteKeys`, `**DelVals[.]`, `**Del.<name>`, `**soft.<name>`,
`**SecureKey` (recognized; the security-descriptor build is deferred). Individual
write errors are skipped per the spec. No other source was used.

**Source revision / access.** The [MS-GPREG] topic pages carry no in-body
revision number; they were accessed **2026-12-07** on learn.microsoft.com.
Recorded so the claim survives a later spec revision.
