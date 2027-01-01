# MSPC handoff status

## Delivered on 2026-12-06

The independent workspace contains the native C++20 calculator, source resources, three test targets, three release configurations and integration instructions. The handoff archive contains source, executable directories, license notices and the matching GMP/MPFR source packages. INTEGRATION.md describes rebuilding and staging. FEATURE-PARITY.md records workflows and acceptance limits.

## Baseline verification

Compared all 51 inventory files against the local upstream directory by SHA-256. Compared the local directory with a Git archive of b778f36d01e1b0770401ad93d96ffde2b7c5433b, accounting for checkout line endings. All matched. The workspace contains the original layout resources for all 30 source locales. Reviewed LeewayUI DPI and theme headers and its provenance record. The application uses native Windows controls and drawing APIs.

## Backend evaluation

MPFR 4.2.2 runs at 256-bit precision with round-to-nearest. The primary edition keeps bounded exact GMP fractions through basic arithmetic. Its cancellation fixture preserves the unit in (10^1000 + 1) − 10^1000. The binary64 edition intentionally exhibits ordinary double rounding. Its corresponding cancellation fixture at 10^60 produces zero. The tests distinguish these numerical contracts.

Direct inspection found an incorrect IEEE full-turn sine special case, unstable inverse-hyperbolic formulas and helpers reading global input instead of their arguments. The C++ port corrects these defects. Cardinal-angle tests also caught a tangent pole affected by intermediate rounding in MPFR. The modern dispatch handles exact quarter turns before radian conversion. Conversion round-trip tests caught the inherited inverse square-shaku error. Independent fixtures cover the direction and magnitude of several common conversion factors.

## Validation

Host was Windows 11 IoT Enterprise LTSC x64, build 26100. MinGW-w64 GCC 16.1 built both x64 editions. Visual Studio 2022 MSVC 19.44 built the Win32 IEEE edition. Each passed Numbers, NativeWindow and GraphAndRates. Nine CTest executions passed. The numerical suites recorded 267 checks for MPFR and 265 per IEEE build.

Reran the GUI suite against each installed executable with PATH restricted to Windows system directories. Each run passed 180 assertions, including launch and clean shutdown. The suite exercised all modes, selection and memory, clipboard text and graph bitmap, graph roots and inequalities, calculation history, currency date attribution, light/dark selection, MSAA result naming, 30 linked locales and 96/144/192 DPI layout. Visually inspected the running Spanish dark interface. The separate live WinHTTP test retrieved the ECB observation dated 2026-12-04 with 30 currencies including EUR.

| Installed build | Observed peak working set | SHA-256 of calc.exe |
|---|---:|---|
| x64-mpfr | 15,392 KiB | 1f3c4a228eb642c81048840b9a616809e8d3ae5cf334079e5aa03ab8b992d9ed |
| x64-ieee | 14,992 KiB | 8893863523a54dcc43c55e6535bbcc53886c51e2b6b163c2141d1f80d078b2cb |
| x86-ieee | 13,508 KiB | 1481556b3973f5912f7c300bf81c6991c7d83f8683292e2895dead63f7999035 |

Memory observations are individual GUI test runs. Physical older hardware, manual assistive-technology listening and end-to-end installation into the MSPC product image remain outside this host's verification.

## Windows 11 layout revision

The preceding hashes and measurements describe the initial release. This revision adjusts the native window proportions and tests switching between the keypad, compact history and wide side panel at 96, 144 and 192 DPI.
All nine CTest runs passed across the three shipped builds.

## Mode-switch redraw

Batched control movement and visibility changes, deferred painting while configuring a mode, and reused unchanged keypad labels and programmer bit choices. All nine CTest runs passed across the three installed configurations. Measured the x64 MPFR executable through synchronous native mode-selection messages followed by a pending-paint flush. After six warm-up switches, 60 switches across all six modes on this host took 127 ms at the median and 451 ms at the 95th percentile. The previous release measured 536 ms and 1278 ms respectively. These timings include mode configuration and do not measure monitor presentation latency.

## Transparency effects

The window asks for a system backdrop (Mica) on the frame and, where the theme provides the ContentLight/ContentDark Liquid material, shows that backdrop through the content area: the client background, labels and keypad are painted in the material colour and the compositor turns it into glass. Effects turn off by themselves when the system Transparency effects setting (EnableTransparency) is off, composition is unavailable, high contrast is on, or the theme has no composited material; the result is then the previous opaque window. The Options menu has a Transparency effects item; the choice is stored as the Transparency DWORD under HKCU\Software\Orosi\Calculator (default on). Observed on the Orosi VM (CI 49164857416, 2e4b7f4a): on shows the backdrop with readable translucent keys in light and dark; the in-app switch off and system Transparency effects off both give the previous opaque window, and those two light shots are byte-identical. Not observed: the menu click itself, high contrast, real Windows 11.

Review fix: the glass uses one opacity (228) for both themes, above the light material (187) so text of windows behind is no longer legible through the keys, and below the dark material (250) so the dark window shows the backdrop at all. The material is read and applied through the shared dwmsettings.h helpers when the build has them, with the same property contract spelled out locally for the standalone build.
