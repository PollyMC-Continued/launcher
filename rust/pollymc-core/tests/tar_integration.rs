//! Integration tests for the tar/tar.gz backend of the archive reader
//! (`rust/pollymc-core/src/tar.rs`), plus the format-sniffing layer in
//! zip.rs.
//!
//! Every fixture is cross-checked against the `tar` crate's own
//! `Archive::entries()` listing (the differential test), produced by
//! GNU tar (GNU, ustar and PAX formats) and by python's tarfile, so the
//! hand-sequenced header parser cannot drift from the crate.

use std::fs;
use std::io::Write as _;
use std::os::unix::fs::MetadataExt as _;
use std::path::{Path, PathBuf};
use std::process::Command;

use pollymc_core::zip::{AnyReader, ZipReader};

fn tmpdir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("pmc-tar-tests-{}-{}", name, std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    dir
}

fn have(tool: &str) -> bool {
    Command::new(tool).arg("--version").output().map(|o| o.status.success()).unwrap_or(false)
}

fn tar_available() -> bool {
    have("tar")
}

/// Effective uid via /proc (Linux); None when unknown.
fn effective_uid() -> Option<u32> {
    let status = fs::read_to_string("/proc/self/status").ok()?;
    for line in status.lines() {
        if let Some(rest) = line.strip_prefix("Uid:") {
            if let Some(eff) = rest.split_whitespace().nth(1) {
                return eff.parse().ok();
            }
        }
    }
    None
}

/// (name, is_file, size) of every entry through the public reader;
/// like the C++ parse() it stops at the first read error instead of
/// panicking.
fn listing(r: &mut AnyReader) -> Vec<(String, bool, u64)> {
    let mut out = Vec::new();
    loop {
        match r.next() {
            Ok(true) => {
                let s = r.snapshot().unwrap();
                out.push((s.name_str.clone(), s.is_file(), s.size));
            }
            Ok(false) | Err(()) => break,
        }
    }
    out
}

// ---------------------------------------------------------------------------
// fixture builders
// ---------------------------------------------------------------------------

/// A JDK-like source tree: one top folder, an executable, a non-exec
/// lib, a symlink, a hard link, an optional >100-char path and a
/// non-ASCII name. (`long_path` off for ustar, which cannot store one.)
fn build_jdk_like_tree(base: &Path, long_path: bool) -> PathBuf {
    let root = base.join("jdk-17.0.1+2");
    fs::create_dir_all(root.join("bin")).unwrap();
    fs::create_dir_all(root.join("lib")).unwrap();

    fs::write(root.join("bin/java"), b"#!/bin/sh\nexec java-real\n").unwrap();
    use std::os::unix::fs::PermissionsExt;
    fs::set_permissions(root.join("bin/java"), fs::Permissions::from_mode(0o755)).unwrap();
    let mut elf = vec![0x7f, b'E', b'L', b'F'];
    elf.extend(std::iter::repeat(0u8).take(400));
    fs::write(root.join("lib/libjli.so"), elf).unwrap();

    // symlink: bin/javasym -> ../lib/libjli.so
    std::os::unix::fs::symlink("../lib/libjli.so", root.join("bin/javasym")).unwrap();
    // hard link to bin/java
    std::fs::hard_link(root.join("bin/java"), root.join("bin/java2")).unwrap();

    if long_path {
        let long = "l".repeat(120);
        fs::create_dir_all(root.join(&long)).unwrap();
        fs::write(root.join(&long).join("deep.txt"), b"deep").unwrap();
    }
    // non-ASCII name
    fs::write(root.join("bin/copyright \u{00e9}\u{00fc}\u{00f6}.txt"), b"unicode").unwrap();
    root
}

fn run_tar(dir: &Path, args: &[&str]) {
    let cwd = std::env::current_dir().unwrap();
    std::env::set_current_dir(&dir).unwrap();
    let status = Command::new("tar").args(args).status().unwrap();
    std::env::set_current_dir(cwd).unwrap();
    assert!(status.success(), "tar {} failed", args.join(" "));
}

fn extract_all(archive: &Path, dest: &Path) {
    fs::create_dir_all(dest).unwrap();
    let mut r = AnyReader::open(archive).unwrap();
    while r.next().unwrap() {
        let name = r.snapshot().unwrap().name_str.clone();
        let target = dest.join(&name);
        r.extract_current(target.to_str().unwrap(), Some(dest.to_str().unwrap()))
            .unwrap_or_else(|e| panic!("extract {} failed: {e}", name));
    }
}

// ---------------------------------------------------------------------------
// round trips from real tools
// ---------------------------------------------------------------------------

#[test]
fn tar_gz_roundtrip_from_gnu_tar() {
    if !tar_available() {
        eprintln!("skipping: no system tar");
        return;
    }
    let dir = tmpdir("gnu-tar");
    let root = build_jdk_like_tree(&dir, true);
    let archive = dir.join("jdk.tar.gz");
    // explicit, sorted file list: readdir order (and therefore entry
    // order) differs between machines, and the symlink-permissions
    // regression below is ORDER SENSITIVE - with a list, GNU tar emits
    // exactly this order, every time
    let base = root.file_name().unwrap().to_str().unwrap().to_string();
    let list = dir.join("filelist.txt");
    let long = "l".repeat(120);
    fs::write(
        &list,
        format!(
            "{base}/bin/java\n{base}/bin/java2\n{base}/bin/javasym\n{base}/lib/libjli.so\n{base}/{long}/deep.txt\n{base}/bin/copyright \u{00e9}\u{00fc}\u{00f6}.txt\n"
        ),
    )
    .unwrap();
    run_tar(&dir, &["czf", "jdk.tar.gz", "-T", "filelist.txt"]);

    let mut r = AnyReader::open(&archive).expect("tar.gz must open");
    let entries = listing(&mut r);
    assert!(entries.iter().any(|(n, ..)| n == "jdk-17.0.1+2/bin/java"), "listing: {entries:?}");
    assert!(entries.iter().any(|(n, ..)| n.ends_with("javasym")), "symlink listed");
    assert!(entries.iter().any(|(n, ..)| n.ends_with("java2")), "hardlink listed");
    assert!(entries.iter().any(|(n, ..)| n.contains('\u{00e9}')), "non-ASCII name listed");
    assert!(entries.iter().any(|(n, ..)| n.contains("llll")), "long path listed");

    let dest = dir.join("extract");
    extract_all(&archive, &dest);
    let out = dest.join("jdk-17.0.1+2");
    assert_eq!(fs::read(out.join("bin/java")).unwrap(), b"#!/bin/sh\nexec java-real\n");
    assert_eq!(
        fs::read(out.join("bin/copyright \u{00e9}\u{00fc}\u{00f6}.txt")).unwrap(),
        b"unicode",
        "non-ASCII name must survive"
    );
    use std::os::unix::fs::PermissionsExt;
    assert_eq!(fs::metadata(out.join("bin/java")).unwrap().permissions().mode() & 0o777, 0o755);
    assert_eq!(fs::metadata(out.join("lib/libjli.so")).unwrap().permissions().mode() & 0o777, 0o644);
    assert_eq!(fs::read_link(out.join("bin/javasym")).unwrap(), Path::new("../lib/libjli.so"));
    // hard link restored as a real hard link (same inode)
    let ino1 = fs::metadata(out.join("bin/java")).unwrap().ino();
    let ino2 = fs::metadata(out.join("bin/java2")).unwrap().ino();
    assert_eq!(ino1, ino2, "hard link must share the inode");
}

#[test]
fn tar_gz_roundtrip_from_python_tarfile() {
    let dir = tmpdir("py-tar");
    let root = build_jdk_like_tree(&dir, true);
    let archive = dir.join("py.tgz");
    let script = r#"
import tarfile, sys
with tarfile.open(sys.argv[2], "w:gz", format=tarfile.PAX_FORMAT) as t:
    t.add(sys.argv[1], arcname="jdk-17.0.1+2")
"#
    .to_string();
    let out = Command::new("python3").arg("-c").arg(&script).arg(root).arg(&archive).output().unwrap();
    assert!(out.status.success(), "python fixture failed: {}", String::from_utf8_lossy(&out.stderr));

    let mut r = AnyReader::open(&archive).expect("python tgz must open");
    let entries = listing(&mut r);
    assert!(entries.iter().any(|(n, ..)| n == "jdk-17.0.1+2/bin/java"), "{entries:?}");
    assert!(entries.iter().any(|(n, ..)| n.contains("llll")), "PAX long path: {entries:?}");

    let dest = dir.join("extract");
    extract_all(&archive, &dest);
    assert_eq!(fs::read(dest.join("jdk-17.0.1+2/bin/java")).unwrap(), b"#!/bin/sh\nexec java-real\n");
    let ino1 = fs::metadata(dest.join("jdk-17.0.1+2/bin/java")).unwrap().ino();
    let ino2 = fs::metadata(dest.join("jdk-17.0.1+2/bin/java2")).unwrap().ino();
    assert_eq!(ino1, ino2);
}

#[test]
fn plain_tar_and_ustar_and_gnu_and_pax_formats_all_read() {
    if !tar_available() {
        eprintln!("skipping: no system tar");
        return;
    }
    let dir = tmpdir("formats");
    let long_root = build_jdk_like_tree(&dir, true);
    // ustar cannot store the >100-char path, so that format needs a
    // short tree - in its own directory so the archive names match
    let short_dir = tmpdir("formats-short");
    let short_root = build_jdk_like_tree(&short_dir, false);
    for (format, name, long_ok, root, workdir) in [
        ("gnu", "a-gnu.tar", true, &long_root, &dir),
        ("ustar", "b-ustar.tar", false, &short_root, &short_dir),
        ("pax", "c-pax.tar", true, &long_root, &dir),
        ("gnu", "d-gnu.tgz", true, &long_root, &dir),
        ("pax", "e-pax.tgz", true, &long_root, &dir),
    ] {
        let archive = dir.join(name);
        let arc = archive.to_str().unwrap();
        let base = root.file_name().unwrap().to_str().unwrap();
        let cwd = std::env::current_dir().unwrap();
        std::env::set_current_dir(workdir).unwrap();
        let mut cmd = Command::new("tar");
        cmd.arg("--format").arg(format);
        if name.ends_with(".tgz") {
            cmd.arg("-z");
        }
        let status = cmd.args(["-cf", arc, base]).status().unwrap();
        std::env::set_current_dir(cwd).unwrap();
        assert!(status.success(), "tar --format {format} failed");

        let mut r = AnyReader::open(&archive).unwrap_or_else(|e| panic!("{name} must open: {e}"));
        let entries = listing(&mut r);
        let arcname = format!("{}/bin/java", root.file_name().unwrap().to_str().unwrap());
        assert!(entries.iter().any(|(n, ..)| n == &arcname), "{name}: {entries:?}");
        assert!(entries.iter().any(|(n, ..)| n.contains('\u{00e9}')), "{name} non-ASCII: {entries:?}");
        if long_ok {
            assert!(entries.iter().any(|(n, ..)| n.contains("llll")), "{name} long path: {entries:?}");
        }
    }
}

// ---------------------------------------------------------------------------
// differential listing: my parser vs the tar crate itself
// ---------------------------------------------------------------------------

/// Class char: d=dir, s=symlink, h=hardlink, f=regular, ?=anything else.
fn crate_listing(path: &Path) -> Vec<(String, char)> {
    let file = fs::File::open(path).unwrap();
    let gz = fs::read(path).unwrap().starts_with(&[0x1fu8, 0x8b]);
    let stream: Box<dyn std::io::Read> = if gz {
        Box::new(flate2::read::GzDecoder::new(file))
    } else {
        Box::new(file)
    };
    let mut a = tar::Archive::new(stream);
    let mut out = Vec::new();
    for e in a.entries().unwrap() {
        let e = e.unwrap();
        let c = match e.header().entry_type() {
            tar::EntryType::Directory => 'd',
            tar::EntryType::Symlink => 's',
            tar::EntryType::Link => 'h',
            tar::EntryType::Regular | tar::EntryType::Continuous => 'f',
            _ => '?',
        };
        out.push((e.path().unwrap().to_string_lossy().into_owned(), c));
    }
    out
}

/// My listing must match the tar crate's own listing entry by entry:
/// same order, same names, same entry classes. This is what keeps the
/// hand-sequenced PAX/GNU header handling honest.
fn differential(path: &Path) {
    let norm = |c: char| if matches!(c, 'd' | 's' | 'h' | 'f') { c } else { '?' };
    let expected: Vec<(String, char)> =
        crate_listing(path).into_iter().map(|(n, c)| (n, norm(c))).collect();
    let mut r = AnyReader::open(path).unwrap();
    let mut mine = Vec::new();
    loop {
        match r.next() {
            Ok(true) => {
                let s = r.snapshot().unwrap();
                let c = if s.is_dir {
                    'd'
                } else if s.is_symlink {
                    's'
                } else if r.current_is_hardlink() {
                    'h'
                } else if s.is_file() {
                    'f'
                } else {
                    '?'
                };
                mine.push((s.name_str.clone(), c));
            }
            Ok(false) | Err(()) => break,
        }
    }
    assert_eq!(mine, expected, "listing differs from the tar crate for {}", path.display());
}

#[test]
fn listing_matches_the_tar_crate_on_all_fixtures() {
    if !tar_available() {
        eprintln!("skipping: no system tar");
        return;
    }
    let dir = tmpdir("diff");
    let root = build_jdk_like_tree(&dir, true);
    // ustar cannot store the >100 char path, so that format uses a
    // short tree in its own directory
    let short_dir = tmpdir("diff-short");
    let short_root = build_jdk_like_tree(&short_dir, false);
    for (format, name, z, tree, workdir) in [
        ("gnu", "a-gnu.tar", false, &root, &dir),
        ("ustar", "b-ustar.tar", false, &short_root, &short_dir),
        ("pax", "c-pax.tar", false, &root, &dir),
        ("gnu", "d-gnu.tar.gz", true, &root, &dir),
        ("pax", "e-pax.tgz", true, &root, &dir),
    ] {
        let archive = dir.join(name);
        let arc = archive.to_str().unwrap();
        let base = tree.file_name().unwrap().to_str().unwrap();
        let cwd = std::env::current_dir().unwrap();
        std::env::set_current_dir(workdir).unwrap();
        let mut cmd = Command::new("tar");
        cmd.arg("--format").arg(format);
        if z {
            cmd.arg("-z");
        }
        let status = cmd.args(["-cf", arc, base]).status().unwrap();
        std::env::set_current_dir(cwd).unwrap();
        assert!(status.success());
        differential(&archive);
    }
    // python PAX variant too
    let script = r#"
import tarfile, sys
with tarfile.open(sys.argv[2], "w:gz", format=tarfile.PAX_FORMAT) as t:
    t.add(sys.argv[1], arcname="jdk-17.0.1+2")
"#
    .to_string();
    let pyarc = dir.join("f-python.tgz");
    let out = Command::new("python3").arg("-c").arg(&script).arg(&root).arg(&pyarc).output().unwrap();
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    differential(&pyarc);
}

// ---------------------------------------------------------------------------
// hostile / broken archives
// ---------------------------------------------------------------------------

fn python_tar(archive: &Path, script: &str) {
    let out = Command::new("python3").arg("-c").arg(script).arg(archive).output().unwrap();
    assert!(out.status.success(), "fixture failed: {}", String::from_utf8_lossy(&out.stderr));
}

#[test]
fn zip_slip_entries_are_rejected() {
    let dir = tmpdir("slip");
    let root = dir.join("root");
    fs::create_dir_all(&root).unwrap();
    let archive = dir.join("evil.tar");
    python_tar(
        &archive,
        r#"
import tarfile, sys, io
t = tarfile.open(sys.argv[1], "w")
for name in ("../escape.txt", "/abs/path.txt"):
    ti = tarfile.TarInfo(name)
    ti.size = 3
    t.addfile(ti, io.BytesIO(b"bad"))
t.close()
"#,
    );
    let mut r = AnyReader::open(&archive).unwrap();
    while r.next().unwrap() {
        let name = r.snapshot().unwrap().name_str.clone();
        let target = root.join(&name);
        let err = r
            .extract_current(target.to_str().unwrap(), Some(root.to_str().unwrap()))
            .err()
            .unwrap_or_else(|| panic!("{name} must be rejected"));
        assert!(err.contains("outside"), "{name}: {err}");
    }
    assert!(!dir.join("escape.txt").exists(), "nothing outside the root");
}

#[test]
fn symlink_and_hardlink_escapes_are_rejected() {
    let dir = tmpdir("link-escape");
    let root = dir.join("root");
    fs::create_dir_all(&root).unwrap();
    fs::write(root.join("real.txt"), b"inside").unwrap();
    let archive = dir.join("evil.tar");
    python_tar(
        &archive,
        r#"
import tarfile, sys
t = tarfile.open(sys.argv[1], "w")
ti = tarfile.TarInfo("out.sym")
ti.type = tarfile.SYMTYPE
ti.linkname = "../../outside.txt"
t.addfile(ti)
ti = tarfile.TarInfo("out.hard")
ti.type = tarfile.LNKTYPE
ti.linkname = "../outside.txt"
t.addfile(ti)
t.close()
"#,
    );
    let mut r = AnyReader::open(&archive).unwrap();
    let mut rejected = 0;
    while r.next().unwrap() {
        let name = r.snapshot().unwrap().name_str.clone();
        let target = root.join(&name);
        if r.extract_current(target.to_str().unwrap(), Some(root.to_str().unwrap())).is_err() {
            rejected += 1;
        }
    }
    assert_eq!(rejected, 2, "both link escapes must be rejected");
    assert!(!dir.join("outside.txt").exists());
}

#[test]
fn hardlink_to_missing_target_errors() {
    let dir = tmpdir("hard-missing");
    let root = dir.join("root");
    fs::create_dir_all(&root).unwrap();
    let archive = dir.join("hard.tar");
    python_tar(
        &archive,
        r#"
import tarfile, sys
t = tarfile.open(sys.argv[1], "w")
ti = tarfile.TarInfo("dangling.hard")
ti.type = tarfile.LNKTYPE
ti.linkname = "never-extracted.txt"
t.addfile(ti)
t.close()
"#,
    );
    let mut r = AnyReader::open(&archive).unwrap();
    assert!(r.next().unwrap());
    let err = r
        .extract_current(root.join("dangling.hard").to_str().unwrap(), Some(root.to_str().unwrap()))
        .err()
        .expect("hardlink to a missing target must fail");
    assert!(err.contains("does not exist"), "{err}");
}

#[test]
fn truncated_gzip_and_tar_fail_cleanly() {
    let dir = tmpdir("trunc");
    if tar_available() {
        let root = build_jdk_like_tree(&dir, true);
        run_tar(&dir, &["czf", "full.tar.gz", root.file_name().unwrap().to_str().unwrap()]);
        let full = fs::read(dir.join("full.tar.gz")).unwrap();

        // cut in the middle: entries before the cut survive and the read
        // error is reported once through next() - no panic, no abort
        let cut = dir.join("cut.tar.gz");
        fs::write(&cut, &full[..full.len() / 2]).unwrap();
        let mut r = AnyReader::open(&cut).expect("open of a half gzip stream must succeed");
        let entries = listing(&mut r);
        assert!(!entries.is_empty(), "entries before the cut survive");
        assert!(!r.last_error().is_empty(), "the truncation must be reported: {}", r.last_error());
    }

    // plain tar, trailing bytes cut: the end-of-archive zero block is
    // still there, so the listing is simply CLEAN (a valid shorter tar)
    let plain = dir.join("plain.tar");
    {
        let f = fs::File::create(&plain).unwrap();
        let mut b = tar::Builder::new(f);
        let mut h = tar::Header::new_gnu();
        h.set_size(10);
        h.set_path("file.txt").unwrap();
        h.set_cksum();
        b.append_data(&mut h, "file.txt", &b"0123456789"[..]).unwrap();
        b.finish().unwrap();
    }
    let data = fs::read(&plain).unwrap();
    let cut = dir.join("cut.tar");
    fs::write(&cut, &data[..data.len() - 200]).unwrap();
    let mut r = AnyReader::open(&cut).expect("a tar missing only trailing zeros is valid");
    let entries = listing(&mut r);
    assert!(entries.iter().any(|(n, ..)| n == "file.txt"));
    assert!(r.last_error().is_empty(), "no error: the end marker survived");
    assert!(r.seek("file.txt"));
    let (bytes, err) = r.read_current_vec();
    assert!(err.is_none(), "the entry's data itself is intact: {err:?}");
    assert_eq!(bytes, b"0123456789");

    // plain tar cut inside the PADDING after the data: the entry lists,
    // the listing reports the break, and the intact data still reads
    let cut1 = dir.join("cut1.tar");
    fs::write(&cut1, &data[..512 + 300]).unwrap();
    let mut r = AnyReader::open(&cut1).expect("the first header block is intact");
    let entries = listing(&mut r);
    assert!(entries.iter().any(|(n, ..)| n == "file.txt"));
    assert!(!r.last_error().is_empty(), "broken padding must surface");
    assert!(r.seek("file.txt"));
    let (bytes, err) = r.read_current_vec();
    assert!(err.is_none(), "the 10 data bytes are inside the 300 left");
    assert_eq!(bytes, b"0123456789");

    // cut inside the DATA: listing stops, read gives partial + error
    let cut2 = dir.join("cut2.tar");
    fs::write(&cut2, &data[..512 + 5]).unwrap();
    let mut r = AnyReader::open(&cut2).unwrap();
    let entries = listing(&mut r);
    assert!(entries.iter().any(|(n, ..)| n == "file.txt"));
    assert!(!r.last_error().is_empty());
    assert!(r.seek("file.txt"));
    let (bytes, err) = r.read_current_vec();
    assert_eq!(bytes.len(), 5, "partial data only");
    assert!(err.is_some(), "short read must error");
}

#[test]
fn corrupt_gzip_fails_cleanly() {
    let dir = tmpdir("corrupt-gz");
    let archive = dir.join("a.tar.gz");
    {
        let f = fs::File::create(&archive).unwrap();
        let mut b = tar::Builder::new(flate2::write::GzEncoder::new(f, flate2::Compression::default()));
        let mut h = tar::Header::new_gnu();
        h.set_size(6);
        h.set_path("x.txt").unwrap();
        h.set_cksum();
        b.append_data(&mut h, "x.txt", &b"hello!"[..]).unwrap();
        let mut h2 = tar::Header::new_gnu();
        h2.set_size(6);
        h2.set_path("y.txt").unwrap();
        h2.set_cksum();
        b.append_data(&mut h2, "y.txt", &b"world!"[..]).unwrap();
        b.finish().unwrap();
    }
    let mut data = fs::read(&archive).unwrap();
    // corrupt the middle of the deflate stream (after the gzip header,
    // before the second entry's data)
    let mid = data.len() / 2;
    data[mid] ^= 0xff;
    let broken = dir.join("broken.tar.gz");
    fs::write(&broken, &data).unwrap();

    // Either open fails right away (the first header read chokes on the
    // broken stream) or some read surfaces the error - both are clean
    // failures; what must NOT happen is a panic, abort or a hang.
    match AnyReader::open(&broken) {
        Err(_) => {}
        Ok(mut r) => {
            let mut saw_error = false;
            let entries = listing(&mut r);
            if !r.last_error().is_empty() {
                saw_error = true;
            }
            for (name, _, _) in &entries {
                if r.seek(name) {
                    let (_, err) = r.read_current_vec();
                    if err.is_some() {
                        saw_error = true;
                        break;
                    }
                }
            }
            assert!(saw_error, "corrupt gzip must produce a read error somewhere");
        }
    }
}

#[test]
fn corrupt_gzip_trailer_crc_is_lenient_like_the_old_reader() {
    // The listing stops at the end-of-tar marker before the gzip
    // trailer, so a corrupted CRC there goes unnoticed - the old
    // libarchive reader was lenient the same way (it never read past
    // the end-of-archive block either). This pins the leniency.
    let dir = tmpdir("crc");
    let archive = dir.join("a.tar.gz");
    {
        let f = fs::File::create(&archive).unwrap();
        let mut b = tar::Builder::new(flate2::write::GzEncoder::new(f, flate2::Compression::default()));
        let mut h = tar::Header::new_gnu();
        h.set_size(6);
        h.set_path("x.txt").unwrap();
        h.set_cksum();
        b.append_data(&mut h, "x.txt", &b"hello!"[..]).unwrap();
        b.finish().unwrap();
    }
    let mut data = fs::read(&archive).unwrap();
    let n = data.len();
    data[n - 5] ^= 0xff; // inside the CRC32/ISIZE trailer
    let broken = dir.join("crc-broken.tar.gz");
    fs::write(&broken, &data).unwrap();

    let mut r = AnyReader::open(&broken).unwrap();
    assert!(r.seek("x.txt"));
    let (bytes, err) = r.read_current_vec();
    assert!(err.is_none(), "entry data is intact: {err:?}");
    assert_eq!(bytes, b"hello!");
}

#[test]
fn lying_size_header_returns_partial_data_with_error() {
    // A tar entry declaring a huge size with 100 bytes of real data: no
    // allocation from the declared size, partial data + error.
    let dir = tmpdir("lying-tar");
    let archive = dir.join("lying.tar");
    {
        let f = fs::File::create(&archive).unwrap();
        let mut b = tar::Builder::new(f);
        let mut h = tar::Header::new_gnu();
        h.set_size(100);
        h.set_path("small.txt").unwrap();
        h.set_cksum();
        b.append_data(&mut h, "small.txt", &vec![b'x'; 100][..]).unwrap();
        b.finish().unwrap();
    }
    // patch the 12-octal size field at offset 124 to 0777777777777
    // (68 GiB - the largest lie 11 octal digits can hold)
    let mut data = fs::read(&archive).unwrap();
    data[124..136].copy_from_slice(b"77777777777\0");
    // the checksum covers the size field: recompute and rewrite it
    let sum: u32 = data[..148].iter().chain(&data[156..512]).map(|b| *b as u32).sum::<u32>() + 8 * 32;
    data[148..156].copy_from_slice(format!("{:06o}\0 ", sum).as_bytes());
    let lying = dir.join("lying2.tar");
    fs::write(&lying, &data).unwrap();

    let mut r = AnyReader::open(&lying).unwrap();
    assert!(r.next().unwrap());
    assert_eq!(r.snapshot().unwrap().name_str, "small.txt");
    let (bytes, err) = r.read_current_vec();
    assert!(err.is_some(), "the short read must error");
    // only the bytes the file actually delivers arrive - no giant
    // allocation, no abort (the padding and trailing blocks are read as
    // "data" because the header lie extends the entry's range)
    assert!(bytes.len() < 100 * 1024, "unexpectedly much data: {}", bytes.len());
    assert_eq!(&bytes[..100], &vec![b'x'; 100][..]);
}

#[test]
fn special_entries_are_listed_and_skipped() {
    let dir = tmpdir("special");
    let archive = dir.join("special.tar");
    python_tar(
        &archive,
        r#"
import tarfile, sys, io
t = tarfile.open(sys.argv[1], "w")
ti = tarfile.TarInfo("dev/char")
ti.type = tarfile.CHRTYPE
ti.devmajor = 1
ti.devminor = 3
t.addfile(ti)
ti = tarfile.TarInfo("dev/fifo")
ti.type = tarfile.FIFOTYPE
t.addfile(ti)
ti = tarfile.TarInfo("regular.txt")
ti.size = 5
t.addfile(ti, io.BytesIO(b"12345"))
t.close()
"#,
    );
    let root = dir.join("root");
    fs::create_dir_all(&root).unwrap();
    let mut r = AnyReader::open(&archive).unwrap();
    let mut seen = 0;
    while r.next().unwrap() {
        let name = r.snapshot().unwrap().name_str.clone();
        let is_file = r.snapshot().unwrap().is_file();
        assert!(!is_file || name == "regular.txt", "devices are not files");
        let target = root.join(&name);
        r.extract_current(target.to_str().unwrap(), Some(root.to_str().unwrap()))
            .unwrap_or_else(|e| panic!("special entry {name} must be skipped, not fail: {e}"));
        seen += 1;
    }
    assert_eq!(seen, 3);
    assert!(!root.join("dev/char").exists(), "device node must NOT be created");
    assert!(!root.join("dev/fifo").exists(), "fifo must NOT be created");
    assert_eq!(fs::read(root.join("regular.txt")).unwrap(), b"12345");
}

// ---------------------------------------------------------------------------
// reader semantics on tar
// ---------------------------------------------------------------------------

#[test]
fn gofile_exists_collectfiles_totalsizeof_on_tar() {
    let dir = tmpdir("semantics");
    let archive = dir.join("s.tar.gz");
    python_tar(
        &archive,
        r#"
import tarfile, sys, io
with tarfile.open(sys.argv[1], "w:gz") as t:
    for name, size in (("pkg/a.txt", 10), ("pkg/b.bin", 20), ("pkg/sub/c.txt", 40), ("other.txt", 7)):
        ti = tarfile.TarInfo(name)
        ti.size = size
        t.addfile(ti, io.BytesIO(b"x" * size))
"#,
    );

    // collectFiles(onlyFiles=true) equivalent
    let mut r = AnyReader::open(&archive).unwrap();
    let files = listing(&mut r);
    assert_eq!(files.len(), 4, "{files:?}");

    // totalSizeOf("pkg/")
    let total: u64 = files.iter().filter(|(n, ..)| n.starts_with("pkg/")).map(|(_, _, s)| s).sum();
    assert_eq!(total, 70);

    // goToFile, forward and backward
    let mut r = AnyReader::open(&archive).unwrap();
    assert!(r.seek("pkg/b.bin"));
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data.len(), 20);
    assert!(r.seek("pkg/sub/c.txt"));
    assert!(!r.seek("nope.txt"));
    assert!(r.seek("pkg/a.txt"), "seek must also go backwards (rescan)");
    let (data, _) = r.read_current_vec();
    assert_eq!(data.len(), 10);
}

#[test]
fn extract_with_and_without_root() {
    let dir = tmpdir("root-check");
    let archive = dir.join("r.tar");
    python_tar(
        &archive,
        r#"
import tarfile, sys, io
with tarfile.open(sys.argv[1], "w") as t:
    ti = tarfile.TarInfo("nested/deep/file.txt")
    ti.size = 4
    t.addfile(ti, io.BytesIO(b"data"))
"#,
    );

    // with root (the extractSubDir flow)
    let with_root = dir.join("with-root");
    fs::create_dir_all(&with_root).unwrap();
    let mut r = AnyReader::open(&archive).unwrap();
    assert!(r.next().unwrap());
    r.extract_current(
        with_root.join("nested/deep/file.txt").to_str().unwrap(),
        Some(with_root.to_str().unwrap()),
    )
    .unwrap();
    assert_eq!(fs::read(with_root.join("nested/deep/file.txt")).unwrap(), b"data");

    // without root (the MMCZip::extractFile flow: goToFile + writeFile
    // with no root)
    let no_root = dir.join("no-root");
    fs::create_dir_all(&no_root).unwrap();
    let mut r = AnyReader::open(&archive).unwrap();
    assert!(r.seek("nested/deep/file.txt"));
    r.extract_current(no_root.join("nested/deep/file.txt").to_str().unwrap(), None).unwrap();
    assert_eq!(fs::read(no_root.join("nested/deep/file.txt")).unwrap(), b"data");
}

#[test]
fn mtimes_are_restored() {
    let dir = tmpdir("mtime");
    if !tar_available() {
        eprintln!("skipping: no system tar");
        return;
    }
    let src = dir.join("src");
    fs::create_dir_all(&src).unwrap();
    fs::write(src.join("f.txt"), b"m").unwrap();
    // pin the mtime via `touch -d @epoch`
    let status = Command::new("touch")
        .args(["-h", "-d", "@1600000000"])
        .arg(src.join("f.txt"))
        .status()
        .unwrap();
    assert!(status.success());
    run_tar(&dir, &["cf", "m.tar", "src"]);

    let dest = dir.join("out");
    extract_all(&dir.join("m.tar"), &dest);
    let mtime = fs::metadata(dest.join("src/f.txt")).unwrap()
        .modified().unwrap()
        .duration_since(std::time::UNIX_EPOCH).unwrap()
        .as_secs();
    assert_eq!(mtime, 1_600_000_000);
}

#[test]
fn read_only_dir_entries_extract_with_owner_rwx() {
    let uid = match effective_uid() {
        Some(0) => {
            eprintln!("skipping: running as root (uid 0)");
            return;
        }
        Some(u) => u,
        None => {
            eprintln!("skipping: cannot determine effective uid");
            return;
        }
    };
    let _ = uid;
    let dir = tmpdir("ro-dir-tar");
    let archive = dir.join("ro.tar");
    python_tar(
        &archive,
        r#"
import tarfile, sys, io
with tarfile.open(sys.argv[1], "w") as t:
    ti = tarfile.TarInfo("d/")
    ti.type = tarfile.DIRTYPE
    ti.mode = 0o555
    t.addfile(ti)
    ti = tarfile.TarInfo("d/f.txt")
    ti.size = 4
    ti.mode = 0o644
    t.addfile(ti, io.BytesIO(b"data"))
"#,
    );
    let root = dir.join("root");
    fs::create_dir_all(&root).unwrap();
    let mut r = AnyReader::open(&archive).unwrap();
    while r.next().unwrap() {
        let name = r.snapshot().unwrap().name_str.clone();
        let target = root.join(&name);
        r.extract_current(target.to_str().unwrap(), Some(root.to_str().unwrap()))
            .unwrap_or_else(|e| panic!("extract {name} failed: {e}"));
    }
    use std::os::unix::fs::PermissionsExt;
    let mode = fs::metadata(root.join("d")).unwrap().permissions().mode();
    assert_eq!(mode & 0o700, 0o700);
    assert_eq!(fs::read(root.join("d/f.txt")).unwrap(), b"data");
}

// ---------------------------------------------------------------------------
// format detection
// ---------------------------------------------------------------------------

#[test]
fn magic_bytes_decide_the_format_not_the_extension() {
    let dir = tmpdir("sniff");
    if !tar_available() {
        eprintln!("skipping: no system tar");
        return;
    }
    let src = dir.join("src");
    fs::create_dir_all(&src).unwrap();
    fs::write(src.join("f.txt"), b"x").unwrap();
    run_tar(&dir, &["czf", "a.tgz", "src"]);
    run_tar(&dir, &["cf", "b.tar", "src"]);

    // tar.gz content with a .zip name
    let disguised = dir.join("actually-tar.zip");
    fs::copy(dir.join("a.tgz"), &disguised).unwrap();
    let mut r = AnyReader::open(&disguised).unwrap();
    assert!(r.seek("src/f.txt"), "gzip magic must win over the name");

    // plain tar with a .dat name
    let disguised2 = dir.join("actually-tar.dat");
    fs::copy(dir.join("b.tar"), &disguised2).unwrap();
    let mut r = AnyReader::open(&disguised2).unwrap();
    assert!(r.seek("src/f.txt"));

    // a real zip with a .tar.gz name stays a zip
    let zipped = dir.join("actually-zip.tar.gz");
    {
        let f = fs::File::create(&zipped).unwrap();
        let mut w = zip::ZipWriter::new(f);
        w.start_file("inner.txt", zip::write::SimpleFileOptions::default()).unwrap();
        w.write_all(b"zip content").unwrap();
        w.finish().unwrap();
    }
    let mut r = AnyReader::open(&zipped).unwrap();
    assert!(r.seek("inner.txt"), "zip magic must win over the name");
    let (data, _) = r.read_current_vec();
    assert_eq!(data, b"zip content");

    // junk-prefixed zip (self-extractor shape) still opens as zip
    let prefixed = dir.join("sfx.zip");
    let zip_bytes = fs::read(&zipped).unwrap();
    let mut all = b"#!/bin/sh\n".to_vec();
    all.extend_from_slice(&zip_bytes);
    fs::write(&prefixed, &all).unwrap();
    let mut r = AnyReader::open(&prefixed).unwrap();
    assert!(r.seek("inner.txt"));
}

#[test]
fn non_archive_files_fail_cleanly() {
    let dir = tmpdir("non-archive");
    let junk = dir.join("junk.zip");
    fs::write(&junk, b"this is definitely not an archive, just text padding to 512+").unwrap();
    assert!(AnyReader::open(&junk).is_err(), "text must not open");

    let short = dir.join("short.tar");
    fs::write(&short, b"PK\x03").unwrap();
    assert!(AnyReader::open(&short).is_err());

    let empty = dir.join("empty.tar");
    fs::write(&empty, b"").unwrap();
    // an empty file counts as an empty archive, like libarchive
    let mut r = AnyReader::open(&empty).expect("empty file = empty archive");
    assert!(!r.next().unwrap());

    let zeros = dir.join("zeros.tar");
    fs::write(&zeros, vec![0u8; 1024]).unwrap();
    let mut r = AnyReader::open(&zeros).expect("zero blocks = empty tar");
    assert!(!r.next().unwrap());

    // broken header checksum
    let mut block = vec![0u8; 512];
    block[0..4].copy_from_slice(b"file");
    block[156] = b'0';
    let bad = dir.join("badck.tar");
    fs::write(&bad, &block).unwrap();
    assert!(AnyReader::open(&bad).is_err(), "invalid checksum must fail open");
}

#[test]
fn zip_reader_still_works_unchanged() {
    // sanity: the zip side of AnyReader is the same ZipReader as before
    let dir = tmpdir("zip-still");
    let z = dir.join("z.zip");
    {
        let f = fs::File::create(&z).unwrap();
        let mut w = zip::ZipWriter::new(f);
        w.start_file("a.txt", zip::write::SimpleFileOptions::default()).unwrap();
        w.write_all(b"zip data").unwrap();
        w.finish().unwrap();
    }
    let mut r = ZipReader::open(&z).unwrap();
    assert!(r.next().unwrap());
    let (data, err) = r.read_current_vec();
    assert!(err.is_none());
    assert_eq!(data, b"zip data");
}


// ---------------------------------------------------------------------------
// symlink extraction must never touch the target's metadata (A1)
// ---------------------------------------------------------------------------

fn ordered_tar(archive: &Path, symlink_first: bool) {
    // explicit entry order, python tarfile: a real file with mode 0644
    // and a symlink pointing at it (mode 0777), plus a hard link
    let script = r#"
import tarfile, sys, io
symlink_first = sys.argv[2] == "1"
with tarfile.open(sys.argv[1], "w") as t:
    def add_file():
        ti = tarfile.TarInfo("root/lib/libjli.so")
        ti.size = 4
        ti.mode = 0o644
        t.addfile(ti, io.BytesIO(b"ELFX"))
    def add_symlink():
        ti = tarfile.TarInfo("root/bin/javasym")
        ti.type = tarfile.SYMTYPE
        ti.linkname = "../lib/libjli.so"
        ti.mode = 0o777
        t.addfile(ti)
    def add_hardlink():
        ti = tarfile.TarInfo("root/bin/java2")
        ti.type = tarfile.LNKTYPE
        ti.linkname = "root/lib/libjli.so"
        t.addfile(ti)
    # a hard link's target must already have been extracted when the
    # link entry arrives (GNU tar guarantees data-entry-first; a link
    # before its target is rejected by the reader), so the hard link
    # always comes after the file - the symlink vs file order is what
    # varies
    if symlink_first:
        add_symlink(); add_file(); add_hardlink()
    else:
        add_file(); add_hardlink(); add_symlink()
"#
    .to_string();
    let out = std::process::Command::new("python3")
        .arg("-c")
        .arg(&script)
        .arg(archive)
        .arg(if symlink_first { "1" } else { "0" })
        .output()
        .unwrap();
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
}

#[test]
fn symlink_never_chmods_its_target_in_either_order() {
    use std::os::unix::fs::PermissionsExt;
    let dir = tmpdir("sym-order");
    for (name, symlink_first) in [("target-first.tar", false), ("symlink-first.tar", true)] {
        let archive = dir.join(name);
        ordered_tar(&archive, symlink_first);

        let dest = dir.join(format!("out-{}", name));
        extract_all(&archive, &dest);
        let target = dest.join("root/lib/libjli.so");
        let target_mode = fs::metadata(&target).unwrap().permissions().mode() & 0o777;
        assert!(
            target_mode == 0o644,
            "{name}: the symlink's 0777 leaked onto its target (mode {:o})",
            target_mode
        );
        assert_eq!(fs::read(&target).unwrap(), b"ELFX");
        assert_eq!(fs::read_link(dest.join("root/bin/javasym")).unwrap(), Path::new("../lib/libjli.so"));
        // the hard link shares the inode and did not pick up 0777 either
        let a = fs::metadata(&target).unwrap().ino();
        let b = fs::metadata(dest.join("root/bin/java2")).unwrap().ino();
        assert_eq!(a, b, "{name}: hard link must share the inode");
    }
}
