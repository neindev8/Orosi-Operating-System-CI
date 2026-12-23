# PROJECT:     LiberNT build system
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     cargo test on the host target for pure audio crates (cmake -P)
# COPYRIGHT:   Copyright 2026 Leeway Open Software
#
# Pure crates (no Windows calls: proto, dsp, engine) run their unit tests on
# the build machine's host target. PURE_MEMBERS is a comma separated list of
# workspace member names to test; empty means none exist yet and the step is
# a no-op.

foreach(_v RUSTUP TOOLCHAIN MANIFEST_DIR STAMP)
    if(NOT DEFINED ${_v} OR "${${_v}}" STREQUAL "")
        message(FATAL_ERROR "cargo-test: ${_v} is not set")
    endif()
endforeach()

get_filename_component(MANIFEST_DIR "${MANIFEST_DIR}" ABSOLUTE)

if(NOT PURE_MEMBERS)
    file(WRITE "${STAMP}" "cargo test: no pure members yet, skipped\n")
    return()
endif()

foreach(_tool cargo rustc)
    execute_process(COMMAND "${RUSTUP}" which --toolchain "${TOOLCHAIN}" ${_tool}
                    OUTPUT_VARIABLE _path OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0 OR NOT EXISTS "${_path}")
        message(FATAL_ERROR "cargo-test: ${_tool} of toolchain ${TOOLCHAIN} not found")
    endif()
    set(_${_tool} "${_path}")
endforeach()

set(ENV{RUSTUP_TOOLCHAIN} "${TOOLCHAIN}")
set(ENV{RUSTC} "${_rustc}")
set(ENV{CARGO_NET_OFFLINE} "true")
set(ENV{CARGO_INCREMENTAL} "0")

string(REPLACE "," ";" _members "${PURE_MEMBERS}")
set(_args "")
foreach(_m ${_members})
    list(APPEND _args -p "${_m}")
endforeach()

execute_process(
    COMMAND "${_cargo}" test --locked --offline ${_args}
    WORKING_DIRECTORY "${MANIFEST_DIR}"
    RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "cargo-test: cargo test failed (${_rc})")
endif()

file(WRITE "${STAMP}" "cargo test passed for: ${PURE_MEMBERS}\n")
