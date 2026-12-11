//! Integration tests for the gzip module (Phase 2), run with `cargo test`.
//!
//! They pin the exact semantics the old zlib loops in GZip.cpp had: one
//! gzip member per call, trailing data ignored, truncation is an error,
//! CRC corruption is an error, and the streaming reader reports the zlib
//! status codes the C++ zerr() translates.

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};

use pollymc_core::gzip::{deflate, inflate_file_by_blocks, inflate_first_member, status};

static NEXT_ID: AtomicU64 = AtomicU64::new(0);

fn tmpdir(tag: &str) -> PathBuf {
    let id = NEXT_ID.fetch_add(1, Ordering::SeqCst);
    let dir = std::env::temp_dir().join(format!("pmc-gzip-test-{tag}-{}-{id}", std::process::id()));
    fs::create_dir_all(&dir).expect("create tmpdir");
    dir
}

/// A known-good gzip member of "hello" produced by zlib itself
/// (python `zlib.compressobj(6, zlib.DEFLATED, 16 + 15)`, hexlified):
/// header, deflate stream, CRC32 (0x3610A686) and ISIZE (5).
const KNOWN_VECTOR_HELLO_HEX: &str = "1f8b0800000000000003cb48cdc9c9070086a6103605000000";

fn unhex(s: &str) -> Vec<u8> {
    (0..s.len())
        .step_by(2)
        .map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap())
        .collect()
}

// ---------------------------------------------------------------------------
// inflate (GZip::unzip semantics)
// ---------------------------------------------------------------------------

#[test]
fn inflate_known_vector() {
    let out = inflate_first_member(&unhex(KNOWN_VECTOR_HELLO_HEX)).unwrap();
    assert_eq!(out, b"hello");
}

#[test]
fn inflate_empty_is_ok() {
    // The C++ wrapper special-cases empty input before calling the FFI;
    // the Rust function still accepts it.
    let out = inflate_first_member(&[]).unwrap();
    assert!(out.is_empty());
}

#[test]
fn roundtrip_various_sizes() {
    let mut sizes = vec![0usize, 1, 2, 31, 32, 33, 1023, 1024, 1025, 16384, 16385, 100_000];
    // pseudo-random payload so the deflate stream is non-trivial
    let mut rng_state: u64 = 0x243F_6A88_85A3_08D3;
    let mut payload = Vec::new();
    for _ in 0..200_000 {
        rng_state = rng_state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        payload.push((rng_state >> 33) as u8);
    }
    let cases: Vec<Vec<u8>> = sizes
        .drain(..)
        .map(|n| payload[..n].to_vec())
        .chain(std::iter::once(payload.clone()))
        .collect();

    for data in cases {
        let compressed = deflate(&data).unwrap();
        // a gzip member always starts with the magic, CM=deflate, and the
        // trailer carries ISIZE mod 2^32
        assert_eq!(&compressed[..3], &[0x1f, 0x8b, 0x08], "bad gzip header");
        let isize_ = u32::from_le_bytes(compressed[compressed.len() - 4..].try_into().unwrap());
        assert_eq!(isize_, data.len() as u32, "bad ISIZE trailer");
        let out = inflate_first_member(&compressed).unwrap();
        assert_eq!(out, data, "round trip failed for {} bytes", data.len());
    }
}

#[test]
fn inflate_truncated_input_fails() {
    let data = b"some payload that is long enough to span several deflate blocks \
                 when compressed, so truncating it actually corrupts the stream \
                 and not just the trailer".repeat(20);
    let mut compressed = deflate(data.as_slice()).unwrap();
    for cut in [1usize, 5, 10, compressed.len() / 2, compressed.len() - 2] {
        let truncated = &compressed[..cut];
        assert!(
            inflate_first_member(truncated).is_err(),
            "truncating to {cut} bytes must fail"
        );
    }
    compressed.clear();
}

#[test]
fn inflate_truncated_trailer_fails() {
    let data = b"trailer gets cut off";
    let compressed = deflate(data).unwrap();
    // Cut exactly the 8-byte trailer away.
    let cut = &compressed[..compressed.len() - 8];
    assert!(inflate_first_member(cut).is_err());
}

#[test]
fn inflate_corrupt_payload_fails() {
    let data = b"payload which compresses to more than a handful of bytes \
                 aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa".repeat(10);
    let mut compressed = deflate(data.as_slice()).unwrap();
    // Flip a byte in the middle of the deflate stream (after the 10-byte
    // gzip header). CRC or stream error must follow.
    let mid = compressed.len() / 2;
    compressed[mid] ^= 0xFF;
    assert!(inflate_first_member(&compressed).is_err());
}

#[test]
fn inflate_corrupt_crc_fails() {
    let data = b"crc corruption check payload 123";
    let mut compressed = deflate(data).unwrap();
    // Corrupt the CRC32 field (bytes len-8..len-4).
    let n = compressed.len();
    compressed[n - 6] ^= 0x01;
    assert!(inflate_first_member(&compressed).is_err(), "bad CRC must be rejected");
}

#[test]
fn inflate_multi_member_returns_first_member_only() {
    // Two concatenated gzip members, exactly what `cat a.gz b.gz` is.
    let a = deflate(b"first member").unwrap();
    let b = deflate(b"second member").unwrap();
    let mut joined = a.clone();
    joined.extend_from_slice(&b);

    // The old zlib loop stopped at the first Z_STREAM_END, so only the
    // first member came back.
    let out = inflate_first_member(&joined).unwrap();
    assert_eq!(out, b"first member");
}

#[test]
fn inflate_trailing_garbage_is_ignored() {
    let a = deflate(b"the member").unwrap();
    let mut joined = a;
    joined.extend_from_slice(b"trailing garbage that is not a gzip member");
    let out = inflate_first_member(&joined).unwrap();
    assert_eq!(out, b"the member");
}

#[test]
fn deflate_is_stable_and_repetitive_data_shrinks() {
    let data = vec![0xABu8; 1_000_000];
    let compressed = deflate(&data).unwrap();
    assert!(compressed.len() < 20_000, "deflate must actually compress: {}", compressed.len());
    // Deterministic output (same input -> same member) is nice for tests.
    let again = deflate(&data).unwrap();
    assert_eq!(compressed, again);
}

/// An NBT-shaped payload: gzip-wrapped binary with mixed binary content,
/// like a Minecraft level.dat.
#[test]
fn roundtrip_nbt_style_payload() {
    let mut nbt = Vec::new();
    nbt.extend_from_slice(&[0x0A, 0x00, 0x09]); // TAG_Compound, empty name
    for i in 0..50_000u32 {
        nbt.extend_from_slice(&i.to_be_bytes());
        nbt.extend_from_slice(b"level\0name\0");
    }
    nbt.extend_from_slice(&[0x00]);
    let compressed = deflate(&nbt).unwrap();
    let out = inflate_first_member(&compressed).unwrap();
    assert_eq!(out, nbt);
}

// ---------------------------------------------------------------------------
// streaming reader (GZip::readGzFileByBlocks / inf() semantics)
// ---------------------------------------------------------------------------

#[test]
fn stream_file_reports_blocks_and_content() {
    let dir = tmpdir("stream");
    let path = dir.join("log.gz");
    let payload: Vec<u8> = (0..300_000u32).map(|i| (i % 251) as u8).collect();
    fs::write(&path, deflate(&payload).unwrap()).unwrap();

    let mut received: Vec<u8> = Vec::new();
    let mut chunk_sizes = Vec::new();
    let st = inflate_file_by_blocks(&path, |chunk| {
        chunk_sizes.push(chunk.len());
        received.extend_from_slice(chunk);
        true
    });
    assert_eq!(st, status::OK);
    assert_eq!(received, payload);
    assert!(
        chunk_sizes.iter().all(|&n| n <= 16384),
        "blocks larger than the old 16 KiB CHUNK: {chunk_sizes:?}"
    );
}

#[test]
fn stream_file_stops_when_callback_says_stop() {
    let dir = tmpdir("stop");
    let path = dir.join("log.gz");
    // payload spans several 16 KiB blocks so the stop happens mid-stream
    let payload: Vec<u8> = (0..300_000u32).map(|i| {
        let line_end = i % 37 == 0;
        if line_end { b'\n' } else { b'x' }
    }).collect();
    fs::write(&path, deflate(&payload).unwrap()).unwrap();

    let mut received: Vec<u8> = Vec::new();
    let mut blocks = 0u32;
    let st = inflate_file_by_blocks(&path, |chunk| {
        received.extend_from_slice(chunk);
        blocks += 1;
        // OtherLogsPage stops as soon as its model overflows: the model
        // says "that was enough" mid-stream.
        blocks < 2
    });
    // stopping early reports success (the old loop returned Z_OK when
    // handleBlock said stop), with the data seen so far delivered.
    assert_eq!(st, status::OK);
    assert!(received.len() < payload.len(), "stop was ignored");
    assert!(payload.starts_with(&received), "delivered data must be a prefix");
    assert_eq!(blocks, 2, "callback kept being called after the stop");
}

#[test]
fn stream_file_first_member_only_and_trailing_garbage_ok() {
    let dir = tmpdir("multi");
    let path = dir.join("multi.gz");
    let mut joined = deflate(b"first").unwrap();
    joined.extend_from_slice(&deflate(b"second").unwrap());
    joined.extend_from_slice(b"plain trailing junk");
    fs::write(&path, joined).unwrap();

    let mut received = Vec::new();
    let st = inflate_file_by_blocks(&path, |chunk| {
        received.extend_from_slice(chunk);
        true
    });
    assert_eq!(st, status::OK);
    assert_eq!(received, b"first");
}

#[test]
fn stream_file_truncated_is_data_error() {
    let dir = tmpdir("trunc");
    let path = dir.join("trunc.gz");
    let compressed = deflate(&[7u8; 100_000]).unwrap();
    fs::write(&path, &compressed[..compressed.len() - 5]).unwrap();

    let st = inflate_file_by_blocks(&path, |_| true);
    assert_eq!(st, status::DATA_ERROR);
}

#[test]
fn stream_file_not_gzip_is_data_error() {
    let dir = tmpdir("notgz");
    let path = dir.join("plain.txt");
    fs::write(&path, b"this is not a gzip file, not even close").unwrap();
    assert_eq!(inflate_file_by_blocks(&path, |_| true), status::DATA_ERROR);
}

#[test]
fn stream_file_missing_is_errno() {
    let dir = tmpdir("missing");
    let st = inflate_file_by_blocks(&dir.join("does-not-exist.gz"), |_| true);
    assert_eq!(st, status::ERRNO);
}

#[test]
fn stream_file_empty_is_data_error() {
    // Empty file: the old inf() read 0 bytes, broke out of the loop with
    // ret == Z_OK and returned Z_DATA_ERROR because ret != Z_STREAM_END.
    let dir = tmpdir("empty");
    let path = dir.join("empty.gz");
    fs::write(&path, b"").unwrap();
    assert_eq!(inflate_file_by_blocks(&path, |_| true), status::DATA_ERROR);
}

// ---------------------------------------------------------------------------
// FFI-level tests
// ---------------------------------------------------------------------------

// Mirror of the declarations in include/pollymc_core.h (the standalone C
// program in ffi-tests/ additionally proves the header in C).
mod ffi {
    use super::*;

    #[repr(C)]
    struct PmcBuffer {
        data: *mut u8,
        len: usize,
    }

    extern "C" {
        fn pmc_gzip_inflate(data: *const u8, len: usize) -> *mut PmcBuffer;
        fn pmc_gzip_deflate(data: *const u8, len: usize) -> *mut PmcBuffer;
        fn pmc_gzip_inflate_file_by_blocks(path: *const u8, path_len: usize, user: *mut u8,
                                           block: extern "C" fn(user: *mut u8, data: *const u8, len: usize) -> bool)
                                           -> std::os::raw::c_int;
        fn pmc_buffer_free(buf: *mut PmcBuffer);
    }

    unsafe fn read_buffer(b: *mut PmcBuffer) -> Vec<u8> {
        assert!(!b.is_null());
        let buf = b.as_ref().unwrap();
        let out = std::slice::from_raw_parts(buf.data, buf.len).to_vec();
        pmc_buffer_free(b);
        out
    }

    #[test]
    fn ffi_inflate_deflate_roundtrip() {
        let payload = b"some ffi payload, repeated".repeat(100);
        unsafe {
            let compressed =
                read_buffer(pmc_gzip_deflate(payload.as_ptr(), payload.len()));
            assert_eq!(&compressed[..3], &[0x1f, 0x8b, 0x08]);
            let out = read_buffer(pmc_gzip_inflate(compressed.as_ptr(), compressed.len()));
            assert_eq!(out, payload);
        }
    }

    #[test]
    fn ffi_inflate_known_vector_and_failures() {
        unsafe {
            let v = unhex(KNOWN_VECTOR_HELLO_HEX);
            let out = read_buffer(pmc_gzip_inflate(v.as_ptr(), v.len()));
            assert_eq!(out, b"hello");

            // failure = NULL
            let bad = b"definitely not gzip".to_vec();
            assert!(pmc_gzip_inflate(bad.as_ptr(), bad.len()).is_null());
            let truncated = &v[..v.len() - 4];
            assert!(pmc_gzip_inflate(truncated.as_ptr(), truncated.len()).is_null());
            // invalid argument = NULL, no crash
            assert!(pmc_gzip_inflate(std::ptr::null(), 5).is_null());
        }
    }

    extern "C" fn collect_cb(user: *mut u8, data: *const u8, len: usize) -> bool {
        unsafe {
            let out = &mut *(user as *mut Vec<u8>);
            out.extend_from_slice(std::slice::from_raw_parts(data, len));
            out.len() < 3 // stop early after the first blocks, like OtherLogsPage
        }
    }

    #[test]
    fn ffi_stream_file() {
        let dir = tmpdir("ffi-stream");
        let path = dir.join("stream.gz");
        let payload = b"line one\nline two\nline three\n".repeat(100);
        fs::write(&path, deflate(&payload).unwrap()).unwrap();

        let mut received: Vec<u8> = Vec::new();
        let path_bytes = path.to_str().unwrap().as_bytes().to_vec();
        let st = unsafe {
            pmc_gzip_inflate_file_by_blocks(
                path_bytes.as_ptr(),
                path_bytes.len(),
                &mut received as *mut Vec<u8> as *mut u8,
                collect_cb,
            )
        };
        assert_eq!(st, status::OK);
        assert!(received.len() > 0, "callback-stopped stream must still report what arrived");
        assert!(payload.starts_with(&received), "received data must be a prefix of the payload");
    }
}

// ---------------------------------------------------------------------------
// interop: python zlib / gzip CLI
// ---------------------------------------------------------------------------

fn have(cmd: &str) -> bool {
    Command::new(cmd).output().is_ok()
}

#[test]
fn interop_with_python_zlib_and_gzip_cli() {
    if !have("python3") {
        eprintln!("skipping python interop (python3 not installed)");
        return;
    }
    let dir = tmpdir("interop");
    let payload = b"interop payload with unicode: \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e and binary \x00\x01\x02".repeat(64);

    // python makes a level-6 gzip member with windowBits 16+15, exactly
    // the zlib configuration GZip::zip used
    let raw_path = dir.join("raw.bin");
    fs::write(&raw_path, &payload).unwrap();
    let out = Command::new("python3")
        .arg("-c")
        .arg("import zlib, sys; c = zlib.compressobj(6, zlib.DEFLATED, 16 + 15); \
              data = open(sys.argv[1], 'rb').read(); \
              sys.stdout.buffer.write(c.compress(data) + c.flush())")
        .arg(&raw_path)
        .output()
        .expect("run python zlib");
    assert!(out.status.success(), "python zlib failed: {}", String::from_utf8_lossy(&out.stderr));
    let py_gz = out.stdout;
    assert!(py_gz.len() > 10);

    // our inflate must read python/zlib output bit-for-bit ...
    assert_eq!(inflate_first_member(&py_gz).unwrap(), payload);
    // ... and python must read ours
    let ours = deflate(&payload).unwrap();
    let path = dir.join("ours.gz");
    fs::write(&path, &ours).unwrap();
    let out = Command::new("python3")
        .arg("-c")
        .arg("import gzip,sys; sys.stdout.buffer.write(gzip.open(sys.argv[1],'rb').read())")
        .arg(&path)
        .output()
        .expect("run python gzip");
    assert!(out.status.success(), "python could not read our gzip: {}", String::from_utf8_lossy(&out.stderr));
    assert_eq!(out.stdout, payload);

    // the gzip CLI too, when present
    if have("gzip") {
        let out = Command::new("gzip").arg("-dc").arg(&path).output().expect("run gzip");
        assert!(out.status.success(), "gzip CLI could not read our member: {}", String::from_utf8_lossy(&out.stderr));
        assert_eq!(out.stdout, payload);
        // and gzip-compressed input must decompress with our code
        let raw = dir.join("raw.bin");
        fs::write(&raw, &payload).unwrap();
        let out = Command::new("gzip").arg("-c").arg(&raw).output().expect("run gzip -c");
        assert_eq!(inflate_first_member(&out.stdout).unwrap(), payload);
    } else {
        eprintln!("skipping gzip CLI interop (gzip not installed)");
    }
}
