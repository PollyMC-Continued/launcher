//! Native Rust core of PollyMC-Continued.
//!
//! This crate is compiled into a C static library by `cmake/RustCore.cmake`
//! (CMake target `Launcher_rustcore`) and linked into the launcher; the C ABI
//! is declared in `include/pollymc_core.h`.
//!
//! FFI rules for this crate:
//!
//! * No Qt types at the boundary. Cross into C/C++ only with C-compatible
//!   types: pointers + lengths, opaque handles, and callbacks that take a
//!   `void *user`.
//! * No panic and no allocation failure may unwind across the FFI boundary:
//!   FFI entry points are wrapped in [`std::panic::catch_unwind`], and the
//!   build profiles abort on panic on top of that (see the workspace
//!   `Cargo.toml`).
//! * Every exported symbol is prefixed `pmc_` and documented for ownership.
//!
//! Modules replace C++ modules one porting phase at a time; each module's
//! documentation names the C++ file it replaces.

pub mod gzip;
pub mod modmeta;
pub mod murmur2;
pub mod nbt;
pub mod tar;
pub mod versions;
pub mod zip;
