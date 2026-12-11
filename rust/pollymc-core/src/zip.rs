//! Zip archive reading, writing and secure extraction, replacing the
//! libarchive core of `launcher/archive/ArchiveReader.cpp`,
//! `launcher/archive/ArchiveWriter.cpp` and `launcher/MMCZip.cpp`.
//!
//! Format support decision (Phase 2 v3): **zip and tar** - zip
//! (deflate, stored, zip64) in and out, plus tar/tar.gz/tgz READING
//! through the tar backend in [`crate::tar`]. The old libarchive
//! reader was opened with `archive_read_support_format_all()` +
//! `archive_read_support_filter_all()` (ArchiveReader.cpp:125-126,
//! 244-245); the port originally dropped every non-zip format on the
//! belief that all inputs are zips. Live metadata (fetched 2026-12-11
//! from meta.prismlauncher.org/v1, the `runtimes[].url` fields of the
//! `net.minecraft.java` / `net.adoptium.java` / `com.azul.java` /
//! `com.ibm.java` component versions) proved that belief wrong:
//! **every non-Windows runtimeOS is served as `.tar.gz`** (Adoptium and
//! IBM for all their linux/macOS entries, Mojang's linux-arm64 entries
//! directly from Adoptium release URLs), while Windows is `.zip`
//! (Azul currently serves `.zip` everywhere). Java runtime downloads -
//! `launcher/java/download/ArchiveDownloadTask.cpp` - therefore feed
//! tarballs into `ArchiveReader` + `ExtractZipTask`, exactly what the
//! old libarchive core accepted. Formats that neither backend
//! recognizes still fail to open ("invalid or unsupported archive
//! file"). The construction sites of `MMCZip::ArchiveReader` /
//! `ExtractZipTask` (Phase-1-applied tree line numbers), which is what
//! decides which formats can reach the reader:
//!
//! * modpack and export zips: `InstanceImportTask.cpp:128` (mrpack/zip
//!   import; ImportPage.cpp:118 explicitly checks `.zip`/`.mrpack`),
//!   `SingleZipPackInstallTask.cpp:69` (Technic single zip),
//!   `SolderPackInstallTask.cpp:148` (Technic solder download ->
//!   extractDir), `ATLPackInstallTask.cpp:701, 975, 995` (ATLauncher
//!   packs), `PackInstallTask.cpp:105` (legacy FTB),
//!   `PollyMCUpdater.cpp:1114` (the updater's own payload),
//!   `ExportInstanceDialog`/`ExportPackDialog` via `ExportToZipTask`;
//! * natives jars: `minecraft/launch/ExtractNatives.cpp:43` (unzips the
//!   client's bundled native libraries out of jars);
//! * mod/resourcepack/shader/world jars and zips: `LocalModParseTask.cpp`,
//!   `LocalDataPackParseTask.cpp`, `LocalTexturePackParseTask.cpp`,
//!   `LocalShaderPackParseTask.cpp`, `LocalWorldSaveParseTask.cpp`
//!   (resource zips and mod jars), `World.cpp:268, 294`, `TechnicPackProcessor.cpp:54`
//!   (fmlversion.properties/version.json reads out of the pack zip),
//!   `SoftwareRenderer.cpp:80` (reads entries out of the client jar),
//!   `InstanceHealthCheckDialog.cpp:217`;
//! * Java runtime downloads - **the tar.gz answer**: `java/download/
//!   ArchiveDownloadTask.cpp` downloads whatever the metadata `url`
//!   field serves and feeds it to `ArchiveReader` +
//!   `ExtractZipTask` (`// JRE found ! download the zip` at line 35,
//!   `firstFolderParts = files[0].split('/')` at :80 - a flat name
//!   split that works for both formats). The metadata URLs (see the
//!   evidence above) are `.tar.gz` for linux/macOS and `.zip` for
//!   Windows, so the reader accepts both; the extraction itself is
//!   format-agnostic (`ExtractZipTask` strips the first path
//!   component either way). Still *dropped*: every other container
//!   (7z/rar/...), and zip methods beyond deflate/stored (the zip
//!   crate's "unsupported compression method" error, like libarchive's
//!   for encrypted archives). The launcher's own writer only ever
//!   produces deflate zips.
//!
//! Known reader difference vs libarchive: entries are listed through
//! the zip crate's name index, so an archive containing **two entries
//! with the same name** (invalid per the appnote, section 4.4.17.1)
//! collapses to ONE listed entry, which yields the LAST occurrence's
//! data - where the old streaming reader listed every occurrence and
//! `goToFile` matched the first. No launcher code path ever produces
//! such an archive (our writer, like the zip crate's, refuses duplicate
//! names); see the duplicate-name test in tests/zip_integration.rs.
//!
//! Security policy of the extractor (mirrors the flags that
//! `ArchiveWriter::createDiskWriter()` set, ArchiveWriter.cpp:237-238):
//! reject `..` path components, absolute entry destinations and
//! drive-letter paths; refuse to extract through symlinked directories
//! (`ARCHIVE_EXTRACT_SECURE_SYMLINKS`); reject symlink/hardlink targets
//! that escape the extraction root (the `willEscapeRoot()` logic of
//! ArchiveReader.cpp:175-198); restore mtime and permissions
//! (`ARCHIVE_EXTRACT_TIME | PERM`). ACL and fflags restoration is dropped:
//! zip archives from the Minecraft ecosystem do not carry them and the old
//! writer never wrote them either.
//!
//! The C ABI is declared in `include/pollymc_core.h`; keep both sides in
//! sync.

use std::fs::{File, OpenOptions};
use std::io::{Read, Write};
use std::os::raw::{c_char, c_int};
use std::panic::{self, AssertUnwindSafe};
use std::path::{Component, Path, PathBuf};

use zip::read::ZipFile;
use zip::write::{FullFileOptions, SimpleFileOptions, ZipWriter};
use zip::{CompressionMethod, DateTime, ZipArchive};

use crate::gzip::{into_pmc_buffer, PmcBuffer};

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------

/// Recover the plain system error text (what `strerror()` would print) from
/// an `io::Error`: `std` formats OS errors as "<text> (os error N)", so the
/// suffix is stripped. This keeps the old error strings like
/// "Write failed: No space left on device" intact.
pub(crate) fn io_text(e: &std::io::Error) -> String {
    let s = e.to_string();
    if let Some(raw) = e.raw_os_error() {
        let suffix = format!(" (os error {raw})");
        if let Some(stripped) = s.strip_suffix(&suffix) {
            return stripped.to_string();
        }
    }
    s
}

/// Days between 1970-01-01 and `year-month-day` (Howard Hinnant's
/// `days_from_civil`, valid for the whole DOS date range).
fn days_from_civil(y: i64, m: u32, d: u32) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = if y >= 0 { y } else { y - 399 } / 400;
    let yoe = y - era * 400; // [0, 399]
    let mp = (m as i64 + 9) % 12; // [0, 11]
    let doy = (153 * mp + 2) / 5 + d as i64 - 1; // [0, 365]
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy; // [0, 146096]
    era * 146097 + doe - 719468
}

/// DOS timestamps (as the zip crate exposes them, plus our UTC
/// interpretation) to Unix seconds. libarchive treated the DOS fields as
/// UTC as well; the 0x5455/0x7875/NTFS extra fields below carry the exact
/// Unix time when present, just like libarchive.
fn dos_to_unix(dt: &DateTime) -> i64 {
    days_from_civil(dt.year() as i64, dt.month() as u32, dt.day() as u32) * 86400
        + dt.hour() as i64 * 3600
        + dt.minute() as i64 * 60
        + dt.second() as i64
}

/// Unix seconds to a DOS `DateTime`, clamping to the DOS range
/// (1980-01-01 .. 2107-12-31) the way libarchive does when the mtime
/// cannot be represented.
fn unix_to_dos(secs: i64) -> DateTime {
    let clamped = secs.clamp(315_532_800, 4_354_819_198); // 1980-01-01 .. 2107-12-31
    let days = clamped.div_euclid(86400);
    let rem = clamped.rem_euclid(86400);
    let (h, mi, s) = (rem / 3600, (rem % 3600) / 60, rem % 60);
    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = if m <= 2 { y + 1 } else { y };
    DateTime::from_date_and_time(y as u16, m as u8, d as u8, h as u8, mi as u8, s as u8)
        .unwrap_or(DateTime::default_for_write())
}

const S_IFMT: u32 = 0o170_000;
const S_IFLNK: u32 = 0o120_000;
const S_IFDIR: u32 = 0o040_000;
const S_IFREG: u32 = 0o100_000;

/// The extended-timestamp (0x5455, "UT") extra field: 1 flag byte (bit 0 =
/// mtime present) plus the mtime as a Unix `u32`. The zip crate writes
/// extra fields for both the local and the central header when
/// `central_only` is false, which is what Info-ZIP does; libarchive wrote
/// the same field.
fn ut_extra_field(mtime_sec: i64) -> Box<[u8]> {
    let mut data = Vec::with_capacity(5);
    data.push(0x01); // flags: mtime present
    data.extend_from_slice(&(mtime_sec as u32).to_le_bytes());
    data.into_boxed_slice()
}

/// Walk a zip extra field block and call `f(header_id, payload)` for each
/// entry. Extra fields are a sequence of (u16 id, u16 size, `size` bytes).
fn for_each_extra_field(extra: &[u8], mut f: impl FnMut(u16, &[u8])) {
    let mut pos = 0;
    while pos + 4 <= extra.len() {
        let id = u16::from_le_bytes([extra[pos], extra[pos + 1]]);
        let size = u16::from_le_bytes([extra[pos + 2], extra[pos + 3]]) as usize;
        let start = pos + 4;
        let end = start.saturating_add(size);
        if end > extra.len() {
            break;
        }
        f(id, &extra[start..end]);
        pos = end;
    }
}

/// Exact mtime from the extra fields libarchive also understood:
/// 0x5455 "UT" (Info-ZIP extended timestamp), 0x7875 "UX" (Unix) and the
/// NTFS field 0x000a (tag 1, 64-bit FILETIME). Returns Unix seconds.
fn mtime_from_extra(extra: &[u8]) -> Option<i64> {
    let mut result = None;
    for_each_extra_field(extra, |id, data| {
        match (id, data.len()) {
            (0x5455, n) if n >= 5 => {
                // flags byte, then optional mtime (u32 LE), atime, ctime
                if data[0] & 0x01 != 0 {
                    result = Some(u32::from_le_bytes([data[1], data[2], data[3], data[4]]) as i64);
                }
            }
            (0x7875, n) if n >= 9 => {
                // version(1) + size(1) + uid? no: 0x7875 is version, size
                // fields for mtime: 'version' u8, then mtime u32 LE.
                if result.is_none() {
                    result = Some(u32::from_le_bytes([data[5], data[6], data[7], data[8]]) as i64);
                }
            }
            (0x000a, _) => {
                // NTFS: a sequence of (u16 tag, u16 size, payload);
                // tag 1 = mtime, atime, ctime as 64-bit FILETIMEs.
                let mut pos = 0;
                while pos + 4 <= data.len() {
                    let tag = u16::from_le_bytes([data[pos], data[pos + 1]]);
                    let size = u16::from_le_bytes([data[pos + 2], data[pos + 3]]) as usize;
                    let start = pos + 4;
                    let end = start.saturating_add(size);
                    if end > data.len() {
                        break;
                    }
                    if tag == 1 && size >= 24 {
                        let mut ft = [0u8; 8];
                        ft.copy_from_slice(&data[start..start + 8]);
                        let filetime = u64::from_le_bytes(ft);
                        let secs = (filetime / 10_000_000) as i64 - 116_444_736_00;
                        result = Some(secs);
                    }
                    pos = end;
                }
            }
            _ => {}
        }
    });
    result
}

// ---------------------------------------------------------------------------
// entry snapshot (mirrors struct pmc_zip_entry)
// ---------------------------------------------------------------------------

/// Metadata of the reader's current entry, filled by `next()`/`seek()`.
///
/// `name` and `link_target` are stored as NUL-terminated `CString`s
/// because the FFI hands them to C as `const char*` (a plain `&str` has
/// no terminator - handing out `str::as_ptr()` would let callers read
/// past the end of the string).
#[derive(Clone, Debug)]
pub struct EntrySnapshot {
    pub name: std::ffi::CString,
    /// Same bytes as `name`, without the terminator, for comparisons.
    pub name_str: String,
    /// Full unix `st_mode`-like bits. Synthesized as `0100644` / `040755`
    /// for archives that carry no unix external attributes (plain
    /// Windows/DOS zips), which is what libarchive effectively extracted
    /// for those.
    pub mode: u32,
    pub size: u64,
    pub mtime_sec: i64,
    pub mtime_nsec: u32,
    /// Symlink target (`zip` stores it as the entry data), or `None`.
    pub link_target: Option<std::ffi::CString>,
    pub is_dir: bool,
    pub is_symlink: bool,
}

/// Convert an error message into a NUL-terminated string; NUL bytes
/// (which never occur in practice) are replaced so the message always
/// survives.
pub(crate) fn error_cstring(msg: String) -> std::ffi::CString {
    // NUL bytes never occur in our messages; replace them anyway so the
    // message always survives the conversion.
    if msg.as_bytes().contains(&0) {
        std::ffi::CString::new(msg.replace('\0', " ")).unwrap_or_default()
    } else {
        std::ffi::CString::new(msg).unwrap_or_default()
    }
}

impl EntrySnapshot {
    pub fn is_file(&self) -> bool {
        !self.is_dir && !self.is_symlink && (self.mode & S_IFMT == S_IFREG)
    }
}

fn load_snapshot(file: &mut ZipFile<'_, std::fs::File>) -> zip::result::ZipResult<EntrySnapshot> {
    let name = file.name().to_string();
    let name_c = error_cstring(name.clone());
    let size = file.size();
    let is_dir = file.is_dir();
    let mode = match file.unix_mode() {
        Some(m) => m,
        None => {
            // No unix external attributes: DOS-created zip. Synthesize the
            // mode libarchive used for these (regular, rw-r--r--; or a
            // directory for trailing-slash entries).
            if is_dir {
                S_IFDIR | 0o755
            } else {
                S_IFREG | 0o644
            }
        }
    };
    let is_symlink = mode & S_IFMT == S_IFLNK;
    let mtime_sec = if let Some(extra) = file.extra_data() {
        mtime_from_extra(extra)
    } else {
        None
    }
    .unwrap_or_else(|| file.last_modified().map(|dt| dos_to_unix(&dt)).unwrap_or(0));
    // Symlink targets are stored as the entry data (usually tiny). Read
    // them eagerly - exactly what libarchive's zip reader did at header
    // time.
    let link_target = if is_symlink {
        let mut target = String::new();
        file.read_to_string(&mut target).ok();
        Some(error_cstring(target))
    } else {
        None
    };
    Ok(EntrySnapshot {
        name: name_c,
        name_str: name,
        mode,
        size,
        mtime_sec,
        mtime_nsec: 0,
        link_target,
        is_dir,
        is_symlink,
    })
}

// ---------------------------------------------------------------------------
// reader
// ---------------------------------------------------------------------------

/// Open-handle wrapper around `zip::ZipArchive`, mirroring the streaming
/// `parse()`/`goToFile()` consumption pattern of `ArchiveReader`.
///
/// Iteration is central-directory based: `next()` advances a cursor (the
/// old libarchive reader advanced over local headers; same order, and no
/// data is decompressed for skipped entries).
pub struct ZipReader {
    archive: ZipArchive<std::fs::File>,
    /// NUL-terminated so the FFI can lend out the pointer.
    error: std::ffi::CString,
    index: Option<usize>,
    snapshot: Option<EntrySnapshot>,
}

impl ZipReader {
    pub fn open(path: &Path) -> Result<ZipReader, String> {
        let file = File::open(path).map_err(|e| io_text(&e))?;
        let archive = ZipArchive::new(file).map_err(|e| e.to_string())?;
        Ok(ZipReader { archive, error: std::ffi::CString::new("").unwrap(), index: None, snapshot: None })
    }

    pub fn last_error(&self) -> &str {
        self.error.to_str().unwrap_or("")
    }

    pub fn snapshot(&self) -> Option<&EntrySnapshot> {
        self.snapshot.as_ref()
    }

    pub(crate) fn set_error(&mut self, msg: String) {
        self.error = error_cstring(msg);
    }

    /// Advance to the next entry. `Ok(false)` = end of archive (a previous
    /// hard error also ends the iteration, exactly like the old
    /// `readNextHeader()` loop in ArchiveReader::parse stopping without
    /// failing the whole parse).
    pub fn next(&mut self) -> Result<bool, ()> {
        let next = self.index.map_or(0, |i| i + 1);
        if next >= self.archive.len() {
            return Ok(false);
        }
        match self.archive.by_index(next).map(|mut f| load_snapshot(&mut f)) {
            Ok(Ok(s)) => {
                self.index = Some(next);
                self.snapshot = Some(s);
                Ok(true)
            }
            Ok(Err(e)) => {
                self.set_error(e.to_string());
                Err(())
            }
            Err(e) => {
                self.set_error(e.to_string());
                Err(())
            }
        }
    }

    /// Seek to the first entry whose name is exactly `name`
    /// (`ArchiveReader::goToFile`). Returns false when there is none.
    /// On success the entry becomes current (its metadata is loaded,
    /// its data not yet consumed), exactly like the File goToFile
    /// returned.
    pub fn seek(&mut self, name: &str) -> bool {
        for i in 0..self.archive.len() {
            if let Ok(mut f) = self.archive.by_index(i) {
                if let Ok(s) = load_snapshot(&mut f) {
                    if s.name_str == name {
                        self.index = Some(i);
                        self.snapshot = Some(s);
                        return true;
                    }
                }
            }
        }
        false
    }

    /// Read the whole current entry into a Vec. On failure returns the
    /// partial data plus the error text (`readAll` semantics: the C++ logged
    /// a warning and kept the partial bytes).
    ///
    /// The declared entry size is deliberately NOT used to pre-allocate:
    /// it comes straight out of the (untrusted) archive header, and
    /// `Vec::reserve_exact` aborts the process on a failed allocation -
    /// a 100-byte entry declaring 2^50 bytes would take the launcher down
    /// with it. Like the old `readAll`, the buffer only grows with the
    /// bytes the stream actually produces.
    pub fn read_current_vec(&mut self) -> (Vec<u8>, Option<String>) {
        let index = match self.index {
            Some(i) => i,
            None => return (Vec::new(), Some("no current entry".to_string())),
        };
        let mut out = Vec::new();
        match self.archive.by_index(index) {
            Ok(mut f) => match f.read_to_end(&mut out) {
                Ok(_) => (out, None),
                Err(e) => (out, Some(e.to_string())),
            },
            Err(e) => (out, Some(e.to_string())),
        }
    }

    /// Stream the current entry into `w` in 64 KiB chunks (the old
    /// `copy_data` loop used libarchive's 64 KiB blocks). Public because
    /// the zip64 integration test uses it to stream a >4 GiB entry
    /// without holding it in memory.
    pub fn stream_current_into(&mut self, w: &mut dyn Write) -> Result<(), String> {
        let index = self.index.ok_or_else(|| "no current entry".to_string())?;
        let mut f = self.archive.by_index(index).map_err(|e| e.to_string())?;
        let mut buf = vec![0u8; 64 * 1024];
        loop {
            let n = f.read(&mut buf).map_err(|e| e.to_string())?;
            if n == 0 {
                return Ok(());
            }
            w.write_all(&buf[..n]).map_err(|e| io_text(&e))?;
        }
    }

    // -- extraction ---------------------------------------------------------

    /// Extract the current entry to `dest`, enforcing the disk-writer
    /// security policy. `root` is the extraction root for the
    /// `willEscapeRoot` check (`None` = no root check, matching the one
    /// call site - MMCZip::extractFile - that passed no root to the old
    /// `File::writeFile`).
    pub fn extract_current(&mut self, dest: &str, root: Option<&str>) -> Result<(), String> {
        let snapshot = match &self.snapshot {
            Some(s) => s.clone(),
            None => return Err("no current entry".to_string()),
        };
        // zip archives carry only files, directories and symlinks
        let kind = if snapshot.is_dir {
            EntryKind::Dir
        } else if snapshot.is_symlink {
            EntryKind::Symlink
        } else {
            EntryKind::File
        };
        let result = extract_entry(&snapshot, kind, None, dest, root, &mut |w| self.stream_current_into(w));
        if let Err(e) = &result {
            self.set_error(e.clone());
        }
        result
    }
}

/// Payload kind of an entry, format-independent. The zip backend only
/// produces File/Dir/Symlink; tar also has hard links, special entries
/// (device nodes, fifos, volume headers: listed but skipped) and
/// unsupported ones (GNU sparse: reading them is an error).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum EntryKind {
    File,
    Dir,
    Symlink,
    Hardlink,
    Special,
    Unsupported,
}

/// The shared, format-agnostic extraction path: every security check and
/// every on-disk decision lives here, so the zip and tar backends cannot
/// drift apart. `stream_data` writes the entry's data (regular files
/// only).
pub(crate) fn extract_entry(
    snapshot: &EntrySnapshot,
    kind: EntryKind,
    hard_target: Option<&str>,
    dest: &str,
    root: Option<&str>,
    stream_data: &mut dyn FnMut(&mut dyn Write) -> Result<(), String>,
) -> Result<(), String> {
        // A trailing separator means "directory entry" (the C++ callers
        // preserved the trailing '/' of dir entries in the target path).
        let dest_trailing_sep = dest.ends_with('/') || dest.ends_with('\\');
        let is_dir = snapshot.is_dir || dest_trailing_sep;
        let dest = dest.trim_end_matches(['/', '\\']);
        if dest.is_empty() {
            return Err("file outside the target folder".to_string());
        }
        let dest_path = Path::new(dest);

        // 1. No ".." components anywhere in the target path
        //    (ARCHIVE_EXTRACT_SECURE_NODOTDOT; also checked for '\'
        //    because those are separators on Windows and zip-slip archives
        //    use both).
        if has_dotdot_component(dest) {
            return Err("file outside the target folder".to_string());
        }

        // 2. The destination must live inside the extraction root.
        let root_path = root.map(Path::new);
        if let Some(root) = root_path {
            if !path_is_inside(dest_path, root) {
                return Err("file outside the target folder".to_string());
            }
        }

        // 3. Link targets must resolve inside the extraction root - the
        //    willEscapeRoot() logic of the old reader
        //    (ArchiveReader.cpp:172-198). A symlink target resolves
        //    against the link's parent directory, a hard-link target
        //    against the root (tar convention), and only what escapes
        //    after that LEXICAL resolution is rejected: JDK tarballs are
        //    full of legitimate "../lib/..." symlinks. Absolute targets
        //    survive Path::join and only pass when they land inside the
        //    root, like the old rootDir.isParentOf check. Without a root
        //    there is nothing to resolve against, so absolute and
        //    ".."-containing targets are rejected outright instead
        //    (Phase 2 hardening of the old extractFile flow, which
        //    checked nothing here).
        if let Some(target) = &snapshot.link_target {
            let target = target.to_str().unwrap_or_default();
            // absolute targets (including Windows drive letters, which
            // Path::join does not treat as absolute on unix) are always
            // hostile - Phase 2 defense kept
            if link_target_is_absolute(target) {
                return Err("file outside the target folder".to_string());
            }
            if let Some(root) = root_path {
                let resolved = lexical_clean(&dest_path.parent().unwrap_or(root).join(target));
                let root_clean = lexical_clean(root);
                if !resolved.starts_with(&root_clean) {
                    return Err("file outside the target folder".to_string());
                }
            } else if has_dotdot_component(target) {
                // no root to resolve against: reject outright
                return Err("file outside the target folder".to_string());
            }
        }

        // 4. Create parent directories, refusing to walk *through*
        //    symlinks (ARCHIVE_EXTRACT_SECURE_SYMLINKS). The walk starts
        //    below the extraction root when one is given: the root itself
        //    may legitimately live behind a symlink (e.g. macOS /var), and
        //    only archive-controlled components must not redirect the
        //    path. Without a root the whole path is walked.
        let walk_from = root_path.unwrap_or_else(|| Path::new(""));
        create_parents_secure(dest_path, walk_from)?;

        // 5. An existing symlink at the destination must not be written
        //    through (SECURE_SYMLINKS again).
        if let Ok(md) = std::fs::symlink_metadata(dest_path) {
            if md.file_type().is_symlink() {
                return Err(format!("Cannot extract through symlink: {dest}"));
            }
        }

        if is_dir {
            return finish_extracted_dir(dest_path, snapshot);
        }

        if snapshot.is_symlink {
            let target = snapshot
                .link_target
                .clone()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned();
            return extract_symlink(dest_path, &target, snapshot);
        }

        // tar-only kinds
        match kind {
            EntryKind::Hardlink => {
                let target = hard_target.ok_or_else(|| "hard-link entry without a target".to_string())?;
                return extract_hardlink(dest_path, target, root_path, snapshot);
            }
            EntryKind::Special => {
                // device nodes, fifos, volume headers ... are never
                // created; skipping them must not fail the extraction
                return Ok(());
            }
            EntryKind::Unsupported => {
                return Err(format!("unsupported entry type: {}", snapshot.name_str));
            }
            _ => {}
        }

        // regular file: create, stream the data, then metadata
        let mut file = OpenOptions::new()
            .write(true)
            .create(true)
            .truncate(true)
            .open(dest_path)
            .map_err(|e| format!("Failed to create file {}: {}", dest_path.display(), io_text(&e)))?;
        stream_data(&mut file).map_err(|e| {
            // the old code produced e.g. "Write failed: No space left on
            // device" from the write side and kept the read side's text
            format!("Write failed: {e}")
        })?;
        apply_metadata(dest_path, snapshot.mode, snapshot.mtime_sec)
}

/// Hard links (tar `typeflag 1`): the target is an archive-root-relative
/// path that must have been extracted already and must resolve inside the
/// root (the `willEscapeRoot` check the old reader applied to link
/// targets, ArchiveReader.cpp:175-198). Creates a real hard link when
/// the filesystem allows it and falls back to a copy.
fn extract_hardlink(dest: &Path, target: &str, root: Option<&Path>, snapshot: &EntrySnapshot) -> Result<(), String> {
    // same policy as symlink targets (see extract_entry): absolute
    // targets are always rejected; with a root, ".." is judged by where
    // the target resolves (tar hard links are root-relative, exactly
    // how the old willEscapeRoot resolved them); without a root it is
    // rejected outright
    if link_target_is_absolute(target) {
        return Err("file outside the target folder".to_string());
    }
    if let Some(root) = root {
        let resolved = lexical_clean(&root.join(target));
        if !resolved.starts_with(&lexical_clean(root)) {
            return Err("file outside the target folder".to_string());
        }
    } else if has_dotdot_component(target) {
        return Err("file outside the target folder".to_string());
    }
    let resolved = lexical_clean(&root.unwrap_or_else(|| dest.parent().unwrap_or(dest)).join(target));
    if !resolved.exists() {
        return Err(format!("hard-link target does not exist: {target}"));
    }
    if dest.exists() {
        std::fs::remove_file(dest)
            .map_err(|e| format!("Failed to replace {}: {}", dest.display(), io_text(&e)))?;
    }
    if std::fs::hard_link(&resolved, dest).is_err() {
        // filesystems without hard-link support get a copy instead
        std::fs::copy(&resolved, dest)
            .map_err(|e| format!("Failed to create hard link {}: {}", dest.display(), io_text(&e)))?;
    }
    apply_metadata(dest, snapshot.mode, snapshot.mtime_sec)
}

/// True when any '/'- or '\'-separated component of `path` is "..".
fn has_dotdot_component(path: &str) -> bool {
    path.split(['/', '\\']).any(|c| c == "..")
}

/// True when `link` is an absolute path (POSIX or Windows: leading '/' or
/// '\', or a drive letter like `C:`).
fn link_target_is_absolute(link: &str) -> bool {
    let bytes = link.as_bytes();
    if bytes.is_empty() {
        return false;
    }
    if bytes[0] == b'/' || bytes[0] == b'\\' {
        return true;
    }
    bytes.len() >= 2 && bytes[1] == b':' && bytes[0].is_ascii_alphabetic()
}

/// Lexical path cleanup: drop "." and resolve ".." without touching the
/// filesystem (symlink redirection is handled separately by
/// `create_parents_secure`).
fn lexical_clean(path: &Path) -> PathBuf {
    let mut out = PathBuf::new();
    for comp in path.components() {
        match comp {
            Component::ParentDir => {
                out.pop();
            }
            Component::CurDir => {}
            other => out.push(other.as_os_str()),
        }
    }
    out
}

/// `dest` (already lexically cleanable) inside `root`?
fn path_is_inside(dest: &Path, root: &Path) -> bool {
    let dest = lexical_clean(dest);
    let root = lexical_clean(root);
    dest.starts_with(&root)
}

/// Create every missing parent directory of `dest`, refusing to continue
/// down a path whose existing components are symlinks (except the ones at
/// or above `walk_from`, which are the caller's own directory structure).
fn create_parents_secure(dest: &Path, walk_from: &Path) -> Result<(), String> {
    let parent = match dest.parent() {
        Some(p) if !p.as_os_str().is_empty() => p,
        _ => return Ok(()),
    };
    let mut cur = PathBuf::from(walk_from);
    for comp in parent.components() {
        cur.push(comp.as_os_str());
        let below_root = cur.as_os_str().len() > walk_from.as_os_str().len();
        match std::fs::symlink_metadata(&cur) {
            Ok(md) => {
                if md.file_type().is_symlink() {
                    if below_root {
                        return Err(format!("Cannot extract through symlink: {}", cur.display()));
                    }
                } else if !md.is_dir() {
                    return Err(format!("Not a directory: {}", cur.display()));
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                if below_root {
                    std::fs::create_dir(&cur).map_err(|e| {
                        format!("Failed to create directory {}: {}", cur.display(), io_text(&e))
                    })?;
                }
            }
            Err(e) => return Err(io_text(&e)),
        }
    }
    Ok(())
}

fn finish_extracted_dir(path: &Path, snapshot: &EntrySnapshot) -> Result<(), String> {
    match std::fs::create_dir(path) {
        Ok(()) => {}
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {
            if !path.is_dir() {
                return Err(format!("Not a directory: {}", path.display()));
            }
        }
        Err(e) => return Err(format!("Failed to create directory {}: {}", path.display(), io_text(&e))),
    }
    // A directory entry that lacks owner rwx (mode 0555 or less) would
    // make every *later* entry inside it fail with EACCES ("Permission
    // denied") while unpacking as non-root. Restore owner rwx on the
    // directory - the same practical choice Info-ZIP unzip makes. If the
    // archive really wants a read-only directory, it was created by a
    // tool that could not have re-opened it for writing either.
    apply_metadata(path, snapshot.mode | 0o700, snapshot.mtime_sec)
}

fn extract_symlink(dest: &Path, target: &str, _snapshot: &EntrySnapshot) -> Result<(), String> {
    // Replace whatever is there (libarchive unlinked and re-created).
    match std::fs::symlink_metadata(dest) {
        Ok(_) => {
            std::fs::remove_file(dest)
                .map_err(|e| format!("Failed to replace {}: {}", dest.display(), io_text(&e)))?;
        }
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => return Err(io_text(&e)),
        Err(_) => {}
    }
    #[cfg(unix)]
    {
        std::os::unix::fs::symlink(target, dest)
            .map_err(|e| format!("Failed to create symlink {}: {}", dest.display(), io_text(&e)))?;
    }
    #[cfg(windows)]
    {
        // Windows needs the link *kind* explicitly; directory targets use
        // a different API than file targets.
        let target_path = Path::new(target);
        let is_dir_link = target_path.is_dir();
        if is_dir_link {
            std::os::windows::fs::symlink_dir(target, dest).map_err(|e| {
                format!("Failed to create directory symlink {}: {}", dest.display(), io_text(&e))
            })?;
        } else {
            std::os::windows::fs::symlink_file(target, dest).map_err(|e| {
                format!("Failed to create symlink {}: {}", dest.display(), io_text(&e))
            })?;
        }
    }
    // NEVER chmod or set times on the symlink itself: both calls
    // follow the link and would hit the TARGET (a symlink entry carries
    // mode 0777, so the old code left lib/libjli.so at 0777 whenever
    // the archive listed bin/javasym after it - exactly the JDK tarball
    // layout). libarchive did not touch symlink permissions either
    // (on Linux they are fixed at 0777 anyway); symlink mtimes were
    // already not restored (std cannot set them without opening the
    // target). Both listed as differences.
    Ok(())
}

/// Restore mtime and permissions, like ARCHIVE_EXTRACT_TIME|PERM at
/// `archive_write_finish_entry` time.
fn apply_metadata(path: &Path, mode: u32, mtime_sec: i64) -> Result<(), String> {
    if mtime_sec > 0 {
        let mtime = std::time::UNIX_EPOCH + std::time::Duration::from_secs(mtime_sec as u64);
        let times = std::fs::FileTimes::new().set_modified(mtime);
        if let Ok(f) = File::open(path) {
            let _ = f.set_times(times);
        }
    }
    apply_permissions(path, mode);
    Ok(())
}

fn apply_permissions(path: &Path, mode: u32) {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        // Only the plain rwx bits are restored: setuid/setgid/sticky
        // from an archive are at best meaningless for extracted mod
        // files, and restoring them (as set_permissions with 0o7777
        // would) can silently fail or be masked by the kernel for
        // non-root users.
        let mode = mode & 0o777;
        let _ = std::fs::set_permissions(path, std::fs::Permissions::from_mode(mode));
    }
    #[cfg(windows)]
    {
        // libarchive mapped "owner cannot write" to the read-only
        // attribute; do the same.
        if mode & 0o200 == 0 {
            let mut p = std::fs::metadata(path)
                .map(|m| m.permissions())
                .unwrap_or_default();
            p.set_readonly(true);
            let _ = std::fs::set_permissions(path, p);
        }
    }
}

// ---------------------------------------------------------------------------
// writer
// ---------------------------------------------------------------------------

/// Wrapper around `zip::ZipWriter`, replacing the libarchive zip writer of
/// `ArchiveWriter` (format was always "zip", hdrcharset=UTF-8).
pub struct ZipWriterHandle {
    writer: Option<ZipWriter<std::fs::File>>,
    /// NUL-terminated so the FFI can lend out the pointer.
    error: std::ffi::CString,
    finished: bool,
    path: PathBuf,
}

fn writer_options(mode: u32, mtime_sec: i64, large: bool) -> FullFileOptions<'static> {
    // Entries without a meaningful mtime (the addFile(bytes) path, which
    // never set one in the old code either) fall back to the DOS epoch
    // 1980-01-01 and get no extended timestamp field.
    let mut opts = FullFileOptions::default()
        .compression_method(CompressionMethod::Deflated)
        .compression_level(Some(6)) // zlib's Z_DEFAULT_COMPRESSION
        // only the plain rwx bits go into the archive: the old C++ used
        // QFileInfo::permissions(), which never carries setuid/setgid/
        // sticky either
        .unix_permissions(mode & 0o777)
        .last_modified_time(if mtime_sec > 0 { unix_to_dos(mtime_sec) } else { DateTime::default_for_write() })
        .large_file(large);
    if mtime_sec > 0 {
        // Extended timestamp extra field: exact (1-second) mtime, the way
        // libarchive wrote it.
        let _ = opts.add_extra_data(0x5455, ut_extra_field(mtime_sec), false);
    }
    opts
}

impl ZipWriterHandle {
    pub fn open(path: &Path) -> Result<ZipWriterHandle, String> {
        let file = File::create(path).map_err(|e| io_text(&e))?;
        Ok(ZipWriterHandle {
            writer: Some(ZipWriter::new(file)),
            error: std::ffi::CString::new("").unwrap(),
            finished: false,
            path: path.to_path_buf(),
        })
    }

    pub fn last_error(&self) -> &str {
        self.error.to_str().unwrap_or("")
    }

    pub(crate) fn set_error(&mut self, msg: String) {
        self.error = error_cstring(msg);
    }

    /// The writer behind the Option; absent only after `close()`, which
    /// no further operation is allowed on.
    fn w(&mut self) -> Result<&mut ZipWriter<std::fs::File>, String> {
        self.writer
            .as_mut()
            .ok_or_else(|| "archive already closed".to_string())
    }

    /// `ArchiveWriter::addFile(fileName, fileDest)`: add a file from the
    /// filesystem, keeping its stat data (mtime, permissions) and
    /// following the old symlink handling (the link is stored as a symlink
    /// entry, its target as content).
    pub fn add_fs_file(&mut self, fs_path: &str, dest_name: &str) -> Result<(), String> {
        let path = Path::new(fs_path);
        let lmd = std::fs::symlink_metadata(path)
            .map_err(|_| format!("File does not exist: {fs_path}"))?;
        if lmd.file_type().is_symlink() {
            let target = std::fs::read_link(path)
                .map_err(|e| format!("Failed to read symlink {fs_path}: {}", io_text(&e)))?
                .to_string_lossy()
                .into_owned();
            let mtime = mtime_of(&lmd);
            self.add_symlink_entry(dest_name, &target, 0o777, mtime)
        } else if lmd.is_file() {
            let mtime = mtime_of(&lmd);
            let mode = mode_of(&lmd);
            let mut file = File::open(path).map_err(|e| format!("Failed to open file {fs_path}: {e}"))?;
            let large = lmd.len() >= u32::MAX as u64;
            let opts = writer_options(mode, mtime, large);
            let writer = self.w()?;
            writer
                .start_file(dest_name.to_string(), opts)
                .map_err(|e| e.to_string())?;
            let mut buf = vec![0u8; 64 * 1024];
            loop {
                let n = file.read(&mut buf).map_err(|e| e.to_string())?;
                if n == 0 {
                    break;
                }
                writer.write_all(&buf[..n]).map_err(|e| format!("Write failed: {}", io_text(&e)))?;
            }
            Ok(())
        } else {
            Err(format!("Unsupported file type: {fs_path}"))
        }
    }

    /// `ArchiveWriter::addFile(fileDest, data)`: perm 0644, current
    /// contents passed in.
    pub fn add_bytes(&mut self, dest_name: &str, data: &[u8]) -> Result<(), String> {
        let opts = writer_options(0o644, 0, data.len() as u64 >= u32::MAX as u64);
        let writer = self.w()?;
        writer
            .start_file(dest_name.to_string(), opts)
            .map_err(|e| e.to_string())?;
        writer.write_all(data).map_err(|e| format!("Write failed: {}", io_text(&e)))?;
        Ok(())
    }

    /// `ArchiveWriter::addFile(ArchiveReader::File*)`: copy the reader's
    /// current entry into this archive, re-deflating it (libarchive's zip
    /// writer deflated everything it copied, stored entries included).
    /// `dest_name` of `None` keeps the entry's own name.
    pub fn add_from_reader(
        &mut self,
        reader: &mut AnyReader,
        dest_name: Option<&str>,
    ) -> Result<(), String> {
        let snapshot = match reader.snapshot() {
            Some(s) => s.clone(),
            None => return Err("no current entry".to_string()),
        };
        let name = dest_name
            .filter(|n| !n.is_empty())
            .unwrap_or(&snapshot.name_str)
            .to_string();
        if snapshot.is_dir {
            let opts = SimpleFileOptions::default()
                .unix_permissions(snapshot.mode & 0o777)
                .last_modified_time(unix_to_dos(snapshot.mtime_sec));
            let writer = self.w()?;
            writer.add_directory(name, opts).map_err(|e| e.to_string())?;
            return Ok(());
        }
        if snapshot.is_symlink {
            let target = snapshot
                .link_target
                .clone()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned();
            return self.add_symlink_entry(&name, &target, snapshot.mode & 0o7777, snapshot.mtime_sec);
        }
        // tar-only kinds: merging copies entry data into a zip, which
        // only makes sense for regular files. Hard links have no data
        // of their own and devices cannot be represented; both are
        // rejected (the launcher only ever merges jars/zips, so this
        // path is theoretical).
        if reader.current_is_hardlink() || !snapshot.is_file() {
            return Err(format!("cannot merge entry into a zip: {name}"));
        }
        let opts = writer_options(snapshot.mode, snapshot.mtime_sec, snapshot.size >= u32::MAX as u64);
        let writer = self.w()?;
        writer.start_file(name, opts).map_err(|e| e.to_string())?;
        let mut writer = &mut *writer;
        reader.stream_current_into(&mut writer)?;
        Ok(())
    }

    fn add_symlink_entry(&mut self, name: &str, target: &str, mode: u32, mtime: i64) -> Result<(), String> {
        let opts = SimpleFileOptions::default()
            .compression_method(CompressionMethod::Stored)
            .unix_permissions(0o777 | (mode & 0o777))
            .last_modified_time(unix_to_dos(mtime));
        let writer = self.w()?;
        writer.add_symlink(name.to_string(), target, opts).map_err(|e| e.to_string())
    }

    /// `ArchiveWriter::close()`: write the central directory. Errors are
    /// reported once here; a second call is a no-op.
    pub fn close(&mut self) -> Result<(), String> {
        if self.finished {
            return Ok(());
        }
        self.finished = true;
        let writer = match self.writer.take() {
            Some(w) => w,
            None => return Ok(()),
        };
        match writer.finish() {
            Ok(file) => {
                file.sync_all().map_err(|e| {
                    let t = format!("Failed to close archive {}: {}", self.path.display(), io_text(&e));
                    self.set_error(t.clone());
                    t
                })
            }
            Err(e) => {
                let t = format!("Failed to close archive {}: {}", self.path.display(), e);
                self.set_error(t.clone());
                Err(t)
            }
        }
    }
}

impl Drop for ZipWriterHandle {
    fn drop(&mut self) {
        // The old ArchiveWriter destructor called close(), finalizing the
        // zip; do the same best-effort so a forgotten close() still leaves
        // a readable archive.
        if !self.finished {
            let _ = self.close();
        }
    }
}

fn mtime_of(md: &std::fs::Metadata) -> i64 {
    md.modified()
        .ok()
        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

#[cfg(unix)]
fn mode_of(md: &std::fs::Metadata) -> u32 {
    use std::os::unix::fs::MetadataExt;
    // st_mode already carries the file type bits.
    md.mode()
}

#[cfg(not(unix))]
fn mode_of(_md: &std::fs::Metadata) -> u32 {
    // No unix mode on Windows; the old code's BHFI path produced
    // 0666-style modes, the practical effect of which is rw for the
    // owner. 0644 keeps exports consistent.
    0o644
}

// ---------------------------------------------------------------------------
// format dispatch (zip / tar / tar.gz)
// ---------------------------------------------------------------------------

/// The archive reader behind the `pmc_zip_reader_*` FFI: a zip or a
/// tar (optionally gzip-compressed), picked by sniffing the file's
/// actual bytes - never its extension, because the temp files the
/// launcher downloads (`ArchiveDownloadTask`) carry whatever name the
/// server sent.
pub enum AnyReader {
    Zip(ZipReader),
    Tar(crate::tar::TarReader),
}

impl AnyReader {
    pub fn open(path: &Path) -> Result<AnyReader, String> {
        let mut file = File::open(path).map_err(|e| io_text(&e))?;
        let mut first = [0u8; 512];
        let mut n = 0usize;
        while n < 512 {
            match file.read(&mut first[n..]) {
                Ok(0) => break,
                Ok(k) => n += k,
                Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
                Err(e) => return Err(io_text(&e)),
            }
        }
        // gzip magic: 1f 8b - a tar.gz/.tgz (a gzip stream of anything
        // else fails inside TarReader::open with the inflate error)
        if n >= 2 && first[0] == 0x1f && first[1] == 0x8b {
            return Ok(AnyReader::Tar(crate::tar::TarReader::open(path, true)?));
        }
        // zip magic: local header, central directory or EOCD signature
        if n >= 4
            && (&first[..4] == b"PK\x03\x04" || &first[..4] == b"PK\x05\x06" || &first[..4] == b"PK\x07\x08")
        {
            return Ok(AnyReader::Zip(ZipReader::open(path)?));
        }
        // a checksum-valid (or all-zero) 512-byte tar header
        if looks_like_tar_header(&first[..n]) {
            return Ok(AnyReader::Tar(crate::tar::TarReader::open(path, false)?));
        }
        // last chance: a zip with junk glued in front (self-extractors,
        // the junk-prefix test) - the zip crate locates the EOCD from
        // the end of the file
        if let Ok(z) = ZipReader::open(path) {
            return Ok(AnyReader::Zip(z));
        }
        Err("invalid or unsupported archive file".to_string())
    }

    pub fn last_error(&self) -> &str {
        match self {
            AnyReader::Zip(r) => r.last_error(),
            AnyReader::Tar(r) => r.last_error(),
        }
    }

    pub fn error_cstring(&self) -> &std::ffi::CString {
        match self {
            AnyReader::Zip(r) => &r.error,
            AnyReader::Tar(r) => &r.error,
        }
    }

    pub fn set_error(&mut self, msg: String) {
        match self {
            AnyReader::Zip(r) => r.set_error(msg),
            AnyReader::Tar(r) => r.set_error(msg),
        }
    }

    pub fn snapshot(&self) -> Option<&EntrySnapshot> {
        match self {
            AnyReader::Zip(r) => r.snapshot(),
            AnyReader::Tar(r) => r.snapshot(),
        }
    }

    pub fn current_is_hardlink(&self) -> bool {
        match self {
            AnyReader::Zip(_) => false,
            AnyReader::Tar(r) => r.current_is_hardlink(),
        }
    }

    pub fn next(&mut self) -> Result<bool, ()> {
        match self {
            AnyReader::Zip(r) => r.next(),
            AnyReader::Tar(r) => r.next(),
        }
    }

    pub fn seek(&mut self, name: &str) -> bool {
        match self {
            AnyReader::Zip(r) => r.seek(name),
            AnyReader::Tar(r) => r.seek(name),
        }
    }

    pub fn read_current_vec(&mut self) -> (Vec<u8>, Option<String>) {
        match self {
            AnyReader::Zip(r) => r.read_current_vec(),
            AnyReader::Tar(r) => r.read_current_vec(),
        }
    }

    pub fn stream_current_into(&mut self, w: &mut dyn Write) -> Result<(), String> {
        match self {
            AnyReader::Zip(r) => r.stream_current_into(w),
            AnyReader::Tar(r) => r.stream_current_into(w),
        }
    }

    pub fn extract_current(&mut self, dest: &str, root: Option<&str>) -> Result<(), String> {
        match self {
            AnyReader::Zip(r) => r.extract_current(dest, root),
            AnyReader::Tar(r) => r.extract_current(dest, root),
        }
    }
}

/// Content-based tar detection: an empty file counts as an empty archive
/// (libarchive-lenient), an all-zero first block is the empty-tar
/// marker, and anything else must carry a valid header checksum.
fn looks_like_tar_header(buf: &[u8]) -> bool {
    if buf.is_empty() {
        return true;
    }
    if buf.len() < 512 {
        return false;
    }
    if buf.iter().all(|b| *b == 0) {
        return true;
    }
    let sum = (buf[..148].iter().chain(&buf[156..]).fold(0u32, |a, b| a + *b as u32)).wrapping_add(8 * 32);
    let header = tar::Header::from_byte_slice(buf);
    header.cksum().map(|c| c == sum).unwrap_or(false)
}

// ---------------------------------------------------------------------------
// C ABI (declared in include/pollymc_core.h)
// ---------------------------------------------------------------------------

/// Mirrors `struct pmc_zip_entry` from the public header. `name` and
/// `link_target` point into the reader's current snapshot (NUL-terminated
/// CStrings owned by it); they stay valid until the next
/// `pmc_zip_reader_next`/`pmc_zip_reader_seek` call or until the reader
/// is freed.
#[repr(C)]
pub struct PmcZipEntry {
    pub name: *const c_char,
    pub link_target: *const c_char,
    pub size: u64,
    pub mtime_sec: i64,
    pub mtime_nsec: i32,
    pub mode: u32,
    pub is_dir: bool,
    pub is_file: bool,
    pub is_symlink: bool,
    pub is_hardlink: bool,
}

/// Mirrors `struct pmc_zip_reader`; opaque in the header.
pub struct PmcZipReader {
    inner: AnyReader,
}

fn utf8_arg(data: *const c_char, len: usize) -> Option<String> {
    // NULL with len 0 means the empty string; NULL with a length (or any
    // invalid UTF-8) is rejected. The explicit NULL check keeps
    // from_raw_parts from ever seeing a null pointer (its debug-mode
    // precondition on newer toolchains).
    if data.is_null() {
        return if len == 0 { Some(String::new()) } else { None };
    }
    // SAFETY: the caller guarantees `data` points to `len` readable bytes.
    let bytes = unsafe { std::slice::from_raw_parts(data as *const u8, len) };
    String::from_utf8(bytes.to_vec()).ok()
}

fn to_c_str(s: &std::ffi::CString) -> *const c_char {
    s.as_ptr() as *const c_char
}

/// A static empty C string ("" + NUL) for the null-handle error paths.
pub(crate) fn empty_c_str() -> *const c_char {
    b"\0".as_ptr() as *const c_char
}

/// Open an archive for reading: zip, tar or gzip-compressed tar, chosen
/// by the file's magic bytes (see [`AnyReader::open`]). NULL on failure
/// (cannot open, unsupported format). Free with [`pmc_zip_reader_free`].
///
/// Safety: C ABI entry point; `path` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_reader_open(path: *const c_char, path_len: usize) -> *mut PmcZipReader {
    panic::catch_unwind(AssertUnwindSafe(|| {
        let path = match utf8_arg(path, path_len) {
            Some(p) => p,
            None => return std::ptr::null_mut(),
        };
        match AnyReader::open(Path::new(&path)) {
            Ok(r) => Box::into_raw(Box::new(PmcZipReader { inner: r })),
            Err(_) => std::ptr::null_mut(),
        }
    }))
    .unwrap_or(std::ptr::null_mut())
}

/// Free a reader returned by [`pmc_zip_reader_open`]. NULL is allowed.
///
/// Safety: C ABI entry point; takes ownership of `reader`.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_reader_free(reader: *mut PmcZipReader) {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if !reader.is_null() {
            // SAFETY: the caller passes the pointer from pmc_zip_reader_open
            // exactly once.
            drop(unsafe { Box::from_raw(reader) });
        }
    }))
    .unwrap_or(())
}

fn fill_entry(reader: &PmcZipReader, out: *mut PmcZipEntry) {
    let snap = match reader.inner.snapshot() {
        Some(s) => s,
        None => return,
    };
    // SAFETY: the caller guarantees `out` points to a valid pmc_zip_entry.
    let out = unsafe { &mut *out };
    out.name = to_c_str(&snap.name);
    out.link_target = snap.link_target.as_ref().map(to_c_str).unwrap_or(std::ptr::null());
    out.size = snap.size;
    out.mtime_sec = snap.mtime_sec;
    out.mtime_nsec = snap.mtime_nsec as i32;
    out.mode = snap.mode;
    out.is_dir = snap.is_dir;
    out.is_file = snap.is_file();
    out.is_symlink = snap.is_symlink;
    out.is_hardlink = reader.inner.current_is_hardlink(); // tar only
}

/// Advance to the next entry: 1 = `out` was filled, 0 = end of archive,
/// -1 = read error (iteration stops; the text is in
/// [`pmc_zip_reader_last_error`]).
///
/// Safety: C ABI entry point; `out` is only written when returning 1 and
/// is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_reader_next(reader: *mut PmcZipReader, out: *mut PmcZipEntry) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if reader.is_null() {
            return -1;
        }
        // SAFETY: the caller passes a valid reader handle.
        let reader = unsafe { &mut *reader };
        match reader.inner.next() {
            Ok(true) => {
                if !out.is_null() {
                    fill_entry(reader, out);
                }
                1
            }
            Ok(false) => 0,
            Err(()) => -1,
        }
    }))
    .unwrap_or(-1)
}

/// Snapshot of the CURRENT entry (after a successful next/seek): fills
/// `out` and returns 1, or returns 0 when no entry is current. Mirrors
/// reading the File the old goToFile() returned.
///
/// Safety: C ABI entry point; `out` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_reader_current(reader: *mut PmcZipReader, out: *mut PmcZipEntry) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if reader.is_null() || out.is_null() {
            return 0;
        }
        // SAFETY: the caller passes a valid reader handle.
        let reader = unsafe { &*reader };
        if reader.inner.snapshot().is_some() {
            fill_entry(reader, out);
            1
        } else {
            0
        }
    }))
    .unwrap_or(0)
}

/// Seek to the first entry named exactly `name` (the `goToFile` scan):
/// 1 = found (the entry becomes current), 0 = not found.
///
/// Safety: C ABI entry point; `name` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_reader_seek(reader: *mut PmcZipReader, name: *const c_char, name_len: usize) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if reader.is_null() {
            return 0;
        }
        let name = match utf8_arg(name, name_len) {
            Some(n) => n,
            None => return 0,
        };
        // SAFETY: the caller passes a valid reader handle.
        let reader = unsafe { &mut *reader };
        if reader.inner.seek(&name) { 1 } else { 0 }
    }))
    .unwrap_or(0)
}

/// Last error text of the reader ("" when none). Borrowed until the next
/// call on the reader.
///
/// Safety: C ABI entry point; the result is borrowed from `reader`.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_reader_last_error(reader: *mut PmcZipReader) -> *const c_char {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if reader.is_null() {
            return empty_c_str();
        }
        // SAFETY: the caller passes a valid reader handle.
        let reader = unsafe { &*reader };
        to_c_str(reader.inner.error_cstring())
    }))
    .unwrap_or(empty_c_str())
}

/// `ArchiveReader::File::readAll`: read the whole current entry. The
/// returned buffer (always non-NULL) holds the bytes read so far - on a
/// failure it is the partial data and `*out_status` (when non-NULL) is
/// non-zero. Free the buffer with `pmc_buffer_free`.
///
/// Safety: C ABI entry point; `out` must point to writable memory for a
/// pointer, or be NULL.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_reader_read_current(
    reader: *mut PmcZipReader,
    out: *mut *mut PmcBuffer,
    out_status: *mut c_int,
) {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if !out_status.is_null() {
            // SAFETY: caller guarantees writability.
            unsafe { *out_status = 0 };
        }
        if reader.is_null() || out.is_null() {
            if !out.is_null() {
                // SAFETY: caller guarantees writability.
                unsafe { *out = std::ptr::null_mut() };
            }
            return;
        }
        // SAFETY: the caller passes a valid reader handle.
        let reader = unsafe { &mut *reader };
        let (data, err) = reader.inner.read_current_vec();
        if let Some(e) = err {
            reader.inner.set_error(e);
            if !out_status.is_null() {
                // SAFETY: caller guarantees writability.
                unsafe { *out_status = -1 };
            }
        }
        // SAFETY: caller guarantees writability.
        unsafe { *out = into_pmc_buffer(data) };
    }))
    .unwrap_or(())
}

/// Mirrors `struct pmc_zip_writer`; opaque in the header.
pub struct PmcZipWriter {
    inner: ZipWriterHandle,
}

/// Create a new zip at `path` (truncating). NULL on failure. Free with
/// [`pmc_zip_writer_free`].
///
/// Safety: C ABI entry point; `path` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_writer_open(path: *const c_char, path_len: usize) -> *mut PmcZipWriter {
    panic::catch_unwind(AssertUnwindSafe(|| {
        let path = match utf8_arg(path, path_len) {
            Some(p) => p,
            None => return std::ptr::null_mut(),
        };
        match ZipWriterHandle::open(Path::new(&path)) {
            Ok(w) => Box::into_raw(Box::new(PmcZipWriter { inner: w })),
            Err(_) => std::ptr::null_mut(),
        }
    }))
    .unwrap_or(std::ptr::null_mut())
}

/// Free a writer. Finalizes the zip unless [`pmc_zip_writer_close`] was
/// already called (the old ArchiveWriter destructor did the same).
///
/// Safety: C ABI entry point; takes ownership of `writer`.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_writer_free(writer: *mut PmcZipWriter) {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if !writer.is_null() {
            // SAFETY: caller passes the pointer from pmc_zip_writer_open
            // exactly once; Drop finalizes the archive when needed.
            drop(unsafe { Box::from_raw(writer) });
        }
    }))
    .unwrap_or(())
}

/// `ArchiveWriter::addFile(fileName, fileDest)`. 0 = success, -1 = failure
/// (see [`pmc_zip_writer_last_error`]).
///
/// Safety: C ABI entry point; both strings are borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_writer_add_file(
    writer: *mut PmcZipWriter,
    fs_path: *const c_char,
    fs_path_len: usize,
    dest_name: *const c_char,
    dest_name_len: usize,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        let (fs_path, dest_name) = match (utf8_arg(fs_path, fs_path_len), utf8_arg(dest_name, dest_name_len)) {
            (Some(f), Some(d)) => (f, d),
            _ => return -1,
        };
        if writer.is_null() {
            return -1;
        }
        // SAFETY: the caller passes a valid writer handle.
        let writer = unsafe { &mut *writer };
        match writer.inner.add_fs_file(&fs_path, &dest_name) {
            Ok(()) => 0,
            Err(e) => {
                writer.inner.set_error(e);
                -1
            }
        }
    }))
    .unwrap_or(-1)
}

/// `ArchiveWriter::addFile(fileDest, data)` (perm 0644).
///
/// Safety: C ABI entry point; `dest_name` and `data` are borrowed for the
/// call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_writer_add_bytes(
    writer: *mut PmcZipWriter,
    dest_name: *const c_char,
    dest_name_len: usize,
    data: *const u8,
    data_len: usize,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        let dest_name = match utf8_arg(dest_name, dest_name_len) {
            Some(d) => d,
            None => return -1,
        };
        if writer.is_null() || (data.is_null() && data_len != 0) {
            return -1;
        }
        // SAFETY: caller guarantees `data` points to `data_len` readable
        // bytes.
        let data = unsafe { std::slice::from_raw_parts(data, data_len) };
        // SAFETY: the caller passes a valid writer handle.
        let writer = unsafe { &mut *writer };
        match writer.inner.add_bytes(&dest_name, data) {
            Ok(()) => 0,
            Err(e) => {
                writer.inner.set_error(e);
                -1
            }
        }
    }))
    .unwrap_or(-1)
}

/// `ArchiveWriter::addFile(ArchiveReader::File*)`: copy the reader's
/// current entry into the writer. `dest_name` NULL or empty keeps the
/// entry's own name.
///
/// Safety: C ABI entry point; `dest_name` is borrowed for the call only;
/// `reader` is borrowed (not consumed) for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_writer_add_from_reader(
    writer: *mut PmcZipWriter,
    reader: *mut PmcZipReader,
    dest_name: *const c_char,
    dest_name_len: usize,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if writer.is_null() || reader.is_null() {
            return -1;
        }
        let dest_name = if dest_name.is_null() {
            None
        } else {
            utf8_arg(dest_name, dest_name_len)
        };
        // SAFETY: the caller passes valid handles; they are distinct
        // objects (the C++ types enforce that too).
        let writer = unsafe { &mut *writer };
        let reader = unsafe { &mut *reader };
        match writer.inner.add_from_reader(&mut reader.inner, dest_name.as_deref()) {
            Ok(()) => 0,
            Err(e) => {
                writer.inner.set_error(e);
                -1
            }
        }
    }))
    .unwrap_or(-1)
}

/// `ArchiveWriter::close()`: write the central directory. 0 = success.
///
/// Safety: C ABI entry point; the handle stays valid afterwards.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_writer_close(writer: *mut PmcZipWriter) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if writer.is_null() {
            return -1;
        }
        // SAFETY: the caller passes a valid writer handle.
        let writer = unsafe { &mut *writer };
        match writer.inner.close() {
            Ok(()) => 0,
            Err(_) => -1,
        }
    }))
    .unwrap_or(-1)
}

/// Last error text of the writer ("" when none). Borrowed until the next
/// call on the writer.
///
/// Safety: C ABI entry point; the result is borrowed from `writer`.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_writer_last_error(writer: *mut PmcZipWriter) -> *const c_char {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if writer.is_null() {
            return empty_c_str();
        }
        // SAFETY: the caller passes a valid writer handle.
        let writer = unsafe { &*writer };
        to_c_str(&writer.inner.error)
    }))
    .unwrap_or(empty_c_str())
}

/// Extract the reader's current entry to `dest_path` with the disk-writer
/// security policy (see the module docs). `root` NULL or length 0 = no
/// root check. 0 = success, -1 = failure with the reason in
/// [`pmc_zip_reader_last_error`].
///
/// Safety: C ABI entry point; `dest_path` and `root` are borrowed for the
/// call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_zip_extract_current(
    reader: *mut PmcZipReader,
    dest_path: *const c_char,
    dest_path_len: usize,
    root: *const c_char,
    root_len: usize,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if reader.is_null() {
            return -1;
        }
        let dest = match utf8_arg(dest_path, dest_path_len) {
            Some(d) if !d.is_empty() => d,
            _ => return -1,
        };
        let root = if root.is_null() || root_len == 0 {
            None
        } else {
            utf8_arg(root, root_len)
        };
        // SAFETY: the caller passes a valid reader handle.
        let reader = unsafe { &mut *reader };
        match reader.inner.extract_current(&dest, root.as_deref()) {
            Ok(()) => 0,
            Err(e) => {
                reader.inner.set_error(e);
                -1
            }
        }
    }))
    .unwrap_or(-1)
}
