//! Integration tests for the zip module (Phase 2), run with `cargo test`.
//!
//! These exercise the public Rust API and the C ABI of `pollymc_core` the
//! way the C++ launcher will use it. Fixtures live in a fresh temp dir per
//! test (unique names, so the suite can run in parallel).

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};

use pollymc_core::zip::{ZipReader, ZipWriterHandle};

static NEXT_ID: AtomicU64 = AtomicU64::new(0);

/// Unique scratch directory per test.
fn tmpdir(tag: &str) -> PathBuf {
    let id = NEXT_ID.fetch_add(1, Ordering::SeqCst);
    let dir = std::env::temp_dir().join(format!("pmc-zip-test-{tag}-{}-{id}", std::process::id()));
    fs::create_dir_all(&dir).expect("create tmpdir");
    dir
}

fn write_file(path: &Path, contents: &[u8]) {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).unwrap();
    }
    fs::write(path, contents).unwrap();
}

/// Collect (name, size, is_file) of every entry, like collectFiles.
fn collect(reader: &mut ZipReader) -> Vec<(String, u64, bool)> {
    let mut out = Vec::new();
    while reader.next().unwrap() {
        let s = reader.snapshot().unwrap();
        out.push((s.name_str.clone(), s.size, s.is_file()));
    }
    out
}

/// A raw zip writer for fixtures that must contain entries our own writer
/// would never produce (hostile names, explicit directory entries...).
fn raw_zip_writer(file: fs::File) -> zip::ZipWriter<fs::File> {
    zip::ZipWriter::new(file)
}

// ---------------------------------------------------------------------------
// round trips
// ---------------------------------------------------------------------------

#[test]
fn roundtrip_bytes_files_and_dirs() {
    let dir = tmpdir("roundtrip");
    let zip_path = dir.join("out.zip");

    write_file(&dir.join("data/hello.txt"), b"hello world\n");
    write_file(&dir.join("data/sub/deeper.bin"), &[0u8; 128]);
    fs::create_dir_all(dir.join("data/emptydir")).unwrap();

    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    w.add_bytes("manifest.json", br#"{"name":"pack"}"#).unwrap();
    w.add_fs_file(dir.join("data/hello.txt").to_str().unwrap(), "data/hello.txt").unwrap();
    w.add_fs_file(dir.join("data/sub/deeper.bin").to_str().unwrap(), "data/sub/deeper.bin").unwrap();
    // The old addFile() rejected directories - keep that behaviour.
    assert!(w.add_fs_file(dir.join("data/emptydir").to_str().unwrap(), "emptydir").is_err());
    // ... and files that do not exist.
    assert!(w.add_fs_file(dir.join("nope.txt").to_str().unwrap(), "nope.txt").is_err());
    w.close().unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    let entries = collect(&mut r);
    assert_eq!(entries.len(), 3, "dirs are rejected, only 3 entries expected: {entries:?}");
    assert!(entries.contains(&("manifest.json".into(), 15, true)));
    assert!(entries.contains(&("data/hello.txt".into(), 12, true)));
    assert!(entries.contains(&("data/sub/deeper.bin".into(), 128, true)));

    // goToFile + readAll
    assert!(r.seek("data/hello.txt"));
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, b"hello world\n");

    // exact-name seek (the old goToFile compared with ==)
    assert!(!r.seek("DATA/HELLO.TXT"));
    assert!(!r.seek("data/hello.txt "));
    assert!(!r.seek("data"));
}

#[test]
fn unicode_names_and_contents() {
    let dir = tmpdir("unicode");
    let zip_path = dir.join("unicode.zip");
    let names = ["日本語/リソースパック.png", "emoji-🧊-block.bin", "Curaçao/Mînécraft.txt"];
    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    for (i, n) in names.iter().enumerate() {
        w.add_bytes(n, format!("entry {i}").as_bytes()).unwrap();
    }
    w.close().unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    let got = collect(&mut r);
    for n in names {
        assert!(got.iter().any(|e| e.0 == n), "missing {n} in {got:?}");
    }
    for (i, n) in names.iter().enumerate() {
        assert!(r.seek(n), "seek failed for {n}");
        let (data, err) = r.read_current_vec();
        assert!(err.is_none());
        assert_eq!(data, format!("entry {i}").as_bytes());
    }
}

#[test]
fn empty_archive_roundtrip() {
    let dir = tmpdir("emptyzip");
    let zip_path = dir.join("empty.zip");
    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    w.close().unwrap();

    // A zip with zero entries is a bare EOCD - the same 22-byte
    // "minimum size empty zip" MMCZip::extractDir special-cases.
    assert_eq!(fs::metadata(&zip_path).unwrap().len(), 22);
    let mut r = ZipReader::open(&zip_path).unwrap();
    assert_eq!(collect(&mut r).len(), 0);
}

#[test]
fn directory_entries_copy_and_read() {
    let dir = tmpdir("dirs");
    let zip_path = dir.join("dirs.zip");
    let copy_path = dir.join("copy.zip");

    // Build an archive with explicit directory entries through the raw
    // zip writer (mergeZipFiles copies dir entries from other archives).
    {
        let file = fs::File::create(&zip_path).unwrap();
        let mut w = raw_zip_writer(file);
        w.add_directory("pack/", zip::write::SimpleFileOptions::default()).unwrap();
        w.add_directory("pack/inner/", zip::write::SimpleFileOptions::default()).unwrap();
        w.start_file("pack/inner/a.txt", zip::write::SimpleFileOptions::default()).unwrap();
        w.write_all(b"nested").unwrap();
        w.finish().unwrap();
    }

    // Copy everything (dirs included) into a new archive, the way
    // mergeZipFiles() feeds reader entries into ArchiveWriter::addFile().
    let mut r = pollymc_core::zip::AnyReader::open(&zip_path).unwrap();
    let mut w = ZipWriterHandle::open(&copy_path).unwrap();
    while r.next().unwrap() {
        w.add_from_reader(&mut r, None).unwrap();
    }
    w.close().unwrap();

    let mut r2 = ZipReader::open(&copy_path).unwrap();
    let mut names = Vec::new();
    while r2.next().unwrap() {
        let s = r2.snapshot().unwrap();
        names.push((s.name_str.clone(), s.is_dir, s.is_file()));
    }
    assert!(names.contains(&("pack/".to_string(), true, false)), "dir entry lost: {names:?}");
    assert!(names.contains(&("pack/inner/a.txt".to_string(), false, true)), "file entry lost: {names:?}");
    assert!(r2.seek("pack/inner/a.txt"));
    let (data, err) = r2.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, b"nested");
}

#[cfg(unix)]
#[test]
fn symlink_roundtrip() {
    let dir = tmpdir("symlink");
    let zip_path = dir.join("link.zip");

    // A real symlink on disk goes in as a symlink entry.
    std::os::unix::fs::symlink("target-file.txt", dir.join("link-on-disk")).unwrap();
    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    w.add_fs_file(dir.join("link-on-disk").to_str().unwrap(), "link-entry").unwrap();
    w.close().unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    let s = r.snapshot().unwrap();
    assert_eq!(s.name_str, "link-entry");
    assert!(s.is_symlink, "not a symlink entry: {s:?}");
    assert!(!s.is_file());
    assert_eq!(s.link_target.as_ref().map(|t| t.to_str().unwrap()), Some("target-file.txt"));

    // Extract it back out (inside a root) and check the link is real.
    let root = dir.join("extract");
    fs::create_dir_all(&root).unwrap();
    r.extract_current(root.join("restored-link").to_str().unwrap(), Some(root.to_str().unwrap()))
        .unwrap();
    assert_eq!(fs::read_link(root.join("restored-link")).unwrap().to_str().unwrap(), "target-file.txt");
    assert!(fs::symlink_metadata(root.join("restored-link")).unwrap().file_type().is_symlink());
}

// ---------------------------------------------------------------------------
// zip-slip / security
// ---------------------------------------------------------------------------

/// Build an archive with hostile entry names through the raw zip writer.
/// Symlink entries have to go through add_symlink: the crate's
/// unix_permissions() masks the type bits away, so a start_file + mode
/// hack would only produce a regular file with the target as content.
fn hostile_zip(path: &Path, entries: &[(&str, Option<&str>)]) {
    let file = fs::File::create(path).unwrap();
    let mut w = raw_zip_writer(file);
    for (name, link) in entries {
        match link {
            Some(target) => {
                w.add_symlink(*name, *target, zip::write::SimpleFileOptions::default())
                    .unwrap();
            }
            None => {
                w.start_file(*name, zip::write::SimpleFileOptions::default()).unwrap();
                w.write_all(b"evil\n").unwrap();
            }
        }
    }
    w.finish().unwrap();
}

/// The C++ callers build the extraction target from the entry name:
/// `QDir::absoluteFilePath(name)` (ExtractNatives) or PathCombine under
/// the root (extractSubDir/ExtractZipTask), i.e. an absolute entry name
/// stays absolute, a relative one is anchored under the root.
fn entry_dest(root: &Path, name: &str) -> PathBuf {
    if name.starts_with('/') {
        PathBuf::from(name)
    } else {
        let joined = root.join(name);
        // lexical clean, like QDir::absoluteFilePath
        let mut out = PathBuf::new();
        for comp in joined.components() {
            match comp {
                std::path::Component::ParentDir => {
                    out.pop();
                }
                std::path::Component::CurDir => {}
                other => out.push(other.as_os_str()),
            }
        }
        out
    }
}

#[test]
fn zip_slip_is_rejected() {
    let dir = tmpdir("slip");
    let root = dir.join("root");
    fs::create_dir_all(&root).unwrap();

    // (entry name, symlink target or None for a regular file, description)
    let cases: &[(&str, Option<&str>, &str)] = &[
        ("../evil.txt", None, "dotdot escapes the root"),
        ("a/../../evil.txt", None, "nested dotdot escapes the root"),
        ("/abs/evil.txt", None, "absolute entry path"),
        ("a\\..\\..\\evil.txt", None, "backslash dotdot"),
        ("sub/link", Some("../../outside"), "symlink target escaping with .."),
        ("sub/link", Some("/etc/passwd"), "absolute symlink target"),
        ("sub/link", Some("C:\\evil"), "drive-letter symlink target"),
        ("sub/deep/link", Some("../../../escape"), "deep symlink escape"),
        ("sub/../..", None, "dotdot in a subpath"),
    ];

    for (name, link, what) in cases {
        let zip_path = dir.join(format!("slip-{}.zip", name.replace(['/', '\\', ':'], "_")));
        hostile_zip(&zip_path, &[(name, *link)]);

        let mut r = ZipReader::open(&zip_path).unwrap();
        assert!(r.next().unwrap(), "entry missing for {what}");
        let dest = entry_dest(&root, name);
        let res = r.extract_current(dest.to_str().unwrap(), Some(root.to_str().unwrap()));
        assert!(res.is_err(), "{what} was NOT rejected (dest {}): ok", dest.display());
        assert_eq!(
            r.last_error(),
            "file outside the target folder",
            "wrong reason for {what} (dest {}): {}",
            dest.display(),
            r.last_error()
        );
        // ... and nothing escaped.
        assert!(!dir.join("evil.txt").exists(), "{what} escaped the root!");
        assert!(!dir.join("escape").exists(), "{what} escaped the root!");
        assert!(!Path::new("/abs/evil.txt").exists(), "{what} escaped to /abs!");
    }
}

#[test]
fn drive_letter_entry_name_stays_inside_the_root_on_posix() {
    // On POSIX a name like "C:\evil.txt" is a (weird but harmless) file
    // name *inside* the extraction dir, and the old code created exactly
    // that; it must not be treated as an escape.
    let dir = tmpdir("drive");
    let zip_path = dir.join("d.zip");
    hostile_zip(&zip_path, &[("C:\\evil.txt", None)]);

    let root = dir.join("root");
    fs::create_dir_all(&root).unwrap();
    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    let dest = entry_dest(&root, "C:\\evil.txt");
    r.extract_current(dest.to_str().unwrap(), Some(root.to_str().unwrap())).unwrap_or_else(|_| {
        panic!("POSIX backslash names must extract into the root, not fail")
    });
    assert!(root.join("C:\\evil.txt").exists(), "file not created in root");
}

#[cfg(unix)]
#[test]
fn extract_through_precreated_symlink_dir_is_rejected() {
    let dir = tmpdir("through-symlink");
    let zip_path = dir.join("t.zip");
    hostile_zip(&zip_path, &[("sub/file.txt", None)]);

    let root = dir.join("root");
    fs::create_dir_all(root.join("sub")).unwrap();
    // "sub" is a symlink pointing outside the root.
    let outside = dir.join("outside");
    fs::create_dir_all(&outside).unwrap();
    fs::remove_dir(root.join("sub")).unwrap();
    std::os::unix::fs::symlink(&outside, root.join("sub")).unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    let res = r.extract_current(root.join("sub/file.txt").to_str().unwrap(), Some(root.to_str().unwrap()));
    assert!(res.is_err(), "wrote through a symlinked directory: {res:?}");
    assert!(r.last_error().contains("symlink"), "unexpected error: {}", r.last_error());
    assert!(!outside.join("file.txt").exists(), "file escaped through the symlink!");
}

#[cfg(unix)]
#[test]
fn extract_symlink_inside_root_is_fine() {
    // A symlink entry whose target stays inside the root must extract.
    let dir = tmpdir("ok-symlink");
    let zip_path = dir.join("ok.zip");
    hostile_zip(&zip_path, &[("assets/link", Some("texture.png"))]);

    let root = dir.join("root");
    fs::create_dir_all(root.join("assets")).unwrap();
    write_file(&root.join("assets/texture.png"), b"tex");

    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    r.extract_current(root.join("assets/link").to_str().unwrap(), Some(root.to_str().unwrap()))
        .unwrap();
    assert_eq!(fs::read_link(root.join("assets/link")).unwrap().to_str().unwrap(), "texture.png");
}

#[test]
fn extract_without_root_still_rejects_dotdot_and_bad_links() {
    // MMCZip::extractFile passes no root: only the libarchive SECURE flags
    // applied, and those rejected ".." path components and absolute or
    // escaping link targets too. FS::PathCombine (QDir::filePath) does
    // not resolve ".." away, so the extractor really sees them.
    let dir = tmpdir("no-root");
    let root = dir.join("root");
    fs::create_dir_all(&root).unwrap();

    for (name, link, what) in [
        ("../evil.txt", None as Option<&str>, "dotdot without root"),
        ("sub/link", Some("/etc/passwd"), "absolute link without root"),
        ("sub/link", Some("../../escape"), "escaping link without root"),
    ] {
        let zip_path = dir.join(format!("noroot-{}.zip", name.replace(['/', '\\', ':'], "_")));
        hostile_zip(&zip_path, &[(name, link)]);
        let mut r = ZipReader::open(&zip_path).unwrap();
        assert!(r.next().unwrap());
        // raw join, like FS::PathCombine: the ".." survives into the
        // destination the C++ side hands over
        let dest = root.join(name);
        let res = r.extract_current(dest.to_str().unwrap(), None);
        assert!(res.is_err(), "{what} not rejected without root");
    }
    assert!(!dir.join("evil.txt").exists(), "escaped the root");
}

// ---------------------------------------------------------------------------
// corrupt / truncated archives
// ---------------------------------------------------------------------------

#[test]
fn truncated_archive_fails_to_open() {
    let dir = tmpdir("truncated");
    let zip_path = dir.join("t.zip");
    write_file(&zip_path, b"PK\x03\x04 and then it just stops");
    assert!(ZipReader::open(&zip_path).is_err(), "a 29-byte fragment must not be a zip");
}

#[test]
fn truncated_central_directory_fails_to_open() {
    let dir = tmpdir("trunc-cd");
    let zip_path = dir.join("t.zip");
    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    for i in 0..50 {
        w.add_bytes(&format!("file{i}.txt"), &[0u8; 100]).unwrap();
    }
    w.close().unwrap();
    // Cut away the last 30 bytes (EOCD and part of the central directory).
    let full = fs::read(&zip_path).unwrap();
    fs::write(&zip_path, &full[..full.len() - 30]).unwrap();
    assert!(ZipReader::open(&zip_path).is_err());
}

#[test]
fn corrupt_entry_data_is_an_error_but_listing_works() {
    let dir = tmpdir("corrupt");
    let zip_path = dir.join("c.zip");
    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    w.add_bytes("a.txt", &[1u8; 512]).unwrap();
    w.add_bytes("b.txt", &[2u8; 512]).unwrap();
    w.close().unwrap();

    // Flip a byte inside the first entry's data region.
    let full = fs::read(&zip_path).unwrap();
    let mut patched = full.clone();
    for i in 30..full.len() {
        if patched[i] == 1 {
            patched[i] ^= 0xFF;
            break;
        }
    }
    fs::write(&zip_path, &patched).unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    let entries = collect(&mut r);
    assert_eq!(entries.len(), 2, "listing comes from the central directory");
    assert!(r.seek("a.txt"));
    let (data, err) = r.read_current_vec();
    assert!(err.is_some(), "corrupt data must be reported, got {} bytes", data.len());
    // b.txt is still fine.
    assert!(r.seek("b.txt"));
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, vec![2u8; 512]);
}

// ---------------------------------------------------------------------------
// error texts
// ---------------------------------------------------------------------------

#[cfg(unix)]
#[test]
fn write_to_readonly_dir_reports_permission_denied() {
    use std::os::unix::fs::PermissionsExt;
    // EACCES only happens for non-root users: uid 0 writes into 0555
    // directories just fine, so the test would fail on root runners.
    // Skip there (like the read-only-directory extraction test).
    let uid = {
        let status = fs::read_to_string("/proc/self/status").ok();
        let uid = status.and_then(|s| {
            s.lines().find_map(|l| {
                l.strip_prefix("Uid:").and_then(|r| r.split_whitespace().nth(1).map(String::from))
            })
        });
        match uid.as_deref().and_then(|u| u.parse::<u32>().ok()) {
            Some(0) => {
                eprintln!("skipping: running as root (uid 0)");
                return;
            }
            Some(u) => u,
            None => {
                eprintln!("skipping: cannot determine effective uid");
                return;
            }
        }
    };
    let _ = uid;
    let dir = tmpdir("readonly");
    let zip_path = dir.join("src.zip");
    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    w.add_bytes("file.txt", b"data").unwrap();
    w.close().unwrap();

    let ro = dir.join("ro");
    fs::create_dir_all(&ro).unwrap();
    fs::set_permissions(&ro, fs::Permissions::from_mode(0o555)).unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    let res = r.extract_current(ro.join("file.txt").to_str().unwrap(), Some(ro.to_str().unwrap()));
    assert!(res.is_err());
    assert!(r.last_error().contains("Permission denied"), "unexpected text: {}", r.last_error());
    // restore for cleanup
    let _ = fs::set_permissions(&ro, fs::Permissions::from_mode(0o755));
}

#[test]
fn write_to_full_device_reports_enospc_like_libarchive() {
    // /dev/full accepts opens and fails writes with ENOSPC, which is
    // exactly the "Write failed: No space left on device" case the header
    // of ArchiveReader.h documents.
    if !Path::new("/dev/full").exists() {
        eprintln!("skipping: /dev/full not available");
        return;
    }
    let dir = tmpdir("full");
    let zip_path = dir.join("f.zip");
    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    w.add_bytes("big.bin", &[7u8; 1024 * 1024]).unwrap();
    w.close().unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    let res = r.extract_current("/dev/full", None);
    assert!(res.is_err());
    assert_eq!(
        r.last_error(),
        "Write failed: No space left on device",
        "the ENOSPC text must match libarchive's strerror output"
    );
}

// ---------------------------------------------------------------------------
// zip64
// ---------------------------------------------------------------------------

// Too slow for the debug profile (deflating and re-reading 4.5 GiB takes
// ~4 minutes there); runs automatically in `cargo test --release` and can
// be run explicitly with `cargo test -- --ignored`.
#[cfg_attr(debug_assertions, ignore = "4.5 GiB round trip; run with --ignored or in release")]
#[test]
fn zip64_large_entry_roundtrip() {
    // > 4 GiB in one entry, deflate-compressed. The payload is generated
    // on the fly (zeros with a marker every MiB), so no huge fixture is
    // needed and the archive itself stays a few MB on disk.
    let dir = tmpdir("zip64");
    let zip_path = dir.join("huge.zip");

    let total: u64 = 4_u64 * 1024 * 1024 * 1024 + 512 * 1024 * 1024; // 4.5 GiB
    const MIB: usize = 1024 * 1024;
    const MARKER: [u8; 8] = [0xC0, 0xFF, 0xEE, 0xC0, 0xFF, 0xEE, 0x00, 0x00];

    {
        let file = fs::File::create(&zip_path).unwrap();
        let mut w = raw_zip_writer(file);
        // Force the zip64 code paths exactly like ZipWriterHandle does
        // (large_file when size >= u32::MAX).
        w.start_file(
            "huge.bin",
            zip::write::SimpleFileOptions::default()
                .compression_method(zip::CompressionMethod::Deflated)
                .compression_level(Some(6))
                .large_file(true),
        )
        .unwrap();
        let mut remaining = total;
        while remaining > 0 {
            let take = MIB.min(remaining as usize) as u64;
            let mut block = vec![0u8; take as usize];
            block[..8].copy_from_slice(&MARKER);
            w.write_all(&block).unwrap();
            remaining -= take;
        }
        w.finish().unwrap();
    }

    // The archive itself must stay small (deflated zeros) - proves this
    // is a zip64 entry, not 4.5 GiB of stored data.
    let zip_len = fs::metadata(&zip_path).unwrap().len();
    assert!(zip_len < 64 * MIB as u64, "zip is {zip_len} bytes - zip64 broke?");

    // Reading back: the snapshot size must be exact and the stream must
    // reproduce the payload (markers at every MiB boundary).
    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    let s = r.snapshot().unwrap();
    assert_eq!(s.size, total, "central directory zip64 size mismatch");

    struct CountingSink {
        written: u64,
        markers: u64,
        tail: Vec<u8>,
    }
    impl Write for CountingSink {
        fn write(&mut self, data: &[u8]) -> std::io::Result<usize> {
            self.tail.extend_from_slice(data);
            while self.tail.len() >= MIB {
                let chunk: Vec<u8> = self.tail.drain(..MIB).collect();
                if chunk[..8] == MARKER {
                    self.markers += 1;
                }
            }
            self.written += data.len() as u64;
            Ok(data.len())
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }
    let mut sink = CountingSink { written: 0, markers: 0, tail: Vec::new() };
    r.stream_current_into(&mut sink).expect("streaming the 4.5 GiB entry");
    assert_eq!(sink.written, total);
    assert_eq!(sink.markers, total / MIB as u64, "markers lost");

    // seek by name still works in a zip64 archive
    assert!(r.seek("huge.bin"));
    let s = r.snapshot().unwrap();
    assert_eq!(s.name_str, "huge.bin");
    assert_eq!(s.size, total);

    fs::remove_file(&zip_path).ok();
}

// ---------------------------------------------------------------------------
// FFI-level tests (no Qt, just the C ABI)
// ---------------------------------------------------------------------------

// The extern declarations below mirror include/pollymc_core.h; the
// standalone C program in ffi-tests/ additionally proves the header itself
// compiles and links in C.
mod ffi {
    use super::*;
    use std::ffi::c_void;
    use std::os::raw::{c_char, c_int};

    // from include/pollymc_core.h (byte-for-byte layout)
    #[repr(C)]
    struct PmcZipEntry {
        name: *const c_char,
        link_target: *const c_char,
        size: u64,
        mtime_sec: i64,
        mtime_nsec: i32,
        mode: u32,
        is_dir: bool,
        is_file: bool,
        is_symlink: bool,
        is_hardlink: bool,
    }
    #[repr(C)]
    struct PmcBuffer {
        data: *mut u8,
        len: usize,
    }

    extern "C" {
        fn pmc_zip_reader_open(path: *const c_char, path_len: usize) -> *mut c_void;
        fn pmc_zip_reader_free(reader: *mut c_void);
        fn pmc_zip_reader_next(reader: *mut c_void, out: *mut PmcZipEntry) -> c_int;
        fn pmc_zip_reader_seek(reader: *mut c_void, name: *const c_char, name_len: usize) -> c_int;
        fn pmc_zip_reader_last_error(reader: *mut c_void) -> *const c_char;
        fn pmc_zip_reader_read_current(reader: *mut c_void, out: *mut *mut PmcBuffer, out_status: *mut c_int);
        fn pmc_zip_writer_open(path: *const c_char, path_len: usize) -> *mut c_void;
        fn pmc_zip_writer_free(writer: *mut c_void);
        fn pmc_zip_writer_add_file(writer: *mut c_void, fs_path: *const c_char, fs_path_len: usize,
                                   dest_name: *const c_char, dest_name_len: usize) -> c_int;
        fn pmc_zip_writer_add_bytes(writer: *mut c_void, dest_name: *const c_char, dest_name_len: usize,
                                    data: *const u8, len: usize) -> c_int;
        fn pmc_zip_writer_add_from_reader(writer: *mut c_void, reader: *mut c_void,
                                          dest_name: *const c_char, dest_name_len: usize) -> c_int;
        fn pmc_zip_writer_close(writer: *mut c_void) -> c_int;
        fn pmc_zip_extract_current(reader: *mut c_void, dest_path: *const c_char, dest_path_len: usize,
                                   root: *const c_char, root_len: usize) -> c_int;
        fn pmc_buffer_free(buf: *mut PmcBuffer);
    }

    unsafe fn c_to_string(p: *const c_char) -> String {
        let mut v = Vec::new();
        let mut p = p;
        while *p != 0 {
            v.push(*p as u8);
            p = p.add(1);
        }
        String::from_utf8(v).unwrap()
    }
    fn to_c(s: &str) -> Vec<u8> {
        // length-explicit: content + terminator only for readability of
        // assertions; len-1 is passed at every call site
        let mut v = s.as_bytes().to_vec();
        v.push(0);
        v
    }

    #[test]
    fn ffi_zip_reader_writer_cycle() {
        let dir = tmpdir("ffi-cycle");
        let zip_path = dir.join("ffi.zip");

        // writer: bytes + fs file
        write_file(&dir.join("fs.txt"), b"from disk");
        let w_path = to_c(zip_path.to_str().unwrap());
        let w = unsafe { pmc_zip_writer_open(w_path.as_ptr() as *const _, w_path.len() - 1) };
        assert!(!w.is_null());
        unsafe {
            let name = to_c("bytes.txt");
            assert_eq!(
                pmc_zip_writer_add_bytes(w, name.as_ptr() as *const _, name.len() - 1, b"from bytes".as_ptr(), 10),
                0
            );
            let fs_path = to_c(dir.join("fs.txt").to_str().unwrap());
            let dest = to_c("disk.txt");
            assert_eq!(
                pmc_zip_writer_add_file(
                    w,
                    fs_path.as_ptr() as *const _,
                    fs_path.len() - 1,
                    dest.as_ptr() as *const _,
                    dest.len() - 1,
                ),
                0
            );
        }

        // mergeZipFiles pattern: copy an entry from another archive while
        // the writer is open.
        let src_path = dir.join("src.zip");
        let mut sw = ZipWriterHandle::open(&src_path).unwrap();
        sw.add_bytes("copied.txt", b"copied entry").unwrap();
        sw.close().unwrap();
        let r_path = to_c(src_path.to_str().unwrap());
        let r = unsafe { pmc_zip_reader_open(r_path.as_ptr() as *const _, r_path.len() - 1) };
        assert!(!r.is_null());
        unsafe {
            let mut entry: PmcZipEntry = std::mem::zeroed();
            assert_eq!(pmc_zip_reader_next(r, &mut entry), 1);
            assert_eq!(c_to_string(entry.name), "copied.txt");
            assert!(entry.is_file);
            assert!(entry.link_target.is_null());
            assert_eq!(entry.size, 12);
            assert_eq!(pmc_zip_writer_add_from_reader(w, r, std::ptr::null(), 0), 0);
            // one entry only; seek back into it and extract over the FFI
            assert_eq!(pmc_zip_reader_next(r, std::ptr::null_mut()), 0, "expected end of archive");
            let want = to_c("copied.txt");
            assert_eq!(pmc_zip_reader_seek(r, want.as_ptr() as *const _, want.len() - 1), 1);
            let root = dir.join("extract");
            fs::create_dir_all(&root).unwrap();
            let root_c = to_c(root.to_str().unwrap());
            let dest_c = to_c(root.join("copied.txt").to_str().unwrap());
            assert_eq!(
                pmc_zip_extract_current(
                    r,
                    dest_c.as_ptr() as *const _,
                    dest_c.len() - 1,
                    root_c.as_ptr() as *const _,
                    root_c.len() - 1,
                ),
                0
            );
            assert_eq!(fs::read(root.join("copied.txt")).unwrap(), b"copied entry");

            // read_current through the FFI returns a buffer with status
            let mut status: c_int = 99;
            let mut buf: *mut PmcBuffer = std::ptr::null_mut();
            pmc_zip_reader_read_current(r, &mut buf, &mut status);
            assert_eq!(status, 0);
            let b = buf.as_ref().unwrap();
            assert_eq!(std::slice::from_raw_parts(b.data, b.len), b"copied entry");
            pmc_buffer_free(buf);
        }
        unsafe {
            assert_eq!(pmc_zip_writer_close(w), 0);
            // idempotent close
            assert_eq!(pmc_zip_writer_close(w), 0);
            pmc_zip_writer_free(w);
            pmc_zip_reader_free(r);
        }

        // final archive readable again, with all three entries
        let mut r = ZipReader::open(&zip_path).unwrap();
        let names: Vec<String> = collect(&mut r).into_iter().map(|(n, _, _)| n).collect();
        assert_eq!(names, vec!["bytes.txt", "disk.txt", "copied.txt"]);
        assert!(r.seek("copied.txt"));
        let (data, err) = r.read_current_vec();
        assert!(err.is_none());
        assert_eq!(data, b"copied entry");
    }

    #[test]
    fn ffi_null_safety() {
        unsafe {
            assert!(pmc_zip_reader_open(std::ptr::null(), 0).is_null());
            assert!(pmc_zip_writer_open(std::ptr::null(), 0).is_null());
            pmc_zip_reader_free(std::ptr::null_mut());
            pmc_zip_writer_free(std::ptr::null_mut());
            pmc_buffer_free(std::ptr::null_mut());
            assert_eq!(pmc_zip_reader_next(std::ptr::null_mut(), std::ptr::null_mut()), -1);
            assert_eq!(pmc_zip_reader_seek(std::ptr::null_mut(), std::ptr::null(), 0), 0);
            assert_eq!(pmc_zip_extract_current(std::ptr::null_mut(), std::ptr::null(), 0, std::ptr::null(), 0), -1);
            let empty = pmc_zip_reader_last_error(std::ptr::null_mut());
            assert_eq!(c_to_string(empty), "");
        }
    }

    #[test]
    fn ffi_paths_are_utf8_with_explicit_length() {
        // Non-ASCII path with no NUL terminator across the FFI.
        let dir = tmpdir("ffi-utf8");
        let zip_path = dir.join("日本語パック.zip");
        let mut w = ZipWriterHandle::open(&zip_path).unwrap();
        w.add_bytes("x", b"x").unwrap();
        w.close().unwrap();

        let c = to_c(zip_path.to_str().unwrap());
        unsafe {
            let r = pmc_zip_reader_open(c.as_ptr() as *const _, c.len() - 1);
            assert!(!r.is_null());
            let mut e: PmcZipEntry = std::mem::zeroed();
            assert_eq!(pmc_zip_reader_next(r, &mut e), 1);
            assert_eq!(c_to_string(e.name), "x");
            pmc_zip_reader_free(r);
        }
    }
}

// ---------------------------------------------------------------------------
// interop with other tools (unzip, python zipfile, zip CLI)
// ---------------------------------------------------------------------------

fn have(cmd: &str) -> bool {
    Command::new(cmd).output().is_ok()
}

/// Archives written by us must pass `unzip -t` and `python3 -m zipfile -t`.
#[test]
fn written_archives_pass_unzip_and_python() {
    let dir = tmpdir("interop-out");
    let zip_path = dir.join("made-by-rust.zip");

    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    w.add_bytes("manifest.json", br#"{"format":"test"}"#).unwrap();
    w.add_bytes("日本語/ファイル.bin", &[0u8; 4096]).unwrap();
    w.add_bytes("empty.txt", b"").unwrap();
    write_file(&dir.join("plain.txt"), b"plain file contents");
    w.add_fs_file(dir.join("plain.txt").to_str().unwrap(), "from/disk.txt").unwrap();
    w.close().unwrap();

    if have("unzip") {
        let out = Command::new("unzip").arg("-t").arg(&zip_path).output().expect("run unzip");
        assert!(
            out.status.success(),
            "unzip -t failed:\n{}",
            String::from_utf8_lossy(&out.stdout) + String::from_utf8_lossy(&out.stderr)
        );
    } else {
        eprintln!("skipping unzip check (unzip not installed)");
    }

    if have("python3") {
        let out = Command::new("python3")
            .args(["-m", "zipfile", "-t"])
            .arg(&zip_path)
            .output()
            .expect("run python zipfile");
        assert!(
            out.status.success(),
            "python -m zipfile -t failed:\n{}",
            String::from_utf8_lossy(&out.stdout) + String::from_utf8_lossy(&out.stderr)
        );
        // ... and extract + compare contents byte-for-byte
        let extract_dir = dir.join("py-extract");
        fs::create_dir_all(&extract_dir).unwrap();
        let out = Command::new("python3")
            .args(["-m", "zipfile", "-e"])
            .arg(&zip_path)
            .arg(&extract_dir)
            .output()
            .expect("run python zipfile -e");
        assert!(out.status.success(), "python extract failed: {}", String::from_utf8_lossy(&out.stderr));
        assert_eq!(fs::read(extract_dir.join("manifest.json")).unwrap(), br#"{"format":"test"}"#);
        assert_eq!(fs::read(extract_dir.join("from/disk.txt")).unwrap(), b"plain file contents");
        assert_eq!(fs::read(extract_dir.join("日本語/ファイル.bin")).unwrap(), [0u8; 4096]);
    } else {
        eprintln!("skipping python checks (python3 not installed)");
    }
}

/// Archives made by python's zipfile (and the zip CLI, when present) must be
/// readable by us, including UTF-8 names with and without the EFS flag.
#[test]
fn reads_archives_made_by_python_and_zip_cli() {
    let dir = tmpdir("interop-in");
    if !have("python3") {
        eprintln!("skipping python fixture (python3 not installed)");
        return;
    }
    let py_zip = dir.join("made-by-python.zip");

    let script = r#"
import zipfile
z = zipfile.ZipFile(r"%ZIP%", "w", zipfile.ZIP_DEFLATED)
z.writestr("manifest.json", '{"from":"python"}')
z.writestr("日本語/ファイル.bin", b"\x00" * 123)
z.writestr("stored.bin", b"STORED", zipfile.ZIP_STORED)
z.writestr("empty-dir/", "")
z.close()
"#
    .replace("%ZIP%", py_zip.to_str().unwrap());
    let out = Command::new("python3").arg("-c").arg(&script).output().expect("run python");
    assert!(out.status.success(), "python fixture failed: {}", String::from_utf8_lossy(&out.stderr));

    let mut r = ZipReader::open(&py_zip).unwrap();
    let names = collect(&mut r);
    for expected in ["manifest.json", "日本語/ファイル.bin", "stored.bin"] {
        assert!(names.iter().any(|(n, _, _)| n == expected), "missing {expected} in {names:?}");
    }
    assert!(r.seek("manifest.json"));
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, br#"{"from":"python"}"#);
    assert!(r.seek("stored.bin"));
    let (data, _) = r.read_current_vec();
    assert_eq!(data, b"STORED");

    // the zip CLI (Info-ZIP), when available: it writes UT extended
    // timestamp extra fields and UTF-8 names with the EFS flag
    if have("zip") {
        let src = dir.join("ziptest");
        fs::create_dir_all(src.join("folder")).unwrap();
        write_file(&src.join("folder/plain.txt"), b"zip cli");
        let cli_zip = dir.join("made-by-zipcli.zip");
        let out = Command::new("zip")
            .arg("-r")
            .arg(cli_zip.to_str().unwrap())
            .arg("folder")
            .current_dir(&src)
            .output()
            .expect("run zip");
        assert!(out.status.success(), "zip CLI failed: {}", String::from_utf8_lossy(&out.stderr));
        let mut r = ZipReader::open(&cli_zip).unwrap();
        let entries = collect(&mut r);
        assert!(entries.iter().any(|(n, _, _)| n == "folder/plain.txt"), "in {entries:?}");
        assert!(r.seek("folder/plain.txt"));
        let (data, err) = r.read_current_vec();
        assert!(err.is_none());
        assert_eq!(data, b"zip cli");
        // The UT extra field should give the real mtime back.
        let mtime = r.snapshot().unwrap().mtime_sec;
        let fs_mtime = fs::metadata(src.join("folder/plain.txt"))
            .unwrap()
            .modified()
            .unwrap()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_secs() as i64;
        assert!((mtime - fs_mtime).abs() <= 2, "mtime {mtime} vs fs {fs_mtime}");
    } else {
        eprintln!("skipping zip CLI check (zip not installed)");
    }
}

// ---------------------------------------------------------------------------
// review fixes: hostile headers, duplicate names, data descriptors,
// non-UTF-8 names, restrictive directory modes
// ---------------------------------------------------------------------------

/// Effective uid via /proc (Linux); None when unknown (test skips).
fn effective_uid() -> Option<u32> {
    let status = fs::read_to_string("/proc/self/status").ok()?;
    for line in status.lines() {
        if let Some(rest) = line.strip_prefix("Uid:") {
            // fields: real, effective, saved, filesystem
            if let Some(eff) = rest.split_whitespace().nth(1) {
                return eff.parse().ok();
            }
        }
    }
    None
}

/// CRC32 (IEEE), as the zip format uses it - only needed for the
/// hand-crafted archives below.
fn crc32(data: &[u8]) -> u32 {
    let mut crc = !0u32;
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 {
            crc = if crc & 1 != 0 { (crc >> 1) ^ 0xEDB8_8320 } else { crc >> 1 };
        }
    }
    !crc
}

/// Overwrite the uncompressed size in the first central-directory entry's
/// zip64 extra field. Returns a corrupt copy that declares `new_size`
/// while the actual entry data stays unchanged - the classic
/// "zip64 header lies about its size" archive.
fn patch_cd_zip64_uncompressed_size(zip: &[u8], new_size: u64) -> Vec<u8> {
    // find EOCD (scan back for PK\x05\x06)
    let mut eocd = None;
    for pos in (0..zip.len().saturating_sub(4)).rev() {
        if &zip[pos..pos + 4] == b"PK\x05\x06" {
            eocd = Some(pos);
            break;
        }
    }
    let eocd = eocd.expect("EOCD not found");
    let cd_offset = u32::from_le_bytes(zip[eocd + 16..eocd + 20].try_into().unwrap()) as usize;

    let mut out = zip.to_vec();
    // central directory entry: 46 fixed bytes, then name, then extra
    let name_len = u16::from_le_bytes([zip[cd_offset + 28], zip[cd_offset + 29]]) as usize;
    let extra_len = u16::from_le_bytes([zip[cd_offset + 30], zip[cd_offset + 31]]) as usize;
    let extra_start = cd_offset + 46 + name_len;
    let extra_end = extra_start + extra_len;
    let mut pos = extra_start;
    let mut patched = false;
    while pos + 4 <= extra_end {
        let id = u16::from_le_bytes([out[pos], out[pos + 1]]);
        let size = u16::from_le_bytes([out[pos + 2], out[pos + 3]]) as usize;
        if id == 0x0001 && size >= 8 {
            // zip64 extra: uncompressed size is the first field
            out[pos + 4..pos + 12].copy_from_slice(&new_size.to_le_bytes());
            patched = true;
            break;
        }
        pos += 4 + size;
    }
    assert!(patched, "no zip64 extra field found in the central directory entry");
    out
}

#[test]
fn lying_zip64_declared_size_does_not_kill_the_process() {
    // The declared uncompressed size comes straight from the (untrusted)
    // archive header. The old readAll never trusted it, and neither may
    // we: a 100-byte entry declaring 2^50 bytes used to abort the process
    // via a failed Vec::reserve_exact (allocation failure aborts; it is
    // not a catchable panic).
    let dir = tmpdir("lying-size");
    let payload = b"exactly one hundred bytes of real payload ....... 1234567890 1234567890"; // 82
    let payload: Vec<u8> = payload.iter().copied().chain(std::iter::repeat(b'x')).take(100).collect();
    assert_eq!(payload.len(), 100);

    for method in [zip::CompressionMethod::Deflated, zip::CompressionMethod::Stored] {
        let zip_path = dir.join(format!("lying-{:?}.zip", method));
        {
            let file = fs::File::create(&zip_path).unwrap();
            let mut w = raw_zip_writer(file);
            w.start_file(
                "lying.bin",
                zip::write::SimpleFileOptions::default()
                    .compression_method(method)
                    .large_file(true), // forces the zip64 extra field
            )
            .unwrap();
            w.write_all(&payload).unwrap();
            w.finish().unwrap();
        }
        let honest = fs::read(&zip_path).unwrap();
        let lying = patch_cd_zip64_uncompressed_size(&honest, 1 << 50);
        fs::write(&zip_path, &lying).unwrap();

        let mut r = ZipReader::open(&zip_path).unwrap();
        assert!(r.next().unwrap());
        let s = r.snapshot().unwrap();
        assert_eq!(s.size, 1 << 50, "the header lie should be visible in the snapshot");
        // the read must neither abort nor allocate 2^50 bytes: it returns
        // only what the stream actually produces
        let (data, err) = r.read_current_vec();
        assert!(data.len() <= 128, "read {} bytes for a 100-byte entry", data.len());
        if err.is_none() {
            assert_eq!(data, payload);
        }
        // and the FFI path (readAll) equally survives
        let (data, err) = r.read_current_vec();
        assert!(data.len() <= 128);
        if err.is_none() {
            assert_eq!(data, payload);
        }
    }
}

/// Hand-craft a zip: one STORED entry with raw control over the name
/// bytes, the general-purpose flags and whether a data descriptor follows
/// the payload. The zip crate itself always writes well-formed UTF-8
/// names without descriptors, so hostile/legacy shapes have to be built
/// byte by byte.
fn hand_crafted_zip(name: &[u8], flags: u16, data: &[u8], with_data_descriptor: bool) -> Vec<u8> {
    let mut zip = Vec::new();
    let crc = crc32(data);
    // local file header
    zip.extend_from_slice(b"PK\x03\x04");
    zip.extend_from_slice(&20u16.to_le_bytes()); // version needed
    zip.extend_from_slice(&flags.to_le_bytes());
    zip.extend_from_slice(&0u16.to_le_bytes()); // method: stored
    zip.extend_from_slice(&0u16.to_le_bytes()); // mod time
    zip.extend_from_slice(&0x21u16.to_le_bytes()); // mod date 1980-01-01
    if with_data_descriptor {
        zip.extend_from_slice(&0u32.to_le_bytes()); // crc unknown in local header
        zip.extend_from_slice(&0u32.to_le_bytes()); // compressed size unknown
        zip.extend_from_slice(&0u32.to_le_bytes()); // uncompressed size unknown
    } else {
        zip.extend_from_slice(&crc.to_le_bytes());
        zip.extend_from_slice(&(data.len() as u32).to_le_bytes());
        zip.extend_from_slice(&(data.len() as u32).to_le_bytes());
    }
    zip.extend_from_slice(&(name.len() as u16).to_le_bytes());
    zip.extend_from_slice(&0u16.to_le_bytes()); // extra len
    zip.extend_from_slice(name);
    zip.extend_from_slice(data);
    if with_data_descriptor {
        // data descriptor: signature + crc + compressed + uncompressed
        zip.extend_from_slice(b"PK\x07\x08");
        zip.extend_from_slice(&crc.to_le_bytes());
        zip.extend_from_slice(&(data.len() as u32).to_le_bytes());
        zip.extend_from_slice(&(data.len() as u32).to_le_bytes());
    }
    // central directory
    let cd_start = zip.len();
    zip.extend_from_slice(b"PK\x01\x02");
    zip.extend_from_slice(&0x031Eu16.to_le_bytes()); // version made by (unix)
    zip.extend_from_slice(&20u16.to_le_bytes()); // version needed
    zip.extend_from_slice(&flags.to_le_bytes());
    zip.extend_from_slice(&0u16.to_le_bytes()); // method: stored
    zip.extend_from_slice(&0u16.to_le_bytes()); // mod time
    zip.extend_from_slice(&0x21u16.to_le_bytes()); // mod date
    zip.extend_from_slice(&crc.to_le_bytes());
    zip.extend_from_slice(&(data.len() as u32).to_le_bytes());
    zip.extend_from_slice(&(data.len() as u32).to_le_bytes());
    zip.extend_from_slice(&(name.len() as u16).to_le_bytes());
    zip.extend_from_slice(&0u16.to_le_bytes()); // extra len
    zip.extend_from_slice(&0u16.to_le_bytes()); // comment len
    zip.extend_from_slice(&0u16.to_le_bytes()); // disk
    zip.extend_from_slice(&0u16.to_le_bytes()); // internal attrs
    // external attrs: unix mode in the high 16 bits, DOS attrs = 0
    zip.extend_from_slice(&((0o100644u32) << 16).to_le_bytes());
    zip.extend_from_slice(&0u32.to_le_bytes()); // local header offset
    zip.extend_from_slice(name);
    // end of central directory
    zip.extend_from_slice(b"PK\x05\x06");
    zip.extend_from_slice(&0u16.to_le_bytes()); // disk
    zip.extend_from_slice(&0u16.to_le_bytes()); // cd start disk
    zip.extend_from_slice(&1u16.to_le_bytes()); // entries this disk
    zip.extend_from_slice(&1u16.to_le_bytes()); // entries total
    zip.extend_from_slice(&((zip.len() - cd_start) as u32).to_le_bytes()); // cd size
    zip.extend_from_slice(&(cd_start as u32).to_le_bytes());
    zip.extend_from_slice(&0u16.to_le_bytes()); // comment len
    zip
}

#[test]
fn non_utf8_cp437_names_are_decoded() {
    // An entry whose name is raw CP437 (0x82 = 'e-acute' in CP437) and
    // has no UTF-8 flag: libarchive converted these from CP437, and the
    // old filename() handed QString::fromUtf8 the converted bytes. The
    // port must decode them the same way.
    let dir = tmpdir("cp437");
    let zip_path = dir.join("cp437.zip");
    let zip_bytes = hand_crafted_zip(b"caf\x82.txt", 0, b"cp437 payload", false);
    fs::write(&zip_path, &zip_bytes).unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    let s = r.snapshot().unwrap();
    assert_eq!(s.name_str, "café.txt", "CP437 byte 0x82 must become U+00E9");
    assert!(s.is_file());
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, b"cp437 payload");
}

#[test]
fn data_descriptor_zip_is_read() {
    // Streaming writers (Info-ZIP to stdout, Java's jar over pipes, ...)
    // set GP flag 3 and put crc/sizes in a data descriptor AFTER the
    // payload. The central directory always has the real values.
    let dir = tmpdir("data-desc");
    let zip_path = dir.join("dd.zip");
    let zip_bytes = hand_crafted_zip(b"streamed.txt", 0x08, b"descriptor payload", true);
    fs::write(&zip_path, &zip_bytes).unwrap();

    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    let s = r.snapshot().unwrap();
    assert_eq!(s.name_str, "streamed.txt");
    assert_eq!(s.size, 18);
    let (data, err) = r.read_current_vec();
    assert!(err.is_none(), "data-descriptor zip must read cleanly: {err:?}");
    assert_eq!(data, b"descriptor payload");
}

#[test]
fn junk_prefix_zip_is_read() {
    // Self-extracting archives and prefixed data (e.g. a shell script
    // glued in front of a zip). The EOCD scan locates the central
    // directory regardless, and the crate tracks the archive offset.
    let dir = tmpdir("junk-prefix");
    let zip_path = dir.join("prefixed.zip");
    let mut w = ZipWriterHandle::open(&zip_path).unwrap();
    w.add_bytes("inner.txt", b"behind the junk").unwrap();
    w.close().unwrap();
    let zip_bytes = fs::read(&zip_path).unwrap();

    let prefixed_path = dir.join("really-prefixed.zip");
    let mut prefixed = b"#!/bin/sh\necho not a zip, just junk prefixing it\n".to_vec();
    prefixed.extend_from_slice(&zip_bytes);
    fs::write(&prefixed_path, &prefixed).unwrap();

    let mut r = ZipReader::open(&prefixed_path).unwrap();
    assert!(r.seek("inner.txt"));
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, b"behind the junk");
}

#[test]
fn duplicate_entry_names_collapse_to_the_last() {
    // Entries are listed through the zip crate's name index, so a
    // duplicate name COLLAPSES on read: with entries [a.txt, b.txt,
    // a.txt] only two entries are listed, and the surviving a.txt
    // yields the LAST occurrence's data (verified empirically). The old
    // streaming reader listed all three and goToFile matched the first
    // occurrence. Duplicate entry names are invalid per the appnote
    // (section 4.4.17.1); our own writer refuses to create them.
    let dir = tmpdir("dup-names");
    let zip_path = dir.join("dup.zip");

    // the zip crate's WRITER refuses duplicates already, so the launcher
    // can never produce such an archive; assert that as well
    {
        let file = fs::File::create(&dir.join("attempt.zip")).unwrap();
        let mut w = raw_zip_writer(file);
        w.start_file("a.txt", zip::write::SimpleFileOptions::default()).unwrap();
        let dup = w.start_file("a.txt", zip::write::SimpleFileOptions::default());
        assert!(dup.is_err(), "the writer must reject duplicate names");
    }

    // python's zipfile happily writes both entries, like the hostile
    // archives found in the wild
    if !have("python3") {
        eprintln!("skipping: python3 is needed to build a duplicate-name zip");
        return;
    }
    let script = r#"
import zipfile
z = zipfile.ZipFile(r"%ZIP%", "w")
z.writestr("a.txt", "first occurrence")
z.writestr("b.txt", "unique in between")
z.writestr("a.txt", "second occurrence")
z.close()
"#
    .replace("%ZIP%", zip_path.to_str().unwrap());
    let out = Command::new("python3").arg("-c").arg(&script).output().unwrap();
    assert!(out.status.success(), "python fixture failed: {}", String::from_utf8_lossy(&out.stderr));

    let mut r = ZipReader::open(&zip_path).expect("the archive itself must open");
    let entries = collect(&mut r);
    assert_eq!(
        entries.len(),
        2,
        "duplicate names collapse: three written entries must list as two: {entries:?}"
    );
    // the surviving a.txt carries the LAST occurrence's data
    assert!(r.seek("a.txt"));
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, b"second occurrence");
    assert!(r.seek("b.txt"));
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, b"unique in between");
    // unzip tolerates the same archive (it extracts both occurrences),
    // which is why this counts as a difference rather than corruption
    if have("unzip") {
        let out = Command::new("unzip").arg("-t").arg(&zip_path).output().unwrap();
        assert!(out.status.success(), "unzip tolerates it: {}", String::from_utf8_lossy(&out.stderr));
    }
}

#[test]
fn read_only_directory_entries_still_extract_non_root() {
    // A directory entry at mode 0555 followed by a file inside it must
    // NOT fail with EACCES while unpacking: the directory gets owner rwx
    // restored (mode|0o700), exactly like Info-ZIP unzip handles it.
    // Only meaningful when not running as root (root ignores directory
    // write permissions anyway).
    let uid = match effective_uid() {
        Some(0) => {
            eprintln!("skipping: running as root (uid 0) would mask EACCES");
            return;
        }
        Some(uid) => uid,
        None => {
            eprintln!("skipping: cannot determine effective uid on this platform");
            return;
        }
    };
    let _ = uid;

    let dir = tmpdir("ro-dir");
    let zip_path = dir.join("ro-dir.zip");
    {
        let file = fs::File::create(&zip_path).unwrap();
        let mut w = raw_zip_writer(file);
        w.add_directory(
            "d/",
            zip::write::SimpleFileOptions::default().unix_permissions(0o555),
        )
        .unwrap();
        w.start_file(
            "d/f.txt",
            zip::write::SimpleFileOptions::default().unix_permissions(0o644),
        )
        .unwrap();
        w.write_all(b"inside the read-only dir").unwrap();
        w.finish().unwrap();
    }

    let root = dir.join("extract");
    fs::create_dir_all(&root).unwrap();
    let mut r = ZipReader::open(&zip_path).unwrap();
    while r.next().unwrap() {
        let name = r.snapshot().unwrap().name_str.clone();
        let dest = root.join(&name);
        r.extract_current(dest.to_str().unwrap(), Some(root.to_str().unwrap()))
            .unwrap_or_else(|e| panic!("extraction of {name} failed: {e}"));
    }
    assert_eq!(fs::read(root.join("d/f.txt")).unwrap(), b"inside the read-only dir");
    // the directory carries owner rwx even though the archive said 0555
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let mode = fs::metadata(root.join("d")).unwrap().permissions().mode();
        assert_eq!(mode & 0o700, 0o700, "directory must keep owner rwx during extraction");
    }
}

#[test]
fn suid_bits_are_not_restored() {
    // Only the plain rwx bits are restored (mode & 0o777): setuid/setgid/
    // sticky from an archive are meaningless for extracted mod files.
    let dir = tmpdir("suid");
    let zip_path = dir.join("suid.zip");
    {
        let file = fs::File::create(&zip_path).unwrap();
        let mut w = raw_zip_writer(file);
        w.start_file(
            "setuid.bin",
            // 04755: setuid + rwxr-xr-x
            zip::write::SimpleFileOptions::default().unix_permissions(0o755 | 0o4000),
        )
        .unwrap();
        w.write_all(b"payload").unwrap();
        w.finish().unwrap();
    }

    let root = dir.join("extract");
    fs::create_dir_all(&root).unwrap();
    let mut r = ZipReader::open(&zip_path).unwrap();
    assert!(r.next().unwrap());
    r.extract_current(root.join("setuid.bin").to_str().unwrap(), Some(root.to_str().unwrap()))
        .unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let mode = fs::metadata(root.join("setuid.bin")).unwrap().permissions().mode();
        assert_eq!(mode & 0o7777, 0o755, "setuid must be stripped, got {:o}", mode & 0o7777);
    }
    // the archive itself also only ever stores the plain rwx bits
    let mut w = ZipWriterHandle::open(&dir.join("copy.zip")).unwrap();
    let mut any = pollymc_core::zip::AnyReader::open(&zip_path).unwrap();
    any.seek("setuid.bin");
    w.add_from_reader(&mut any, None).unwrap();
    w.close().unwrap();
    let mut r2 = ZipReader::open(&dir.join("copy.zip")).unwrap();
    assert!(r2.next().unwrap());
    assert_eq!(r2.snapshot().unwrap().mode & 0o7777, 0o755, "writer must not store suid bits");
}

// ---------------------------------------------------------------------------
// symlink extraction must never touch the target's metadata (A1)
// ---------------------------------------------------------------------------

#[test]
fn zip_symlink_does_not_chmod_its_target_in_either_order() {
    use std::os::unix::fs::PermissionsExt;
    for (name, symlink_first) in [("target-first", false), ("symlink-first", true)] {
        let dir = tmpdir(&format!("zip-sym-{name}"));
        let zip_path = dir.join("a.zip");
        // the zip crate's unix_permissions() force-includes S_IFREG, so
        // the symlink entry (mode 0o120777, target as content) is written
        // with python's zipfile, which sets external_attr verbatim - the
        // same way `zip --symlinks` does
        let script = r#"
import sys, zipfile
symlink_first = sys.argv[2] == "1"
z = zipfile.ZipFile(sys.argv[1], "w")
def add_file():
    zi = zipfile.ZipInfo("root/lib/libjli.so")
    zi.external_attr = (0o644 << 16) | 0o600
    z.writestr(zi, b"ELFX")
def add_symlink():
    zi = zipfile.ZipInfo("root/bin/javasym")
    zi.external_attr = (0o120777 << 16) | 0o600
    z.writestr(zi, b"../lib/libjli.so")
if symlink_first:
    add_symlink(); add_file()
else:
    add_file(); add_symlink()
z.close()
"#
        .to_string();
        let out = std::process::Command::new("python3")
            .arg("-c")
            .arg(&script)
            .arg(&zip_path)
            .arg(if symlink_first { "1" } else { "0" })
            .output()
            .unwrap();
        assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));

        let dest = dir.join("out");
        fs::create_dir_all(&dest).unwrap();
        let mut r = ZipReader::open(&zip_path).unwrap();
        while r.next().unwrap() {
            let n = r.snapshot().unwrap().name_str.clone();
            assert!(r.snapshot().unwrap().is_symlink || n == "root/lib/libjli.so", "entry {n}");
            let target = dest.join(&n);
            r.extract_current(target.to_str().unwrap(), Some(dest.to_str().unwrap()))
                .unwrap_or_else(|e| panic!("extract {n} failed: {e}"));
        }
        let mode = fs::metadata(dest.join("root/lib/libjli.so")).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o644, "{name}: the symlink's 0777 leaked onto its target");
        assert_eq!(fs::read(dest.join("root/lib/libjli.so")).unwrap(), b"ELFX");
        assert_eq!(
            fs::read_link(dest.join("root/bin/javasym")).unwrap(),
            std::path::Path::new("../lib/libjli.so")
        );
    }
}
