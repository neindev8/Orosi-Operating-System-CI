# Audio Renaissance Stage B: the audiodg workspace. Inert unless Rust is on;
# LIBERNT_ENABLE_RUST stays OFF until the stage gates pass, so default builds
# and CI are unchanged.
if(LIBERNT_ENABLE_RUST)
    add_subdirectory(audiodg)

    # Crates without Windows calls (proto, dsp, engine) also run their unit
    # tests on the build machine, on the host target. The audiodg program
    # crate is Windows-only and is excluded.
    set(_audio_cargo_test ${CMAKE_CURRENT_BINARY_DIR}/audio-cargo-test.stamp)
    add_custom_command(
        OUTPUT ${_audio_cargo_test}
        COMMAND ${CMAKE_COMMAND}
                -DRUSTUP=${LIBERNT_RUSTUP_EXECUTABLE}
                -DTOOLCHAIN=${LIBERNT_RUST_TOOLCHAIN}
                -DMANIFEST_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                -DSTAMP=${_audio_cargo_test}
                -DPURE_MEMBERS=${LIBERNT_AUDIO_PURE_MEMBERS}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cargo-test.cmake
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml
        COMMENT "Rust: cargo test (host target) for the audio workspace"
        VERBATIM)
    add_custom_target(audiodg_cargo_test ALL DEPENDS ${_audio_cargo_test})
endif()
