# =============================================================================
# RustCore.cmake — build the Rust workspace (rust/) and expose it to C++ as the
# imported static library target `Launcher_rustcore`.
#
# Include it from the top-level CMakeLists.txt before any add_subdirectory()
# that needs the Rust core (currently libraries/murmur2, later phases will add
# more). It is intentionally dependency-free (no FetchContent / Corrosion): a
# plain `cargo build` behind a custom target is enough, because cargo is
# incremental, so the custom target can simply run on every build.
#
# What it does:
#   * Locates cargo/rustc (FATAL_ERROR with per-OS install hints if missing).
#   * Adds the `Launcher_rustcore_build` custom target (part of ALL) that runs
#     `cargo build --locked` with:
#       - the dev profile for the Debug configuration and the release profile
#         for every other configuration — for single-config generators via
#         CMAKE_BUILD_TYPE, for multi-config generators (the CMakePresets
#         "base" preset uses Ninja Multi-Config) per built configuration;
#       - CARGO_TARGET_DIR inside the build tree
#         (${CMAKE_BINARY_DIR}/rust-core) so no artifacts pollute the source
#         tree;
#       - one --target triple per requested architecture (see below).
#   * Defines `Launcher_rustcore`, an IMPORTED STATIC library pointing at the
#     built libpollymc_core.a (pollymc_core.lib for *-msvc targets), with
#     INTERFACE include directory rust/pollymc-core/include and the system
#     libraries the Rust standard library needs per platform.
#
# Target triple selection:
#   * Launcher_RUST_TARGET (cache variable): explicit Rust triple passed to
#     `cargo build --target`. Set it when the Rust default host does not match
#     the C++ toolchain, e.g. MSYS2/MinGW: -DLauncher_RUST_TARGET=x86_64-pc-windows-gnu.
#   * On macOS, each CMAKE_OSX_ARCHITECTURES entry is mapped to a Rust triple
#     (arm64 -> aarch64-apple-darwin, x86_64 -> x86_64-apple-darwin); a
#     multi-architecture (universal, e.g. the macos_universal preset) build
#     compiles every slice and merges them with lipo. The extra targets must
#     be installed (rustup target add ...) — cargo fails with a clear error
#     if they are not.
#   * Otherwise the rustc host triple is used.
# =============================================================================

find_program(Launcher_CARGO cargo DOC "Path to the cargo executable")
find_program(Launcher_RUSTC rustc DOC "Path to the rustc executable")

if(NOT Launcher_CARGO OR NOT Launcher_RUSTC)
    message(FATAL_ERROR
        "The launcher contains Rust code (rust/pollymc-core) and cargo/rustc were not found on PATH.\n"
        "Install a Rust toolchain first:\n"
        "  - Linux:   https://rustup.rs, or your distribution's rustc + cargo packages\n"
        "  - Windows: MSYS2/UCRT64: 'pacman -S mingw-w64-ucrt-x86_64-rust'; MSVC: https://rustup.rs\n"
        "  - macOS:   https://rustup.rs, or 'brew install rust'\n"
        "  - Nix:    cargo and rustc are part of the package's nativeBuildInputs (nix/unwrapped.nix)")
endif()

# --- resolve the Rust target triple(s) to build -----------------------------
#
# Rust triples differ from CMake architecture names on macOS, and universal
# builds need one cargo target per slice. We always pass --target explicitly
# (even for a host build) so the artifact path is deterministic:
# ${CARGO_TARGET_DIR}/<triple>/<profile>/libpollymc_core.a
set(Launcher_RUST_TARGET "" CACHE STRING "Rust target triple for cargo build (empty = rustc host triple; e.g. x86_64-pc-windows-gnu for MSYS2 MinGW builds)")

set(_rust_targets "")
if(Launcher_RUST_TARGET)
    set(_rust_targets "${Launcher_RUST_TARGET}")
elseif(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(_osx_arches "${CMAKE_OSX_ARCHITECTURES}")
    list(REMOVE_DUPLICATES _osx_arches)
    foreach(_arch IN LISTS _osx_arches)
        if(_arch STREQUAL "arm64")
            list(APPEND _rust_targets aarch64-apple-darwin)
        elseif(_arch STREQUAL "x86_64")
            list(APPEND _rust_targets x86_64-apple-darwin)
        else()
            message(FATAL_ERROR
                "RustCore: no Rust target triple is known for CMAKE_OSX_ARCHITECTURES entry '${_arch}'. "
                "Set Launcher_RUST_TARGET to the matching Rust triple (or drop the architecture).")
        endif()
    endforeach()
endif()

# Fall back to the rustc host triple. `rustc -vV` prints e.g. "host: x86_64-unknown-linux-gnu".
if(NOT _rust_targets)
    execute_process(
        COMMAND "${Launcher_RUSTC}" -vV
        OUTPUT_VARIABLE _rustc_vv
        RESULT_VARIABLE _rustc_vv_result
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT _rustc_vv_result EQUAL 0)
        message(FATAL_ERROR "RustCore: failed to run '${Launcher_RUSTC} -vV' to determine the host triple.")
    endif()
    string(REGEX MATCH "host: ([^ \r\n]+)" _rust_host_match "${_rustc_vv}")
    if(NOT _rust_host_match)
        message(FATAL_ERROR "RustCore: could not parse the host triple from '${Launcher_RUSTC} -vV' output:\n${_rustc_vv}")
    endif()
    set(_rust_targets "${CMAKE_MATCH_1}")
endif()

list(REMOVE_DUPLICATES _rust_targets)

# rustc emits `<name>.lib` for *-msvc targets and `lib<name>.a` for everything
# else; mixed universal sets cannot happen (all slices are Apple/darwin).
set(_rust_lib_name "libpollymc_core.a")
foreach(_t IN LISTS _rust_targets)
    if(_t MATCHES "-msvc$")
        set(_rust_lib_name "pollymc_core.lib")
    endif()
endforeach()

# --- cargo invocation --------------------------------------------------------
#
# The custom target always runs (cargo is incremental, so this is cheap) and
# is part of ALL. `--profile $<IF:$<CONFIG:Debug>,dev,release>` maps the Debug
# configuration (or a Debug CMAKE_BUILD_TYPE) to cargo's dev profile and
# every other configuration to the release profile, for both single- and
# multi-config generators (an $<IF:> is used because an empty generator-
# expression result would become a bogus empty cargo argument).
# `--locked` enforces the committed Cargo.lock and — with the workspace being
# dependency-free — keeps offline builds (Nix) working.
#
# The per-profile artifacts are declared as BYPRODUCTS so build generators
# (Ninja) know that the imported library below is produced by this target;
# depending on the configuration, only the matching one is actually created.
set(Launcher_RUST_TARGET_DIR "${CMAKE_BINARY_DIR}/rust-core")

set(_rust_manifest "${CMAKE_CURRENT_LIST_DIR}/../rust/Cargo.toml")
get_filename_component(_rust_manifest "${_rust_manifest}" ABSOLUTE)
# Interface include paths of imported targets must be absolute.
set(_rust_include_dir "${CMAKE_CURRENT_LIST_DIR}/../rust/pollymc-core/include")
get_filename_component(_rust_include_dir "${_rust_include_dir}" ABSOLUTE)

set(_rust_target_args "")
foreach(_t IN LISTS _rust_targets)
    list(APPEND _rust_target_args "--target" "${_t}")
endforeach()

# Universal macOS builds: merge the per-slice static libraries into one fat
# archive per profile that the imported target below points at. Both profiles
# are built and merged unconditionally so the per-config import locations are
# always valid (cargo is incremental; the second profile costs a one-time
# compile).
list(LENGTH _rust_targets _rust_target_count)
set(_rust_universal FALSE)
if(_rust_target_count GREATER 1)
    if(NOT APPLE)
        message(FATAL_ERROR "RustCore: multiple Rust targets are only supported on macOS (CMAKE_OSX_ARCHITECTURES), got: ${_rust_targets}")
    endif()
    set(_rust_universal TRUE)
endif()

set(_rust_byproducts "")
foreach(_profile_dir debug release)
    if(_rust_universal)
        foreach(_t IN LISTS _rust_targets)
            list(APPEND _rust_byproducts "${Launcher_RUST_TARGET_DIR}/${_t}/${_profile_dir}/${_rust_lib_name}")
        endforeach()
        list(APPEND _rust_byproducts "${Launcher_RUST_TARGET_DIR}/universal/${_profile_dir}/${_rust_lib_name}")
    else()
        list(APPEND _rust_byproducts "${Launcher_RUST_TARGET_DIR}/${_rust_targets}/${_profile_dir}/${_rust_lib_name}")
    endif()
endforeach()

set(_rust_build_commands)
if(_rust_universal)
    # Both profiles are built so both import locations below are valid no
    # matter which configuration is being linked.
    list(APPEND _rust_build_commands
        COMMAND ${CMAKE_COMMAND} -E env
            "CARGO_TARGET_DIR=${Launcher_RUST_TARGET_DIR}"
            "${Launcher_CARGO}" build
            --manifest-path "${_rust_manifest}"
            --package pollymc-core
            --locked
            --profile dev
            ${_rust_target_args}
        COMMAND ${CMAKE_COMMAND} -E env
            "CARGO_TARGET_DIR=${Launcher_RUST_TARGET_DIR}"
            "${Launcher_CARGO}" build
            --manifest-path "${_rust_manifest}"
            --package pollymc-core
            --locked
            --profile release
            ${_rust_target_args}
    )
else()
    list(APPEND _rust_build_commands
        COMMAND ${CMAKE_COMMAND} -E env
            "CARGO_TARGET_DIR=${Launcher_RUST_TARGET_DIR}"
            "${Launcher_CARGO}" build
            --manifest-path "${_rust_manifest}"
            --package pollymc-core
            --locked
            --profile $<IF:$<CONFIG:Debug>,dev,release>
            ${_rust_target_args}
    )
endif()

add_custom_target(Launcher_rustcore_build ALL
    BYPRODUCTS ${_rust_byproducts}
    ${_rust_build_commands}
    COMMENT "Building pollymc-core (Rust)"
    VERBATIM
)

if(_rust_universal)
    find_program(Launcher_LIPO lipo REQUIRED)
    foreach(_profile_dir debug release)
        set(_rust_lipo_inputs "")
        foreach(_t IN LISTS _rust_targets)
            list(APPEND _rust_lipo_inputs "${Launcher_RUST_TARGET_DIR}/${_t}/${_profile_dir}/${_rust_lib_name}")
        endforeach()
        add_custom_command(TARGET Launcher_rustcore_build POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${Launcher_RUST_TARGET_DIR}/universal/${_profile_dir}"
            COMMAND "${Launcher_LIPO}" -create -output
                "${Launcher_RUST_TARGET_DIR}/universal/${_profile_dir}/${_rust_lib_name}"
                ${_rust_lipo_inputs}
            COMMENT "Merging universal pollymc-core (${_profile_dir})"
            VERBATIM
        )
    endforeach()
    set(_rust_lib_dir "${Launcher_RUST_TARGET_DIR}/universal")
else()
    # Single target: cargo puts host builds in <target>/<profile> as well
    # because --target is always passed above.
    set(_rust_lib_dir "${Launcher_RUST_TARGET_DIR}/${_rust_targets}")
endif()

# --- the imported target -----------------------------------------------------

add_library(Launcher_rustcore STATIC IMPORTED GLOBAL)
set_target_properties(Launcher_rustcore PROPERTIES
    # Default (single-config non-Debug, and multi-config fallback):
    IMPORTED_LOCATION "${_rust_lib_dir}/release/${_rust_lib_name}"
    # Debug configuration (single-config with CMAKE_BUILD_TYPE=Debug, or the
    # Debug slice of a multi-config generator):
    IMPORTED_LOCATION_DEBUG "${_rust_lib_dir}/debug/${_rust_lib_name}"
    INTERFACE_INCLUDE_DIRECTORIES "${_rust_include_dir}"
)

# Make sure the Rust library is (re)built before anything links it.
add_dependencies(Launcher_rustcore Launcher_rustcore_build)

# System libraries the Rust standard library pulls in when statically linked.
# These must be linked by the final binary; exposing them as INTERFACE keeps
# consumers (currently libraries/murmur2) from having to know about them.
if(WIN32)
    target_link_libraries(Launcher_rustcore INTERFACE ws2_32 userenv bcrypt ntdll advapi32)
elseif(APPLE)
    # Nothing extra on macOS.
else()
    target_link_libraries(Launcher_rustcore INTERFACE pthread dl m)
endif()
