//! MurmurHash2, CurseForge-fingerprint variant.
//!
//! This is a bit-for-bit port of the former C++ implementation in
//! `libraries/murmur2/src/MurmurHash2.cpp` (git history), which that file now
//! wraps through the FFI below. The C++ algorithm in turn derived from Austin
//! Appleby's public-domain MurmurHash2, modified to hash streams
//! incrementally.
//!
//! Ported quirks that are load-bearing for CurseForge fingerprinting:
//!
//! * The seed is fixed to 1 (`h = 1 ^ size`).
//! * Hashing is two-pass: the first pass only counts the bytes that survive
//!   the filter, the second pass mixes. Filtered-out bytes contribute neither
//!   to the length nor to the data.
//! * The length is a 32-bit counter and wraps modulo 2^32 (all arithmetic
//!   below uses wrapping semantics, matching C++ unsigned overflow).
//! * Blocks are mixed through a 4-byte staging buffer exactly where the C++
//!   code called `FourBytes_MurmurHash2`, including the unconditional final
//!   call in [`Murmur2Incremental::finish`].
//!
//! The C ABI is declared in `include/pollymc_core.h`; keep both sides in
//! sync.

use std::os::raw::{c_char, c_int, c_void};
use std::panic::{self, AssertUnwindSafe};

// 'm' and 'r' are mixing constants generated offline by Austin Appleby.
// They're not really 'magic', they just happen to work well.
const M: u32 = 0x5bd1_e995;
const R: u32 = 24;

/// Incremental Murmur2 state.
///
/// Mirrors the C++ `Murmur2::IncrementalHashInfo` plus the 4-byte staging
/// buffer (`data[4]`/`index`) that the old `Murmur2::hash()` kept as locals.
/// Create it with [`Murmur2Incremental::new`] once the total (unfiltered)
/// length is known, push every surviving byte, then call
/// [`Murmur2Incremental::finish`].
#[derive(Clone, Debug)]
pub struct Murmur2Incremental {
    h: u32,
    /// Remaining unfiltered length; a 32-bit wrapping counter in the C++ code.
    len: u32,
    data: [u8; 4],
    index: usize,
}

impl Murmur2Incremental {
    /// Create state for a stream of `total_len` unfiltered bytes, seeding with
    /// the fixed CurseForge seed of 1 (`h = 1 ^ total_len`).
    pub fn new(total_len: u32) -> Self {
        Murmur2Incremental { h: 1 ^ total_len, len: total_len, data: [0; 4], index: 0 }
    }

    /// Feed one unfiltered byte, mixing a 4-byte block whenever the staging
    /// buffer is full — exactly like the inner loop of the old `hash()`.
    pub fn push(&mut self, byte: u8) {
        self.data[self.index] = byte;
        self.index = (self.index + 1) % 4;

        // Mix 4 bytes at a time into the hash.
        if self.index == 0 {
            four_bytes_murmur2(&self.data, &mut self.h, &mut self.len);
        }
    }

    /// Apply the final mix (the unconditional last `FourBytes_MurmurHash2`
    /// call of the old `hash()`) and return the 32-bit hash.
    pub fn finish(mut self) -> u32 {
        four_bytes_murmur2(&self.data, &mut self.h, &mut self.len);
        self.h
    }
}

/// Port of `Murmur2::FourBytes_MurmurHash2`.
///
/// With `len >= 4` this is the regular block mix; otherwise it performs the
/// tail mix and the final avalanche, and resets `len` to 0. `h` and `len` form
/// the old `IncrementalHashInfo`. This is `pub` because it is part of the
/// algorithm's public surface (and of the differential tests).
pub fn four_bytes_murmur2(data: &[u8; 4], h: &mut u32, len: &mut u32) {
    if *len >= 4 {
        // Not the final mix. The C++ code loaded the block with a
        // `reinterpret_cast<const uint32_t*>`, i.e. a little-endian load on
        // every platform the launcher ships on (x86, x86_64, arm64, all LE).
        let mut k = u32::from_le_bytes(*data);

        k = k.wrapping_mul(M);
        k ^= k >> R;
        k = k.wrapping_mul(M);

        *h = h.wrapping_mul(M);
        *h ^= k;

        *len -= 4;
    } else {
        // The final mix: handle the last few bytes. The C++ `switch` fell
        // through from case 3 to case 1, so replicate that with cascading
        // conditions on the length.
        if *len >= 3 {
            *h ^= u32::from(data[2]) << 16;
        }
        if *len >= 2 {
            *h ^= u32::from(data[1]) << 8;
        }
        if *len >= 1 {
            *h ^= u32::from(data[0]);
            *h = h.wrapping_mul(M);
        }

        // Do a few final mixes of the hash to ensure the last few bytes are
        // well-incorporated.
        *h ^= *h >> 13;
        *h = h.wrapping_mul(M);
        *h ^= *h >> 15;

        *len = 0;
    }
}

/// Byte source abstraction mirroring `Murmur2::Reader` (see
/// `libraries/murmur2/src/MurmurHash2.h`).
pub trait ByteSource {
    /// Read up to `buf.len()` bytes into `buf`, returning how many were
    /// filled (0 means "nothing read"). Mirrors `Reader::read`.
    fn read(&mut self, buf: &mut [u8]) -> usize;
    /// Whether the source is exhausted. Mirrors `Reader::eof`.
    fn at_end(&mut self) -> bool;
    /// Rewind to the beginning. Mirrors `Reader::goToBeginning`.
    fn restart(&mut self);
}

/// Bit-for-bit port of the old `Murmur2::hash()`: hash everything that can be
/// read from `source`, excluding the bytes for which `filtered_out` returns
/// `true`.
///
/// The stream is read twice, just like the C++ code did: once to count the
/// unfiltered length (so the initial hash value can be seeded), and once to
/// mix. `buffer_size` is the read chunk size (the C++ default was 4 MiB); it
/// must be non-zero — with 0 this loops forever, exactly like the original.
pub fn hash_source<S: ByteSource>(
    source: &mut S,
    buffer_size: usize,
    filtered_out: &mut dyn FnMut(u8) -> bool,
) -> u32 {
    let mut buffer = vec![0u8; buffer_size];

    // We need the size without the filtered out characters before actually
    // calculating the hash, to set up the initial value of the hash.
    let mut size: u32 = 0;
    loop {
        let read = source.read(&mut buffer).min(buffer.len());
        for &byte in &buffer[..read] {
            if !filtered_out(byte) {
                size = size.wrapping_add(1);
            }
        }
        if source.at_end() {
            break;
        }
    }

    source.restart();

    // This forces a seed of 1.
    let mut incremental = Murmur2Incremental::new(size);
    loop {
        let read = source.read(&mut buffer).min(buffer.len());
        for &byte in &buffer[..read] {
            if !filtered_out(byte) {
                incremental.push(byte);
            }
        }
        if source.at_end() {
            break;
        }
    }

    incremental.finish()
}

// ---------------------------------------------------------------------------
// C ABI (declared in include/pollymc_core.h)
// ---------------------------------------------------------------------------

/// Mirrors `struct pmc_murmur2_reader` from the public header.
///
/// The fields are `pub` so Rust-side callers (in particular the tests) can
/// construct one without going through C.
#[repr(C)]
pub struct PmcMurmur2Reader {
    pub read: Option<extern "C" fn(user: *mut c_void, buf: *mut c_char, n: c_int) -> c_int>,
    pub eof: Option<extern "C" fn(user: *mut c_void) -> bool>,
    pub reset: Option<extern "C" fn(user: *mut c_void)>,
    pub user: *mut c_void,
}

/// [`ByteSource`] adapter that forwards to the C callbacks of a
/// [`PmcMurmur2Reader`].
struct FfiSource {
    read: extern "C" fn(user: *mut c_void, buf: *mut c_char, n: c_int) -> c_int,
    eof: extern "C" fn(user: *mut c_void) -> bool,
    reset: extern "C" fn(user: *mut c_void),
    user: *mut c_void,
}

impl ByteSource for FfiSource {
    fn read(&mut self, buf: &mut [u8]) -> usize {
        // The C++ `Reader::read(char*, int)` takes an int; the old code
        // converted the size_t buffer size implicitly. Cap at INT_MAX so a
        // nonsensically huge buffer stays representable.
        let n = buf.len().min(c_int::MAX as usize) as c_int;
        let got = (self.read)(self.user, buf.as_mut_ptr() as *mut c_char, n);
        if got <= 0 {
            // Nothing was read (including read errors — the C++ loop skipped
            // those too, with `for (int i = 0; i < read; i++)`).
            0
        } else {
            // A reader claiming more than `n` bytes is broken; do not let it
            // read out of bounds.
            (got as usize).min(buf.len())
        }
    }

    fn at_end(&mut self) -> bool {
        (self.eof)(self.user)
    }

    fn restart(&mut self) {
        (self.reset)(self.user)
    }
}

/// Streamed Murmur2 hash (CurseForge fingerprint variant, seed 1) — see
/// `include/pollymc_core.h` for the full contract.
///
/// Safety: this is a C ABI entry point; it never panics into the caller
/// (panics are caught, or abort via the crate's `panic = "abort"` profiles)
/// and returns 0 for every invalid argument.
#[no_mangle]
pub extern "C" fn pmc_murmur2_hash(
    reader: *const PmcMurmur2Reader,
    buffer_size: usize,
    filter: Option<extern "C" fn(user: *mut c_void, byte: c_char) -> bool>,
    filter_user: *mut c_void,
) -> u32 {
    // Keep every failure mode on this side of the FFI boundary.
    panic::catch_unwind(AssertUnwindSafe(|| {
        if reader.is_null() {
            return 0;
        }
        // SAFETY: the caller guarantees that `reader` points to a valid
        // `pmc_murmur2_reader` for the duration of this call (C contract).
        let reader = unsafe { &*reader };
        let (read, eof, reset) = match (reader.read, reader.eof, reader.reset) {
            (Some(read), Some(eof), Some(reset)) => (read, eof, reset),
            // A missing callback is a programming error on the caller side;
            // report it instead of dereferencing NULL.
            _ => return 0,
        };

        let mut source = FfiSource { read, eof, reset, user: reader.user };
        let filter = filter.map(|f| (f, filter_user));
        let mut filtered_out = |byte: u8| match filter {
            Some((f, user)) => f(user, byte as c_char),
            None => false,
        };
        hash_source(&mut source, buffer_size, &mut filtered_out)
    }))
    .unwrap_or(0)
}
