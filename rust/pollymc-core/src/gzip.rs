//! GZip compression, replacing the zlib core of `launcher/GZip.cpp`.
//!
//! This is a port of the *semantics* of the three zlib loops in that file,
//! not of their exact output:
//!
//! * `GZip::unzip()` used `inflateInit2(windowBits = 16 + MAX_WBITS)`, which
//!   makes zlib expect a gzip wrapper and decode exactly **one** member of a
//!   (possibly multi-member) gzip stream, validating the member's CRC32 and
//!   ISIZE trailer. Multi-member files therefore yield only the first
//!   member's data, trailing garbage is ignored, and truncated or corrupt
//!   input is an error. [`inflate_first_member`] replicates that, on top of
//!   `flate2::read::GzDecoder`, which also stops after one member (this is
//!   documented flate2 behaviour and pinned by the tests in
//!   `tests/gzip_integration.rs`).
//! * `GZip::zip()` used `deflateInit2(..., 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY)`
//!   with `Z_DEFAULT_COMPRESSION` (level 6). [`deflate`] produces a single
//!   valid gzip member at the same level 6. The bytes are *not* guaranteed to
//!   be identical to zlib's (different deflate implementation); they only
//!   have to be a valid gzip stream that zlib/gzip/Minecraft can read and
//!   that round-trips losslessly - which the tests verify.
//! * `GZip::readGzFileByBlocks()` (`inf()` in the old file) streamed a QFile
//!   through the callback in 16 KiB blocks, stopping after the first member,
//!   and translated the zlib return code into a UI string. [`inflate_file_by_blocks`]
//!   streams a file the same way and returns the *same numeric codes* zlib
//!   used, so the existing `zerr()` translation in GZip.cpp keeps working
//!   unchanged (see `pmc_gzip_inflate_file_by_blocks` in the header).
//!
//! The C ABI is declared in `include/pollymc_core.h`; keep both sides in
//! sync.

use std::fs::File;
use std::io::Read;
use std::os::raw::{c_char, c_int};
use std::panic::{self, AssertUnwindSafe};
use std::path::Path;

use flate2::read::GzDecoder;
use flate2::Compression;
use flate2::write::GzEncoder;

/// Block size used by [`inflate_file_by_blocks`], matching the `CHUNK` of
/// the old `inf()` (GZip.cpp:144).
const BLOCK: usize = 16384;

// ---------------------------------------------------------------------------
// Rust API
// ---------------------------------------------------------------------------

/// Decompress the first gzip member of `data`.
///
/// Mirrors `GZip::unzip` (GZip.cpp:42): empty input yields empty output,
/// only the first member of a multi-member stream is returned, trailing
/// bytes after the first member are ignored, and truncated or corrupt
/// input (bad header, bad deflate stream, CRC32/ISIZE mismatch) is an
/// error.
pub fn inflate_first_member(data: &[u8]) -> Result<Vec<u8>, std::io::Error> {
    if data.is_empty() {
        return Ok(Vec::new());
    }
    let mut decoder = GzDecoder::new(data);
    let mut out = Vec::new();
    decoder.read_to_end(&mut out)?;
    Ok(out)
}

/// Compress `data` into a single gzip member at zlib's default level (6),
/// mirroring `GZip::zip` (GZip.cpp:93). `GZip::zip`'s empty-input special
/// case stays in the C++ wrapper; compressing empty input here would
/// produce a valid 20-byte empty gzip member, which is *not* what the old
/// code returned.
pub fn deflate(data: &[u8]) -> Result<Vec<u8>, std::io::Error> {
    let mut encoder = GzEncoder::new(Vec::new(), Compression::default());
    std::io::Write::write_all(&mut encoder, data)?;
    encoder.finish()
}

/// A reader that remembers whether *its own* reads failed, so that the
/// caller can tell "the .gz file could not be read" (`Z_ERRNO`) apart from
/// "the decompressed data is bad" (`Z_DATA_ERROR`) - the old `inf()` got
/// that distinction for free because it called `QFile::read` itself.
struct TaggedReader<R: Read> {
    inner: R,
    io_failed: bool,
}

impl<R: Read> Read for TaggedReader<R> {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        match self.inner.read(buf) {
            Ok(n) => Ok(n),
            Err(e) => {
                self.io_failed = true;
                Err(e)
            }
            }
    }
}

/// Status codes returned by [`inflate_file_by_blocks`].
///
/// The values deliberately equal the public zlib constants used by the old
/// `GZip::readGzFileByBlocks()` (`Z_OK`, `Z_ERRNO`, `Z_DATA_ERROR`,
/// `Z_MEM_ERROR`), so GZip.cpp's `zerr()` switch keeps matching without
/// changes. Only these four are reachable from the old `inf()` loop.
pub mod status {
    use std::os::raw::c_int;

    pub const OK: c_int = 0; // Z_OK
    pub const ERRNO: c_int = -1; // Z_ERRNO (file open/read failed)
    pub const DATA_ERROR: c_int = -3; // Z_DATA_ERROR (not gzip / corrupt / truncated)
    pub const MEM_ERROR: c_int = -4; // Z_MEM_ERROR
}

/// Stream-decompress the first gzip member of the file at `path`, handing
/// every produced block to `block`.
///
/// Mirrors `inf()` (GZip.cpp:142):
///
/// * if `block` returns false the whole call reports success (`Z_OK`) even
///   though the member was not consumed to its end - the old loop did the
///   same and the caller (OtherLogsPage) treats it as "user said stop";
/// * only the first gzip member is decoded; trailing data is ignored and
///   the call reports success;
/// * a file that ends in the middle of the member reports `DATA_ERROR`
///   ("invalid or incomplete deflate data");
/// * a file that cannot be opened or read reports `ERRNO` ("error handling
///   file").
pub fn inflate_file_by_blocks<F>(path: &Path, mut block: F) -> c_int
where
    F: FnMut(&[u8]) -> bool,
{
    let file = match File::open(path) {
        Ok(f) => f,
        Err(_) => return status::ERRNO,
    };
    let mut source = TaggedReader { inner: file, io_failed: false };
    let mut decoder = GzDecoder::new(&mut source);
    let mut buf = [0u8; BLOCK];
    loop {
        match decoder.read(&mut buf) {
            Ok(0) => {
                // End of the first member: success, exactly like the old
                // loop exiting on Z_STREAM_END.
                return status::OK;
            }
            Ok(n) => {
                if !block(&buf[..n]) {
                    return status::OK;
                }
            }
            Err(_) => {
                return if source.io_failed { status::ERRNO } else { status::DATA_ERROR };
            }
        }
    }
}

// ---------------------------------------------------------------------------
// C ABI (declared in include/pollymc_core.h)
// ---------------------------------------------------------------------------

/// Mirrors `struct pmc_buffer`. Owned by the caller; free with
/// [`pmc_buffer_free`]. `data` is never NULL for a non-NULL buffer, even
/// when `len == 0`.
pub struct PmcBuffer {
    pub data: *mut u8,
    pub len: usize,
}

pub(crate) fn into_pmc_buffer(v: Vec<u8>) -> *mut PmcBuffer {
    // Shrink to fit so the caller frees exactly what was produced, then
    // hand the allocation over. `into_boxed_slice` is fine for len 0 too.
    let s = v.into_boxed_slice();
    let len = s.len();
    let data = Box::into_raw(s) as *mut u8;
    Box::into_raw(Box::new(PmcBuffer { data, len }))
}

/// Frees a buffer returned by this header. NULL is allowed.
///
/// Safety: C ABI entry point; takes ownership of `buf` (must come from this
/// crate and must not be freed twice).
#[no_mangle]
pub unsafe extern "C" fn pmc_buffer_free(buf: *mut PmcBuffer) {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if buf.is_null() {
            return;
        }
        // SAFETY: the contract of every function returning pmc_buffer* is
        // that the caller passes it back here exactly once.
        let b = Box::from_raw(buf);
        // SAFETY: data was created from a boxed slice of length len.
        drop(unsafe { Vec::from_raw_parts(b.data, b.len, b.len) });
    }))
    .unwrap_or(());
}

/// `GZip::unzip` core: inflate the first gzip member of `data`.
///
/// Returns NULL on failure (corrupt/truncated input), exactly like the old
/// function returning false. The result must be freed with
/// [`pmc_buffer_free`].
///
/// Safety: C ABI entry point; `data` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_gzip_inflate(data: *const u8, len: usize) -> *mut PmcBuffer {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if data.is_null() {
            // NULL with len 0 means empty input; NULL with a length is
            // rejected without touching the pointer (from_raw_parts must
            // never see null).
            if len != 0 {
                return std::ptr::null_mut();
            }
        }
        // SAFETY: caller guarantees `data` points to `len` readable bytes.
        let input = unsafe { std::slice::from_raw_parts(data, len) };
        match inflate_first_member(input) {
            Ok(out) => into_pmc_buffer(out),
            Err(_) => std::ptr::null_mut(),
        }
    }))
    .unwrap_or(std::ptr::null_mut())
}

/// `GZip::zip` core: deflate `data` into one gzip member (level 6).
///
/// Returns NULL on failure. The result must be freed with
/// [`pmc_buffer_free`].
///
/// Safety: C ABI entry point; `data` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_gzip_deflate(data: *const u8, len: usize) -> *mut PmcBuffer {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if data.is_null() {
            // NULL with len 0 means empty input; NULL with a length is
            // rejected without touching the pointer (from_raw_parts must
            // never see null).
            if len != 0 {
                return std::ptr::null_mut();
            }
        }
        // SAFETY: caller guarantees `data` points to `len` readable bytes.
        let input = unsafe { std::slice::from_raw_parts(data, len) };
        match deflate(input) {
            Ok(out) => into_pmc_buffer(out),
            Err(_) => std::ptr::null_mut(),
        }
    }))
    .unwrap_or(std::ptr::null_mut())
}

/// Mirrors `pmc_gzip_block_fn` from the public header.
type BlockFn = unsafe extern "C" fn(user: *mut std::ffi::c_void, data: *const u8, len: usize) -> bool;

/// `GZip::readGzFileByBlocks` core: stream the first gzip member of the
/// file at `path` through `block` in 16 KiB chunks.
///
/// Returns one of the [`status`] codes (numerically equal to the zlib
/// codes the old implementation returned, so the existing `zerr()` in
/// GZip.cpp still translates them).
///
/// Safety: C ABI entry point; `path` is borrowed for the call only and
/// `block` is only called during this call.
#[no_mangle]
pub unsafe extern "C" fn pmc_gzip_inflate_file_by_blocks(
    path: *const c_char,
    path_len: usize,
    user: *mut std::ffi::c_void,
    block: Option<BlockFn>,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if path.is_null() || block.is_none() {
            return status::DATA_ERROR;
        }
        let block = block.unwrap();
        // SAFETY: caller guarantees `path` points to `path_len` readable
        // bytes. The FFI passes UTF-8 with an explicit length and no NUL
        // terminator; a path with an interior NUL simply fails to open.
        let bytes = unsafe { std::slice::from_raw_parts(path as *const u8, path_len) };
        let s = match std::str::from_utf8(bytes) {
            Ok(s) => s,
            Err(_) => return status::ERRNO,
        };
        inflate_file_by_blocks(Path::new(s), |chunk: &[u8]| {
            // SAFETY: the callback contract mirrors the C++ one: data is
            // only valid for the duration of the callback.
            block(user, chunk.as_ptr(), chunk.len())
        })
    }))
    .unwrap_or(status::MEM_ERROR)
}
