# Handover

## Build and deployment

Use Visual Studio 2022 Desktop development with C++, v143, Windows SDK 26100 and CMake 3.24+. From the source root run the following in PowerShell. Run each architecture's tests serially with any existing collection window closed.

~~~powershell
foreach ($target in 'Win32','x64') {
    cmake -S . -B "out/$target" -G 'Visual Studio 17 2022' -A $target -T v143
    if ($LASTEXITCODE) { throw 'Configuration failed' }
    cmake --build "out/$target" --config Release
    if ($LASTEXITCODE) { throw 'Build failed' }
    ctest --test-dir "out/$target" -C Release --output-on-failure
    if ($LASTEXITCODE) { throw 'Validation failed' }
    cmake --install "out/$target" --config Release --prefix "dist/$target"
}
~~~

Deploy SolitaireCollection.exe alongside Assets/. The executable uses static MSVC runtime linkage, Win32, GDI+, WinMM and Shell folder APIs. The engine is a C++20 library and requires no window, device, audio system or account. GDI+ and Win32 were selected for their installed Windows footprint, native pointer input and predictable deployment. A separate graphics engine offered little benefit for textured 2D cards and interpolated moves. Windows 11 is the validated platform.

## Reusable rules

Include engine/game.hpp and link solitaire_engine. deal creates a game from its variant, difficulty and seed. legal checks a source pile, card index and destination. apply is the single mutation entry point for a legal move, including reveals, dealing, scoring and completed runs. options supplies useful legal moves and won checks the game's victory rule. finishPlan searches for a full legal path within a bounded time and memory budget. The UI only auto-plays plans that reach victory. Some solvable deals exceed the search budget.

The deterministic shuffle uses fixed MT19937 output and rejection sampling. Daily seeds use local calendar date, variant and level. Completing a daily deal earns credit once per seed. Random and daily shuffles are not certified winnable. Difficulty adjusts rules and card visibility as described in the in-game help.

## Storage and controls

The profile lives in %LOCALAPPDATA%/Orosi/Solitaire Collection/library.dat. Each game has one regular and one daily slot with up to 48 undo states. A successful action commits sessions, preferences, progression and win credit together through a same-directory temporary file and a write-through rename. The last active screen reopens on launch. Unreadable profiles are preserved and new play in that session is read-only. Back up the profile before migration. OROSI_SOLITAIRE_PROFILE accepts an absolute directory override for isolated testing. One interactive instance is allowed per Windows logon session.

Click or tap a card and destination, or drag a run. Tab and Shift+Tab traverse visible commands and card positions. Enter activates. H gives a hint, Ctrl+Z undoes, F1 opens rules and F11 toggles fullscreen. Finish attempts a bounded completion. Options selects palette, large-print faces, motion and sound. Replace artwork following ASSET-MAP.md.

## Source boundaries

The reference inventory included solitaire and spider. This implementation and its generated art are independent. Integrate by adding a new application target, install location and shortcut. Existing solitaire and spider targets keep their executable names and resources. No network, telemetry, installer registration or operating-system changes are required.


## Reproduce the handover

Run tools/package.ps1 under PowerShell 7.4+ on an interactive Windows desktop. It uses vswhere to locate the Visual Studio 2022 toolchain, compiles both architectures, runs CTest, stages the portable applications, checks PE machine types and verifies every ZIP entry against the source file by SHA-256. The package and source are suitable for review independently of the original snapshot.

## Render benchmark

With the collection closed, run `py tools/benchmark.py bin/amd64/SolitaireCollection.exe` or substitute the x86 executable. Python uses only its standard library. The benchmark launches an isolated local profile and reports warm median and p95 times for home, FreeCell, keyboard focus and dragging. Rendering uses DIB surfaces and BitBlt supplied by Windows. Replacing PNG assets continues to take effect at the next launch.

## Experience update

F2 opens Table Studio from either screen. Apply commits all choices together. Cancel discards the preview. F3 opens numbered deals (0 through 4294967295). The algorithm, game, difficulty and seed define a shuffle. Ctrl+R restarts that deal. Ctrl+Y restores an undone move. F4 promotes conservatively in Klondike and FreeCell. H ranks legal moves, rewarding newly exposed cards, same-suit Spider sequences, available cells, and follow-up TriPeaks moves. Hints are heuristics. A win is not guaranteed for every seed.

Options and the home screen expose per-game statistics, personal records and milestones. A streak resets when a started, unfinished deal with moves is replaced. Undoing and restoring a win retains its credit. Daily deals are deduplicated by deterministic seed. Historic profiles retain their slots, undo history, score and legacy theme selection. The optional EXTRA1 trailer adds choices, records and redo states. New records begin with this version. The older product does not retain the trailer on its next save.

Runtime adds system XAudio2 and common controls. Rendering stays Win32/GDI+. Audio initialization, decoding and playback run on a worker. Silent operation remains possible when Windows has no endpoint. Pack discovery takes place on startup. Artwork decodes asynchronously, then publishes a complete generation on the UI thread. The studio preview reads a few images synchronously inside the modal dialog. Session commits retain write-through durability.

Run py tools/experience.py bin/amd64/SolitaireCollection.exe and repeat for x86 on an interactive desktop. The benchmark uses a temporary profile, validates actual control state, applies three independent art selectors, opens numbered FreeCell, moves four cards and checks the saved move count. OROSI_SOLITAIRE_MEASURE=1 enables bounded local QPC samples for an explicitly isolated test profile. Measurements end at Win32 paint completion. They exclude monitor scanout, speaker latency and OS cold-cache eviction. Use evidence/*-experience.txt for measured timings and working sets. The source-history bundle can be cloned with git clone SolitaireCollection-source.bundle Collection.

Use tools/package.ps1 -Measure to refresh the full desktop experience benchmarks during packaging. Source takes live in Sounds/. Only the installed event WAVs are needed by the application.

RECORDS1 appends fifteen difficulty records and the active milliseconds for each occupied slot to the existing EXTRA1 profile. Keep the original profile when rolling back: older executables can discard this trailer on save. The clock uses QueryUnbiasedInterruptTime and counts time on the active, non-minimized board. Commands and their dialogs pause it. Moves and clean exits checkpoint time with the session. Undo preserves elapsed time, restart resets it, and replaying an already credited win cannot improve a record. A crash can lose the interval since the last save. Existing totals stay intact; a resumed legacy deal can earn a difficulty win but cannot establish a time.

Open Learn to play from the library, or F1 from a board, then Guided practice. Each invocation owns a temporary State. Selecting cards, completing a lesson, replaying and leaving midway never call Library or save. The real play clock stays paused during the nested dialog. The practice board is discarded on close.

Choose Strategy lesson in the Table guide for the second exercise. Strategy boards reuse the same temporary state and validation as Guided practice. A run move specifies its card count, so choosing its source and destination transfers the entire legal sequence. No profile migration is required.
