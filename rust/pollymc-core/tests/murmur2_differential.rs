//! Differential tests for the murmur2 port.
//!
//! The `VECTORS` table at the bottom was produced by compiling the ORIGINAL
//! pre-Rust C++ implementation (`tests/reference/MurmurHash2.cpp`, a frozen
//! copy of the old `libraries/murmur2/src/MurmurHash2.cpp`) together with
//! `tests/reference/generate_vectors.cpp`, and capturing its output. See
//! `tests/reference/README.md` for the exact reproduction steps.
//!
//! Every vector is checked through both the pure-Rust core ([`hash_source`])
//! and the C ABI ([`pmc_murmur2_hash`]) — the latter with the same kind of
//! reader/filter callbacks that the C++ wrapper installs, so the tests cover
//! the whole FFI stack.

use std::os::raw::{c_char, c_int, c_void};

use pollymc_core::murmur2::{hash_source, pmc_murmur2_hash, ByteSource, PmcMurmur2Reader};

/// Byte patterns, shared with tests/reference/generate_vectors.cpp.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Pattern {
    /// Position-mixed pseudo-random bytes.
    Rand,
    /// Cycle that contains all four CurseForge-filtered bytes (9, 10, 13, 32).
    WhitespaceMix,
}

/// Must stay in sync with `byte_at()` in tests/reference/generate_vectors.cpp.
fn byte_at(pattern: Pattern, pos: u64) -> u8 {
    match pattern {
        Pattern::Rand => {
            // Unsigned 64-bit arithmetic with wrapping, exactly like the C++
            // generator (this overflows u64 for pos > 1, hence wrapping_mul).
            let mut x = pos.wrapping_mul(0x9E37_79B9_7F4A_7C15);
            x ^= x >> 29;
            (x >> 32) as u8
        }
        Pattern::WhitespaceMix => {
            const CYCLE: [u8; 12] = [65, 9, 66, 10, 67, 13, 68, 32, 69, 70, 71, 72];
            CYCLE[(pos % CYCLE.len() as u64) as usize]
        }
    }
}

/// The CurseForge filter (HashUtils.cpp: tab, lf, cr, space).
const CF_FILTERED: [u8; 4] = [9, 10, 13, 32];

/// Reader mirroring `LcgReader` from tests/reference/generate_vectors.cpp:
/// `byte_at` depends only on the position, so rewinding is trivial.
struct TestReader {
    pattern: Pattern,
    len: u64,
    pos: u64,
}

impl TestReader {
    fn new(pattern: Pattern, len: u64) -> Self {
        TestReader { pattern, len, pos: 0 }
    }
}

impl ByteSource for TestReader {
    fn read(&mut self, buf: &mut [u8]) -> usize {
        let avail = self.len.saturating_sub(self.pos);
        let take = avail.min(buf.len() as u64) as usize;
        for i in 0..take {
            buf[i] = byte_at(self.pattern, self.pos + i as u64);
        }
        self.pos += take as u64;
        take
    }

    fn at_end(&mut self) -> bool {
        self.pos >= self.len
    }

    fn restart(&mut self) {
        self.pos = 0;
    }
}

// --- C ABI side: the same reader + filter, behind extern "C" callbacks ---

extern "C" fn ffi_read(user: *mut c_void, buf: *mut c_char, n: c_int) -> c_int {
    let reader = unsafe { &mut *(user as *mut TestReader) };
    if n <= 0 {
        return 0;
    }
    let avail = reader.len.saturating_sub(reader.pos);
    let take = avail.min(n as u64) as usize;
    unsafe {
        let out = std::slice::from_raw_parts_mut(buf as *mut u8, take);
        for (i, slot) in out.iter_mut().enumerate() {
            *slot = byte_at(reader.pattern, reader.pos + i as u64);
        }
    }
    reader.pos += take as u64;
    take as c_int
}

extern "C" fn ffi_eof(user: *mut c_void) -> bool {
    let reader = unsafe { &mut *(user as *mut TestReader) };
    reader.pos >= reader.len
}

extern "C" fn ffi_reset(user: *mut c_void) {
    let reader = unsafe { &mut *(user as *mut TestReader) };
    reader.pos = 0;
}

extern "C" fn ffi_cf_filter(_user: *mut c_void, byte: c_char) -> bool {
    CF_FILTERED.contains(&(byte as u8))
}

/// Differential check of the pure-Rust core against the original C++.
#[test]
fn rust_core_matches_original_cxx() {
    for v in VECTORS {
        let mut reader = TestReader::new(v.pattern, v.len);
        let mut filter = |byte: u8| v.filtered && CF_FILTERED.contains(&byte);
        let hash = hash_source(&mut reader, v.buffer_size, &mut filter);
        assert_eq!(
            hash,
            v.expected,
            "pure-Rust hash mismatch: pattern={:?} len={} filtered={} buffer_size={}",
            v.pattern,
            v.len,
            v.filtered,
            v.buffer_size
        );
    }
}

/// Differential check of the whole C ABI (callbacks + catch_unwind + filter
/// trampoline) against the original C++.
#[test]
fn c_abi_matches_original_cxx() {
    for v in VECTORS {
        let mut reader = TestReader::new(v.pattern, v.len);
        let ffi_reader = PmcMurmur2Reader {
            read: Some(ffi_read),
            eof: Some(ffi_eof),
            reset: Some(ffi_reset),
            user: &mut reader as *mut TestReader as *mut c_void,
        };
        let filter = if v.filtered { Some(ffi_cf_filter as extern "C" fn(*mut c_void, c_char) -> bool) } else { None };
        let hash = pmc_murmur2_hash(&ffi_reader, v.buffer_size, filter, std::ptr::null_mut());
        assert_eq!(
            hash,
            v.expected,
            "C ABI hash mismatch: pattern={:?} len={} filtered={} buffer_size={}",
            v.pattern,
            v.len,
            v.filtered,
            v.buffer_size
        );
    }
}

/// A NULL filter must behave like "keep every byte" (the C++ default
/// argument).
#[test]
fn c_abi_null_filter_keeps_everything() {
    let with_filter = {
        let mut reader = TestReader::new(Pattern::Rand, 12345);
        hash_source(&mut reader, 4096, &mut |_| false)
    };
    let via_null = {
        let mut reader = TestReader::new(Pattern::Rand, 12345);
        let ffi_reader = PmcMurmur2Reader {
            read: Some(ffi_read),
            eof: Some(ffi_eof),
            reset: Some(ffi_reset),
            user: &mut reader as *mut TestReader as *mut c_void,
        };
        pmc_murmur2_hash(&ffi_reader, 4096, None, std::ptr::null_mut())
    };
    assert_eq!(with_filter, via_null);
}

/// Invalid arguments must return 0 instead of dereferencing NULL — both for
/// the whole reader struct and for missing callbacks.
#[test]
fn c_abi_null_checks() {
    assert_eq!(pmc_murmur2_hash(std::ptr::null(), 4096, None, std::ptr::null_mut()), 0);

    let mut reader = TestReader::new(Pattern::Rand, 16);
    let user = &mut reader as *mut TestReader as *mut c_void;
    let base = |read, eof, reset| PmcMurmur2Reader { read, eof, reset, user };
    assert_eq!(
        pmc_murmur2_hash(&base(None, Some(ffi_eof), Some(ffi_reset)), 4096, None, std::ptr::null_mut()),
        0
    );
    assert_eq!(
        pmc_murmur2_hash(&base(Some(ffi_read), None, Some(ffi_reset)), 4096, None, std::ptr::null_mut()),
        0
    );
    assert_eq!(
        pmc_murmur2_hash(&base(Some(ffi_read), Some(ffi_eof), None), 4096, None, std::ptr::null_mut()),
        0
    );
}

/// Quirk test: an input consisting only of filtered bytes hashes exactly like
/// the empty input (0x5bd15e36 is the C++-generated empty-input vector above).
#[test]
fn filtered_only_input_hashes_like_empty() {
    let only_filtered = {
        let data: Vec<u8> = [9u8, 10, 13, 32].iter().copied().cycle().take(1000).collect();
        let mut reader = SliceReader { data: &data, pos: 0 };
        hash_source(&mut reader, 4096, &mut |b| CF_FILTERED.contains(&b))
    };
    assert_eq!(only_filtered, 0x5bd15e36);
}

/// Minimal borrowed-slice source for targeted tests.
struct SliceReader<'a> {
    data: &'a [u8],
    pos: usize,
}

impl<'a> ByteSource for SliceReader<'a> {
    fn read(&mut self, buf: &mut [u8]) -> usize {
        let take = (self.data.len() - self.pos).min(buf.len());
        buf[..take].copy_from_slice(&self.data[self.pos..self.pos + take]);
        self.pos += take;
        take
    }
    fn at_end(&mut self) -> bool {
        self.pos >= self.data.len()
    }
    fn restart(&mut self) {
        self.pos = 0;
    }
}

/// One differential test case: hash the first `len` bytes of `pattern`
/// through a `buffer_size` chunk, with or without the CurseForge filter,
/// expecting `expected` (generated by the original C++ code).
struct Vector {
    pattern: Pattern,
    len: u64,
    filtered: bool,
    buffer_size: usize,
    expected: u32,
}

const VECTORS: &[Vector] = &[
    Vector { pattern: Pattern::Rand, len: 0, filtered: false, buffer_size: 4194304, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::Rand, len: 0, filtered: false, buffer_size: 4096, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::Rand, len: 0, filtered: false, buffer_size: 7, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::Rand, len: 0, filtered: false, buffer_size: 1, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::Rand, len: 0, filtered: true, buffer_size: 4194304, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::Rand, len: 0, filtered: true, buffer_size: 4096, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::Rand, len: 0, filtered: true, buffer_size: 7, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::Rand, len: 0, filtered: true, buffer_size: 1, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::Rand, len: 1, filtered: false, buffer_size: 4194304, expected: 0x00000000 },
    Vector { pattern: Pattern::Rand, len: 1, filtered: false, buffer_size: 4096, expected: 0x00000000 },
    Vector { pattern: Pattern::Rand, len: 1, filtered: false, buffer_size: 7, expected: 0x00000000 },
    Vector { pattern: Pattern::Rand, len: 1, filtered: false, buffer_size: 1, expected: 0x00000000 },
    Vector { pattern: Pattern::Rand, len: 2, filtered: false, buffer_size: 4194304, expected: 0x16eed05f },
    Vector { pattern: Pattern::Rand, len: 2, filtered: false, buffer_size: 4096, expected: 0x16eed05f },
    Vector { pattern: Pattern::Rand, len: 2, filtered: false, buffer_size: 7, expected: 0x16eed05f },
    Vector { pattern: Pattern::Rand, len: 2, filtered: false, buffer_size: 1, expected: 0x16eed05f },
    Vector { pattern: Pattern::Rand, len: 3, filtered: false, buffer_size: 4194304, expected: 0xf803b250 },
    Vector { pattern: Pattern::Rand, len: 3, filtered: false, buffer_size: 4096, expected: 0xf803b250 },
    Vector { pattern: Pattern::Rand, len: 3, filtered: false, buffer_size: 7, expected: 0xf803b250 },
    Vector { pattern: Pattern::Rand, len: 3, filtered: false, buffer_size: 1, expected: 0xf803b250 },
    Vector { pattern: Pattern::Rand, len: 4, filtered: false, buffer_size: 4194304, expected: 0xd3f8ef0c },
    Vector { pattern: Pattern::Rand, len: 4, filtered: false, buffer_size: 4096, expected: 0xd3f8ef0c },
    Vector { pattern: Pattern::Rand, len: 4, filtered: false, buffer_size: 7, expected: 0xd3f8ef0c },
    Vector { pattern: Pattern::Rand, len: 4, filtered: false, buffer_size: 1, expected: 0xd3f8ef0c },
    Vector { pattern: Pattern::Rand, len: 5, filtered: false, buffer_size: 4194304, expected: 0x5f778746 },
    Vector { pattern: Pattern::Rand, len: 5, filtered: false, buffer_size: 4096, expected: 0x5f778746 },
    Vector { pattern: Pattern::Rand, len: 5, filtered: false, buffer_size: 7, expected: 0x5f778746 },
    Vector { pattern: Pattern::Rand, len: 5, filtered: false, buffer_size: 1, expected: 0x5f778746 },
    Vector { pattern: Pattern::Rand, len: 6, filtered: false, buffer_size: 4194304, expected: 0x3160a79a },
    Vector { pattern: Pattern::Rand, len: 6, filtered: false, buffer_size: 4096, expected: 0x3160a79a },
    Vector { pattern: Pattern::Rand, len: 6, filtered: false, buffer_size: 7, expected: 0x3160a79a },
    Vector { pattern: Pattern::Rand, len: 6, filtered: false, buffer_size: 1, expected: 0x3160a79a },
    Vector { pattern: Pattern::Rand, len: 7, filtered: false, buffer_size: 4194304, expected: 0x02c9908d },
    Vector { pattern: Pattern::Rand, len: 7, filtered: false, buffer_size: 4096, expected: 0x02c9908d },
    Vector { pattern: Pattern::Rand, len: 7, filtered: false, buffer_size: 7, expected: 0x02c9908d },
    Vector { pattern: Pattern::Rand, len: 7, filtered: false, buffer_size: 1, expected: 0x02c9908d },
    Vector { pattern: Pattern::Rand, len: 8, filtered: false, buffer_size: 4194304, expected: 0x03f7fafb },
    Vector { pattern: Pattern::Rand, len: 8, filtered: false, buffer_size: 4096, expected: 0x03f7fafb },
    Vector { pattern: Pattern::Rand, len: 8, filtered: false, buffer_size: 7, expected: 0x03f7fafb },
    Vector { pattern: Pattern::Rand, len: 8, filtered: false, buffer_size: 1, expected: 0x03f7fafb },
    Vector { pattern: Pattern::Rand, len: 9, filtered: false, buffer_size: 4194304, expected: 0x5f0f2337 },
    Vector { pattern: Pattern::Rand, len: 9, filtered: false, buffer_size: 4096, expected: 0x5f0f2337 },
    Vector { pattern: Pattern::Rand, len: 9, filtered: false, buffer_size: 7, expected: 0x5f0f2337 },
    Vector { pattern: Pattern::Rand, len: 9, filtered: false, buffer_size: 1, expected: 0x5f0f2337 },
    Vector { pattern: Pattern::Rand, len: 1, filtered: true, buffer_size: 4194304, expected: 0x00000000 },
    Vector { pattern: Pattern::Rand, len: 1, filtered: true, buffer_size: 4096, expected: 0x00000000 },
    Vector { pattern: Pattern::Rand, len: 1, filtered: true, buffer_size: 7, expected: 0x00000000 },
    Vector { pattern: Pattern::Rand, len: 1, filtered: true, buffer_size: 1, expected: 0x00000000 },
    Vector { pattern: Pattern::Rand, len: 4, filtered: true, buffer_size: 4194304, expected: 0xd3f8ef0c },
    Vector { pattern: Pattern::Rand, len: 4, filtered: true, buffer_size: 4096, expected: 0xd3f8ef0c },
    Vector { pattern: Pattern::Rand, len: 4, filtered: true, buffer_size: 7, expected: 0xd3f8ef0c },
    Vector { pattern: Pattern::Rand, len: 4, filtered: true, buffer_size: 1, expected: 0xd3f8ef0c },
    Vector { pattern: Pattern::Rand, len: 9, filtered: true, buffer_size: 4194304, expected: 0x5f0f2337 },
    Vector { pattern: Pattern::Rand, len: 9, filtered: true, buffer_size: 4096, expected: 0x5f0f2337 },
    Vector { pattern: Pattern::Rand, len: 9, filtered: true, buffer_size: 7, expected: 0x5f0f2337 },
    Vector { pattern: Pattern::Rand, len: 9, filtered: true, buffer_size: 1, expected: 0x5f0f2337 },
    Vector { pattern: Pattern::WhitespaceMix, len: 0, filtered: false, buffer_size: 4194304, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::WhitespaceMix, len: 0, filtered: false, buffer_size: 4096, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::WhitespaceMix, len: 0, filtered: false, buffer_size: 7, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::WhitespaceMix, len: 0, filtered: false, buffer_size: 1, expected: 0x5bd15e36 },
    Vector { pattern: Pattern::WhitespaceMix, len: 1, filtered: false, buffer_size: 4194304, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 1, filtered: false, buffer_size: 4096, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 1, filtered: false, buffer_size: 7, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 1, filtered: false, buffer_size: 1, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 2, filtered: false, buffer_size: 4194304, expected: 0xb8fc0107 },
    Vector { pattern: Pattern::WhitespaceMix, len: 2, filtered: false, buffer_size: 4096, expected: 0xb8fc0107 },
    Vector { pattern: Pattern::WhitespaceMix, len: 2, filtered: false, buffer_size: 7, expected: 0xb8fc0107 },
    Vector { pattern: Pattern::WhitespaceMix, len: 2, filtered: false, buffer_size: 1, expected: 0xb8fc0107 },
    Vector { pattern: Pattern::WhitespaceMix, len: 3, filtered: false, buffer_size: 4194304, expected: 0xbb08b1d2 },
    Vector { pattern: Pattern::WhitespaceMix, len: 3, filtered: false, buffer_size: 4096, expected: 0xbb08b1d2 },
    Vector { pattern: Pattern::WhitespaceMix, len: 3, filtered: false, buffer_size: 7, expected: 0xbb08b1d2 },
    Vector { pattern: Pattern::WhitespaceMix, len: 3, filtered: false, buffer_size: 1, expected: 0xbb08b1d2 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4, filtered: false, buffer_size: 4194304, expected: 0x6be95d56 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4, filtered: false, buffer_size: 4096, expected: 0x6be95d56 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4, filtered: false, buffer_size: 7, expected: 0x6be95d56 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4, filtered: false, buffer_size: 1, expected: 0x6be95d56 },
    Vector { pattern: Pattern::WhitespaceMix, len: 5, filtered: false, buffer_size: 4194304, expected: 0x5732c5c4 },
    Vector { pattern: Pattern::WhitespaceMix, len: 5, filtered: false, buffer_size: 4096, expected: 0x5732c5c4 },
    Vector { pattern: Pattern::WhitespaceMix, len: 5, filtered: false, buffer_size: 7, expected: 0x5732c5c4 },
    Vector { pattern: Pattern::WhitespaceMix, len: 5, filtered: false, buffer_size: 1, expected: 0x5732c5c4 },
    Vector { pattern: Pattern::WhitespaceMix, len: 6, filtered: false, buffer_size: 4194304, expected: 0x90ddccc0 },
    Vector { pattern: Pattern::WhitespaceMix, len: 6, filtered: false, buffer_size: 4096, expected: 0x90ddccc0 },
    Vector { pattern: Pattern::WhitespaceMix, len: 6, filtered: false, buffer_size: 7, expected: 0x90ddccc0 },
    Vector { pattern: Pattern::WhitespaceMix, len: 6, filtered: false, buffer_size: 1, expected: 0x90ddccc0 },
    Vector { pattern: Pattern::WhitespaceMix, len: 7, filtered: false, buffer_size: 4194304, expected: 0x23f1ee92 },
    Vector { pattern: Pattern::WhitespaceMix, len: 7, filtered: false, buffer_size: 4096, expected: 0x23f1ee92 },
    Vector { pattern: Pattern::WhitespaceMix, len: 7, filtered: false, buffer_size: 7, expected: 0x23f1ee92 },
    Vector { pattern: Pattern::WhitespaceMix, len: 7, filtered: false, buffer_size: 1, expected: 0x23f1ee92 },
    Vector { pattern: Pattern::WhitespaceMix, len: 8, filtered: false, buffer_size: 4194304, expected: 0xba40ce5f },
    Vector { pattern: Pattern::WhitespaceMix, len: 8, filtered: false, buffer_size: 4096, expected: 0xba40ce5f },
    Vector { pattern: Pattern::WhitespaceMix, len: 8, filtered: false, buffer_size: 7, expected: 0xba40ce5f },
    Vector { pattern: Pattern::WhitespaceMix, len: 8, filtered: false, buffer_size: 1, expected: 0xba40ce5f },
    Vector { pattern: Pattern::WhitespaceMix, len: 9, filtered: false, buffer_size: 4194304, expected: 0x5b67ef5a },
    Vector { pattern: Pattern::WhitespaceMix, len: 9, filtered: false, buffer_size: 4096, expected: 0x5b67ef5a },
    Vector { pattern: Pattern::WhitespaceMix, len: 9, filtered: false, buffer_size: 7, expected: 0x5b67ef5a },
    Vector { pattern: Pattern::WhitespaceMix, len: 9, filtered: false, buffer_size: 1, expected: 0x5b67ef5a },
    Vector { pattern: Pattern::WhitespaceMix, len: 1, filtered: true, buffer_size: 4194304, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 1, filtered: true, buffer_size: 4096, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 1, filtered: true, buffer_size: 7, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 1, filtered: true, buffer_size: 1, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 2, filtered: true, buffer_size: 4194304, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 2, filtered: true, buffer_size: 4096, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 2, filtered: true, buffer_size: 7, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 2, filtered: true, buffer_size: 1, expected: 0xa497fcae },
    Vector { pattern: Pattern::WhitespaceMix, len: 3, filtered: true, buffer_size: 4194304, expected: 0x57668607 },
    Vector { pattern: Pattern::WhitespaceMix, len: 3, filtered: true, buffer_size: 4096, expected: 0x57668607 },
    Vector { pattern: Pattern::WhitespaceMix, len: 3, filtered: true, buffer_size: 7, expected: 0x57668607 },
    Vector { pattern: Pattern::WhitespaceMix, len: 3, filtered: true, buffer_size: 1, expected: 0x57668607 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4, filtered: true, buffer_size: 4194304, expected: 0x57668607 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4, filtered: true, buffer_size: 4096, expected: 0x57668607 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4, filtered: true, buffer_size: 7, expected: 0x57668607 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4, filtered: true, buffer_size: 1, expected: 0x57668607 },
    Vector { pattern: Pattern::WhitespaceMix, len: 5, filtered: true, buffer_size: 4194304, expected: 0x3dbd0505 },
    Vector { pattern: Pattern::WhitespaceMix, len: 5, filtered: true, buffer_size: 4096, expected: 0x3dbd0505 },
    Vector { pattern: Pattern::WhitespaceMix, len: 5, filtered: true, buffer_size: 7, expected: 0x3dbd0505 },
    Vector { pattern: Pattern::WhitespaceMix, len: 5, filtered: true, buffer_size: 1, expected: 0x3dbd0505 },
    Vector { pattern: Pattern::WhitespaceMix, len: 6, filtered: true, buffer_size: 4194304, expected: 0x3dbd0505 },
    Vector { pattern: Pattern::WhitespaceMix, len: 6, filtered: true, buffer_size: 4096, expected: 0x3dbd0505 },
    Vector { pattern: Pattern::WhitespaceMix, len: 6, filtered: true, buffer_size: 7, expected: 0x3dbd0505 },
    Vector { pattern: Pattern::WhitespaceMix, len: 6, filtered: true, buffer_size: 1, expected: 0x3dbd0505 },
    Vector { pattern: Pattern::WhitespaceMix, len: 7, filtered: true, buffer_size: 4194304, expected: 0x1c9830d3 },
    Vector { pattern: Pattern::WhitespaceMix, len: 7, filtered: true, buffer_size: 4096, expected: 0x1c9830d3 },
    Vector { pattern: Pattern::WhitespaceMix, len: 7, filtered: true, buffer_size: 7, expected: 0x1c9830d3 },
    Vector { pattern: Pattern::WhitespaceMix, len: 7, filtered: true, buffer_size: 1, expected: 0x1c9830d3 },
    Vector { pattern: Pattern::WhitespaceMix, len: 8, filtered: true, buffer_size: 4194304, expected: 0x1c9830d3 },
    Vector { pattern: Pattern::WhitespaceMix, len: 8, filtered: true, buffer_size: 4096, expected: 0x1c9830d3 },
    Vector { pattern: Pattern::WhitespaceMix, len: 8, filtered: true, buffer_size: 7, expected: 0x1c9830d3 },
    Vector { pattern: Pattern::WhitespaceMix, len: 8, filtered: true, buffer_size: 1, expected: 0x1c9830d3 },
    Vector { pattern: Pattern::WhitespaceMix, len: 9, filtered: true, buffer_size: 4194304, expected: 0x430a34fd },
    Vector { pattern: Pattern::WhitespaceMix, len: 9, filtered: true, buffer_size: 4096, expected: 0x430a34fd },
    Vector { pattern: Pattern::WhitespaceMix, len: 9, filtered: true, buffer_size: 7, expected: 0x430a34fd },
    Vector { pattern: Pattern::WhitespaceMix, len: 9, filtered: true, buffer_size: 1, expected: 0x430a34fd },
    Vector { pattern: Pattern::WhitespaceMix, len: 10, filtered: true, buffer_size: 4194304, expected: 0x841aa964 },
    Vector { pattern: Pattern::WhitespaceMix, len: 10, filtered: true, buffer_size: 4096, expected: 0x841aa964 },
    Vector { pattern: Pattern::WhitespaceMix, len: 10, filtered: true, buffer_size: 7, expected: 0x841aa964 },
    Vector { pattern: Pattern::WhitespaceMix, len: 10, filtered: true, buffer_size: 1, expected: 0x841aa964 },
    Vector { pattern: Pattern::WhitespaceMix, len: 11, filtered: true, buffer_size: 4194304, expected: 0x9c362543 },
    Vector { pattern: Pattern::WhitespaceMix, len: 11, filtered: true, buffer_size: 4096, expected: 0x9c362543 },
    Vector { pattern: Pattern::WhitespaceMix, len: 11, filtered: true, buffer_size: 7, expected: 0x9c362543 },
    Vector { pattern: Pattern::WhitespaceMix, len: 11, filtered: true, buffer_size: 1, expected: 0x9c362543 },
    Vector { pattern: Pattern::WhitespaceMix, len: 12, filtered: true, buffer_size: 4194304, expected: 0x228d36e7 },
    Vector { pattern: Pattern::WhitespaceMix, len: 12, filtered: true, buffer_size: 4096, expected: 0x228d36e7 },
    Vector { pattern: Pattern::WhitespaceMix, len: 12, filtered: true, buffer_size: 7, expected: 0x228d36e7 },
    Vector { pattern: Pattern::WhitespaceMix, len: 12, filtered: true, buffer_size: 1, expected: 0x228d36e7 },
    Vector { pattern: Pattern::WhitespaceMix, len: 13, filtered: true, buffer_size: 4194304, expected: 0x5819ae24 },
    Vector { pattern: Pattern::WhitespaceMix, len: 13, filtered: true, buffer_size: 4096, expected: 0x5819ae24 },
    Vector { pattern: Pattern::WhitespaceMix, len: 13, filtered: true, buffer_size: 7, expected: 0x5819ae24 },
    Vector { pattern: Pattern::WhitespaceMix, len: 13, filtered: true, buffer_size: 1, expected: 0x5819ae24 },
    Vector { pattern: Pattern::WhitespaceMix, len: 15, filtered: true, buffer_size: 4194304, expected: 0xc6f0431d },
    Vector { pattern: Pattern::WhitespaceMix, len: 15, filtered: true, buffer_size: 4096, expected: 0xc6f0431d },
    Vector { pattern: Pattern::WhitespaceMix, len: 15, filtered: true, buffer_size: 7, expected: 0xc6f0431d },
    Vector { pattern: Pattern::WhitespaceMix, len: 15, filtered: true, buffer_size: 1, expected: 0xc6f0431d },
    Vector { pattern: Pattern::WhitespaceMix, len: 16, filtered: true, buffer_size: 4194304, expected: 0xc6f0431d },
    Vector { pattern: Pattern::WhitespaceMix, len: 16, filtered: true, buffer_size: 4096, expected: 0xc6f0431d },
    Vector { pattern: Pattern::WhitespaceMix, len: 16, filtered: true, buffer_size: 7, expected: 0xc6f0431d },
    Vector { pattern: Pattern::WhitespaceMix, len: 16, filtered: true, buffer_size: 1, expected: 0xc6f0431d },
    Vector { pattern: Pattern::WhitespaceMix, len: 17, filtered: true, buffer_size: 4194304, expected: 0x6c12a6ce },
    Vector { pattern: Pattern::WhitespaceMix, len: 17, filtered: true, buffer_size: 4096, expected: 0x6c12a6ce },
    Vector { pattern: Pattern::WhitespaceMix, len: 17, filtered: true, buffer_size: 7, expected: 0x6c12a6ce },
    Vector { pattern: Pattern::WhitespaceMix, len: 17, filtered: true, buffer_size: 1, expected: 0x6c12a6ce },
    Vector { pattern: Pattern::Rand, len: 15, filtered: false, buffer_size: 4194304, expected: 0x2c7543e0 },
    Vector { pattern: Pattern::Rand, len: 15, filtered: false, buffer_size: 4096, expected: 0x2c7543e0 },
    Vector { pattern: Pattern::Rand, len: 15, filtered: false, buffer_size: 7, expected: 0x2c7543e0 },
    Vector { pattern: Pattern::Rand, len: 15, filtered: false, buffer_size: 1, expected: 0x2c7543e0 },
    Vector { pattern: Pattern::Rand, len: 16, filtered: false, buffer_size: 4194304, expected: 0x0932fe3a },
    Vector { pattern: Pattern::Rand, len: 16, filtered: false, buffer_size: 4096, expected: 0x0932fe3a },
    Vector { pattern: Pattern::Rand, len: 16, filtered: false, buffer_size: 7, expected: 0x0932fe3a },
    Vector { pattern: Pattern::Rand, len: 16, filtered: false, buffer_size: 1, expected: 0x0932fe3a },
    Vector { pattern: Pattern::Rand, len: 17, filtered: false, buffer_size: 4194304, expected: 0x2f98a85f },
    Vector { pattern: Pattern::Rand, len: 17, filtered: false, buffer_size: 4096, expected: 0x2f98a85f },
    Vector { pattern: Pattern::Rand, len: 17, filtered: false, buffer_size: 7, expected: 0x2f98a85f },
    Vector { pattern: Pattern::Rand, len: 17, filtered: false, buffer_size: 1, expected: 0x2f98a85f },
    Vector { pattern: Pattern::WhitespaceMix, len: 100, filtered: true, buffer_size: 4194304, expected: 0x27cec1ef },
    Vector { pattern: Pattern::WhitespaceMix, len: 100, filtered: true, buffer_size: 4096, expected: 0x27cec1ef },
    Vector { pattern: Pattern::WhitespaceMix, len: 100, filtered: true, buffer_size: 7, expected: 0x27cec1ef },
    Vector { pattern: Pattern::WhitespaceMix, len: 100, filtered: true, buffer_size: 1, expected: 0x27cec1ef },
    Vector { pattern: Pattern::Rand, len: 100, filtered: false, buffer_size: 4194304, expected: 0x91a15cd2 },
    Vector { pattern: Pattern::Rand, len: 100, filtered: false, buffer_size: 4096, expected: 0x91a15cd2 },
    Vector { pattern: Pattern::Rand, len: 100, filtered: false, buffer_size: 7, expected: 0x91a15cd2 },
    Vector { pattern: Pattern::Rand, len: 100, filtered: false, buffer_size: 1, expected: 0x91a15cd2 },
    Vector { pattern: Pattern::WhitespaceMix, len: 255, filtered: true, buffer_size: 4194304, expected: 0x4fd7e84f },
    Vector { pattern: Pattern::WhitespaceMix, len: 255, filtered: true, buffer_size: 4096, expected: 0x4fd7e84f },
    Vector { pattern: Pattern::WhitespaceMix, len: 255, filtered: true, buffer_size: 7, expected: 0x4fd7e84f },
    Vector { pattern: Pattern::WhitespaceMix, len: 255, filtered: true, buffer_size: 1, expected: 0x4fd7e84f },
    Vector { pattern: Pattern::WhitespaceMix, len: 256, filtered: true, buffer_size: 4194304, expected: 0x4fd7e84f },
    Vector { pattern: Pattern::WhitespaceMix, len: 256, filtered: true, buffer_size: 4096, expected: 0x4fd7e84f },
    Vector { pattern: Pattern::WhitespaceMix, len: 256, filtered: true, buffer_size: 7, expected: 0x4fd7e84f },
    Vector { pattern: Pattern::WhitespaceMix, len: 256, filtered: true, buffer_size: 1, expected: 0x4fd7e84f },
    Vector { pattern: Pattern::WhitespaceMix, len: 257, filtered: true, buffer_size: 4194304, expected: 0x0707661f },
    Vector { pattern: Pattern::WhitespaceMix, len: 257, filtered: true, buffer_size: 4096, expected: 0x0707661f },
    Vector { pattern: Pattern::WhitespaceMix, len: 257, filtered: true, buffer_size: 7, expected: 0x0707661f },
    Vector { pattern: Pattern::WhitespaceMix, len: 257, filtered: true, buffer_size: 1, expected: 0x0707661f },
    Vector { pattern: Pattern::WhitespaceMix, len: 4096, filtered: true, buffer_size: 4194304, expected: 0x4a3f7ddd },
    Vector { pattern: Pattern::WhitespaceMix, len: 4096, filtered: true, buffer_size: 4096, expected: 0x4a3f7ddd },
    Vector { pattern: Pattern::WhitespaceMix, len: 4096, filtered: true, buffer_size: 7, expected: 0x4a3f7ddd },
    Vector { pattern: Pattern::WhitespaceMix, len: 4096, filtered: true, buffer_size: 1, expected: 0x4a3f7ddd },
    Vector { pattern: Pattern::WhitespaceMix, len: 4194303, filtered: true, buffer_size: 4194304, expected: 0x6624472b },
    Vector { pattern: Pattern::WhitespaceMix, len: 4194303, filtered: true, buffer_size: 4096, expected: 0x6624472b },
    Vector { pattern: Pattern::WhitespaceMix, len: 4194304, filtered: true, buffer_size: 4194304, expected: 0x6624472b },
    Vector { pattern: Pattern::WhitespaceMix, len: 4194304, filtered: true, buffer_size: 4096, expected: 0x6624472b },
    Vector { pattern: Pattern::WhitespaceMix, len: 4194305, filtered: true, buffer_size: 4194304, expected: 0xe6b8a5e9 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4194305, filtered: true, buffer_size: 4096, expected: 0xe6b8a5e9 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4194311, filtered: true, buffer_size: 4194304, expected: 0xa2026912 },
    Vector { pattern: Pattern::WhitespaceMix, len: 4194311, filtered: true, buffer_size: 4096, expected: 0xa2026912 },
    Vector { pattern: Pattern::Rand, len: 4194303, filtered: false, buffer_size: 4194304, expected: 0x4507586c },
    Vector { pattern: Pattern::Rand, len: 4194303, filtered: false, buffer_size: 4096, expected: 0x4507586c },
    Vector { pattern: Pattern::Rand, len: 4194304, filtered: false, buffer_size: 4194304, expected: 0x21a75731 },
    Vector { pattern: Pattern::Rand, len: 4194304, filtered: false, buffer_size: 4096, expected: 0x21a75731 },
    Vector { pattern: Pattern::Rand, len: 4194307, filtered: false, buffer_size: 4194304, expected: 0x2f665264 },
    Vector { pattern: Pattern::Rand, len: 4194307, filtered: false, buffer_size: 4096, expected: 0x2f665264 },
    Vector { pattern: Pattern::Rand, len: 5242883, filtered: false, buffer_size: 4194304, expected: 0xc484d395 },
    Vector { pattern: Pattern::Rand, len: 5242883, filtered: false, buffer_size: 4096, expected: 0xc484d395 },
    Vector { pattern: Pattern::Rand, len: 5242883, filtered: true, buffer_size: 4194304, expected: 0x6ed78e36 },
    Vector { pattern: Pattern::Rand, len: 5242883, filtered: true, buffer_size: 4096, expected: 0x6ed78e36 },
];
