# Integration

## Release layout

Run calc.exe from its architecture directory. The MPFR edition uses GMP for exact fractions and MPFR for transcendental functions. The IEEE editions use binary64. Keep the DLLs beside the corresponding MinGW executable. The Win32 MSVC build uses the static CRT and only Windows system DLLs. Application code uses C++20, Win32, common controls, GDI, MSAA, DWM and WinHTTP.

## Rebuild locally

For the reference x64 builds use MSYS2 MINGW64 GCC 16.1, CMake 3.20 or newer, Ninja, GMP 6.3.0 and MPFR 4.2.2. Run from the source directory. These examples assume the standard MSYS2 location in PowerShell. Adapt the compiler and resource-compiler paths together for another installation.

~~~powershell
$env:Path = "C:\msys64\mingw64\bin;$env:Path"
cmake -S . -B build/mpfr -G Ninja -DCMAKE_BUILD_TYPE=Release -DMPFR_BACKEND=ON -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe -DCMAKE_RC_COMPILER=C:/msys64/mingw64/bin/windres.exe
cmake --build build/mpfr
ctest --test-dir build/mpfr --output-on-failure
cmake --install build/mpfr --prefix release/x64-mpfr

cmake -S . -B build/ieee -G Ninja -DCMAKE_BUILD_TYPE=Release -DMPFR_BACKEND=OFF -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe -DCMAKE_RC_COMPILER=C:/msys64/mingw64/bin/windres.exe
cmake --build build/ieee
ctest --test-dir build/ieee --output-on-failure
cmake --install build/ieee --prefix release/x64-ieee
~~~

For a 32-bit executable use Visual Studio 2022, the v143 C++ toolset and Windows SDK. Run in Developer PowerShell.

~~~powershell
cmake -S . -B build/win32 -G "Visual Studio 17 2022" -A Win32 -DMPFR_BACKEND=OFF
cmake --build build/win32 --config Release
ctest --test-dir build/win32 -C Release --output-on-failure
cmake --install build/win32 --config Release --prefix release/x86-ieee
~~~

Builds and automated suites work offline. Run the GUI suites sequentially in a signed-in Windows session. They create a desktop on a noninteractive window station and verify clipboard isolation before exercising Copy and Paste. Run graph_tests.exe with the optional --live argument to exercise the ECB download separately.

## Integrate into the product

Stage one implementation as calc.exe per product architecture. Keep the target's Unicode entry point, icon, version information, common-controls manifest, DPI declarations and localized resources. Use the CMake install output as the input to the parent packaging pipeline. The generated app.rc contains build-host paths and must be regenerated in the receiving checkout. Select only one calc target when integrating with an existing Orosi tree. No registration or elevation is required for a standalone launch.

The modern entry point, window ownership, controls and history live in src/window.cpp. src/expression.cpp compiles bounded expressions for the real and word evaluators. src/number.cpp owns numeric values and dispatches scientific operations into the C++ ports of the original fun_ieee and fun_mpfr implementations. The original postfix engines, formatting code, C UI, localized resources and conversion definitions remain in upstream for comparison. The modern parser replaces the mutable global postfix stack. Legacy scientific calls run on the GUI thread. The currency worker handles network and date parsing independently.

Read src/units.inc alongside upstream/convert.c when updating inherited unit definitions. The active table normalizes decimal commas, exponent tokens and variable names. Corrected examples include square millimetres, inverse square shaku, Dutch guilders, food calories and electronvolts. Additional data and cooking measures are in src/conversion.cpp.

## Using the application

Standard mode evaluates chained arithmetic left to right and implements relative addition and subtraction of percentages. Scientific mode uses operator precedence. Enter evaluates the expression. Examples include 2(3+4), -2^2, sin(30), logbase(8;2), mean(1;2;3) and sd(1;2;3). The angle selector controls trigonometric units. Semicolons separate function arguments independently of the Windows decimal separator.

Programmer mode accepts the selected radix and word size. Decimal uses signed two's-complement representation. Arithmetic wraps to the selected word width. Use >> for an arithmetic shift, >>> for a logical shift and ROL or ROR for rotations. The bit selector edits individual bits.

Graphing accepts up to four expressions separated by a vertical bar. Examples include sin(x), y=a*x, x=3 and x^2+y^2<=4. Edit a and select Plot to update a parameter. Zoom buttons or the mouse wheel change scale. Click or drag inside the plot to read coordinates. Focus the plot and use arrow keys to pan. Explicit plots report numerically detected zeros. Curves and implicit boundaries are sampled approximations.

Date calculation uses Gregorian dates. Calendar years and months are applied together, the day is clamped to the destination month, then the day offset is applied. Conversion distinguishes fixed historical euro conversion factors from the dated ECB reference-rate category. Update rates retrieves a bounded HTTPS feed on a worker. A valid newer feed is cached under HKCU\Software\Orosi\Calculator. The displayed currency result includes the observation date. [ECB reference rates](https://www.ecb.europa.eu/stats/policy_and_exchange_rates/euro_reference_exchange_rates/html/index.en.html)

History holds 100 entries per session and restores calculation context. Memory holds 64 values. Select an entry for recall, removal or memory arithmetic. The system menu includes Help, About and Always on top.

## Provenance and distribution

Baseline commit b778f36d01e1b0770401ad93d96ffde2b7c5433b. Preserve Carlo Bramini's source notices and all translation credits. The C++ math ports retain their original notices. New application code is provided under LGPL-2.0-or-later. Retain the accompanying GPL and LGPL texts, Orosi Forma attribution, icon terms and trademark notice. The About dialog identifies the original artwork. LeewayUI DPI and theme interfaces and the provenance record were reviewed. This implementation calls the native Windows APIs directly.

The source package includes the matching MSYS2 GMP and MPFR source archives with upstream source, packaging recipes and patches. The x64 MPFR distribution uses replaceable DLLs. The licenses directory includes the GNU runtime exception and winpthreads notices. [MSYS2 package sources](https://repo.msys2.org/mingw/sources/)

## Acceptance scope

The test matrix and limits are recorded in FEATURE-PARITY.md and PROGRESS.md. The project can repeat the tests on the target image before replacing its staged calculator. The supplied artifacts target Windows desktop APIs. Source integration into a non-Windows SDK environment requires running that environment's own compiler and runtime acceptance.
