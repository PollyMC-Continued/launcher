//! Tar archive reading (`.tar`, `.tar.gz`, `.tgz`), the second backend of
//! the archive reader that `launcher/archive/ArchiveReader.cpp` talks to
//! through the `pmc_zip_reader_*` C ABI (the zip backend lives in
//! [`crate::zip`]; the FFI layer and the extraction security policy are
//! shared with it there).
//!
//! Why tar at all: Java runtime downloads. The launcher's java metadata
//! (meta.prismlauncher.org components `net.minecraft.java`,
//! `net.adoptium.java`, `com.azul.java`, `com.ibm.java`, fetched
//! 2026-12-11) serves `.tar.gz` for every non-Windows `runtimeOS` from
//! Adoptium, IBM and Mojang's own linux-arm64 entries, and `.zip` for
//! Windows - `launcher/java/download/ArchiveDownloadTask.cpp` feeds
//! whatever arrives into `ArchiveReader` + `ExtractZipTask`. The old
//! libarchive reader read both; so must the port.
//!
//! Tar has no central directory, so unlike zip this backend is built
//! around one sequential scan:
//!
//! * `next()` serves a listing that was collected by a single pass on
//!   first use (the old libarchive `parse()` also read the archive
//!   front-to-back, and `collectFiles` needs the full listing anyway).
//!   A broken entry ends the listing early without failing it - the
//!   same "parse stops at the first read error" behavior the zip
//!   backend has.
//! * `seek()` (`goToFile`) is a linear scan of that listing; reading or
//!   extracting an entry re-opens the file and skips forward to it.
//!   **Every random access is O(n) in archive size** - exactly the cost
//!   the old libarchive reader paid when its `goToFile` had to re-parse
//!   from the start.
//! * The common flow - `parse()` iterating entries in order and calling
//!   `writeFile`/`readAll` on each - keeps one open stream that is
//!   already positioned at the current entry's data, so extracting a
//!   whole archive (Java runtimes) stays a single pass.
//!
//! Header parsing, PAX extended headers and GNU long names follow the
//! `tar` crate's semantics (crate version 0.4.43): name resolution
//! prefers a GNU long name over a PAX `path` record over the header
//! field; a PAX `size` record applies only when the header size field
//! is zero; extension blocks (`x`, `L`, `K`) are only honored when the
//! header carries `ustar`/GNU magic; global PAX headers (`g`) are
//! listed as entries and not applied. The differential test in
//! `tests/tar_integration.rs` asserts this parser's listing against the
//! crate's own `Archive::entries()` for every fixture, GNU-, ustar- and
//! PAX-formatted, so the two cannot drift apart.
//!
//! Security policy (shared with the zip backend, extended for tar):
//! `..` components, absolute and drive-letter paths, symlink targets
//! and hard-link targets escaping the extraction root are rejected
//! (`willEscapeRoot()` of the old ArchiveReader.cpp:175-198); nothing is
//! written through symlinked parent directories; directories are
//! extracted with `mode | 0o700` so later entries always fit under
//! them; modes are masked to `0o777`; sizes from headers are never
//! used to pre-allocate (buffers grow with the bytes actually read).
//! Device nodes, fifos and volume headers are listed but skipped during
//! extraction instead of failing it; GNU sparse entries are listed but
//! refuse to read/extract (the old libarchive read them - see the
//! differences list in the Phase 2 report).

use std::ffi::CString;
use std::fs::File;
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};

use flate2::read::GzDecoder;
use tar::{EntryType, Header};

use crate::zip::{error_cstring, io_text, EntryKind, EntrySnapshot};

/// Block size of every tar header (and of the data padding).
const BLOCK: u64 = 512;
/// Data moves in 64 KiB chunks, like the zip backend and the old
/// `copy_data` loop.
const CHUNK: usize = 64 * 1024;
/// PAX/GNU extension payloads above this size are rejected at listing
/// time (real ones are a few KiB; the cap keeps a hostile header from
/// driving a huge allocation).
const MAX_EXTENSION: u64 = 1024 * 1024;
/// `S_IF*` type bits (kept in sync with zip.rs).
const S_IFREG: u32 = 0o100_000;
const S_IFDIR: u32 = 0o040_000;
const S_IFLNK: u32 = 0o120_000;

// ---------------------------------------------------------------------------
// header sequencing (one pass, shared by listing and data sessions)
// ---------------------------------------------------------------------------

/// A parsed real entry (extension blocks already consumed and applied).
struct RawTarEntry {
    name_bytes: Vec<u8>,
    link_bytes: Option<Vec<u8>>,
    size: u64,
    mtime_sec: i64,
    mtime_nsec: u32,
    mode: u32,
    kind: EntryKind,
}

/// Read the next effective header from `stream`, transparently consuming
/// PAX (`x`) and GNU long-name (`L`/`K`) extension blocks, with exactly
/// the precedence the tar crate uses. `Ok(None)` = end of archive.
fn read_effective_header(stream: &mut dyn Read) -> io::Result<Option<RawTarEntry>> {
    let mut gnu_name: Option<Vec<u8>> = None;
    let mut gnu_link: Option<Vec<u8>> = None;
    let mut pax: Option<PaxRecords> = None;
    loop {
        let mut block = [0u8; BLOCK as usize];
        if !read_exact_or_eof(stream, &mut block)? {
            return Ok(None);
        }
        if block.iter().all(|b| *b == 0) {
            // The crate treats any all-zero block as the end (GNU tar
            // writes two; a single one is tolerated).
            return Ok(None);
        }
        let header = Header::from_byte_slice(&block);
        // Checksum - the crate's formula and error text.
        let sum = (block[..148].iter().chain(&block[156..]).fold(0u32, |a, b| a + *b as u32))
            .wrapping_add(8 * 32);
        if sum != header.cksum()? {
            return Err(other("archive header checksum mismatch"));
        }

        // Extension blocks only count for ustar/GNU headers, matching
        // the crate's `is_recognized_header` check.
        let recognized = header.as_ustar().is_some() || header.as_gnu().is_some();
        let ty = header.entry_type();
        if recognized && ty == EntryType::GNULongName {
            if gnu_name.is_some() {
                return Err(other("two long name entries describing the same member"));
            }
            gnu_name = Some(read_extension_data(stream, header)?);
            continue;
        }
        if recognized && ty == EntryType::GNULongLink {
            if gnu_link.is_some() {
                return Err(other("two long name entries describing the same member"));
            }
            gnu_link = Some(read_extension_data(stream, header)?);
            continue;
        }
        if recognized && ty == EntryType::XHeader {
            if pax.is_some() {
                return Err(other("two pax extensions entries describing the same member"));
            }
            let data = read_extension_data(stream, header)?;
            pax = Some(PaxRecords::parse(&data)?);
            continue;
        }

        // A real entry. Name/link precedence: GNU long name, then the
        // PAX record, then the plain header field.
        let name_bytes = match gnu_name {
            Some(mut b) => {
                trim_nul(&mut b);
                b
            }
            None => match pax.as_ref().and_then(|p| p.value(b"path")) {
                Some(b) => b.to_vec(),
                None => header.path_bytes().to_vec(),
            },
        };
        let mut link_bytes = match gnu_link {
            Some(mut b) => {
                trim_nul(&mut b);
                Some(b)
            }
            None => match pax.as_ref().and_then(|p| p.value(b"linkpath")) {
                Some(b) => Some(b.to_vec()),
                None => header.link_name_bytes().map(|b| b.to_vec()),
            },
        };
        if link_bytes.as_deref() == Some(&[][..]) {
            link_bytes = None;
        }

        // A PAX size record only applies when the header size is zero
        // (ustar cannot store >8 GiB octal, so writers put 0 there and
        // the real size in the record).
        let mut size = header.entry_size()?;
        if size == 0 {
            if let Some(pax_size) =
                pax.as_ref().and_then(|p| p.value(b"size")).and_then(parse_pax_u64)
            {
                size = pax_size;
            }
        }

        // mtime: the PAX record carries sub-second precision; the
        // header field is whole seconds.
        let (mtime_sec, mtime_nsec) = match pax.as_ref().and_then(|p| p.value(b"mtime")).and_then(parse_pax_time) {
            Some(t) => t,
            None => (header.mtime().unwrap_or(0) as i64, 0),
        };

        let mode = header.mode().unwrap_or(0) & 0o7777;
        let kind = match ty {
            EntryType::Regular | EntryType::Continuous => EntryKind::File,
            EntryType::Directory => EntryKind::Dir,
            EntryType::Symlink => EntryKind::Symlink,
            EntryType::Link => EntryKind::Hardlink,
            EntryType::GNUSparse => EntryKind::Unsupported,
            // char/block devices, fifos, global pax headers, volume
            // headers, multivolume markers and unknown types: listed
            // but never created on disk.
            _ => EntryKind::Special,
        };
        return Ok(Some(RawTarEntry {
            name_bytes,
            link_bytes,
            size,
            mtime_sec,
            mtime_nsec,
            mode,
            kind,
        }));
    }
}

/// Read the data of the current (extension) entry plus its padding.
fn read_extension_data(stream: &mut dyn Read, header: &Header) -> io::Result<Vec<u8>> {
    let size = header.entry_size()?;
    if size > MAX_EXTENSION {
        return Err(other("tar extension entry is suspiciously large"));
    }
    let mut data = vec![0u8; size as usize];
    stream.read_exact(&mut data)?;
    skip_padding(stream, size)?;
    Ok(data)
}

/// Skip `size` data bytes plus padding, in bounded chunks. The declared
/// size is never used to allocate anything.
fn skip_entry_data(stream: &mut dyn Read, size: u64) -> io::Result<()> {
    let mut left = size;
    let mut buf = vec![0u8; CHUNK.min(64 * 1024)];
    while left > 0 {
        let want = buf.len().min(left as usize);
        match stream.read(&mut buf[..want]) {
            Ok(0) => return Err(unexpected_eof()),
            Ok(n) => left -= n as u64,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    skip_padding(stream, size)
}

fn skip_padding(stream: &mut dyn Read, size: u64) -> io::Result<()> {
    let pad = (BLOCK - size % BLOCK) % BLOCK;
    if pad > 0 {
        let mut buf = [0u8; BLOCK as usize];
        stream.read_exact(&mut buf[..pad as usize]).map_err(|_| unexpected_eof())?;
    }
    Ok(())
}

fn trim_nul(bytes: &mut Vec<u8>) {
    if bytes.last() == Some(&0) {
        bytes.pop();
    }
}

fn other(msg: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, msg)
}

fn unexpected_eof() -> io::Error {
    io::Error::new(io::ErrorKind::UnexpectedEof, "archive ended inside an entry")
}

/// `read_exact`, but a clean EOF before the first byte is `Ok(false)`
/// (end of archive), while EOF halfway through is an error.
fn read_exact_or_eof(stream: &mut dyn Read, buf: &mut [u8]) -> io::Result<bool> {
    let mut done = 0;
    while done < buf.len() {
        match stream.read(&mut buf[done..]) {
            Ok(0) => {
                return if done == 0 {
                    Ok(false)
                } else {
                    Err(unexpected_eof())
                };
            }
            Ok(n) => done += n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    Ok(true)
}

// ---------------------------------------------------------------------------
// PAX records
// ---------------------------------------------------------------------------

/// Parsed `key=value` records of one PAX extended header.
struct PaxRecords {
    data: Vec<u8>,
    /// (start, end) of each record's `key=value` body.
    spans: Vec<(usize, usize)>,
}

impl PaxRecords {
    /// Records are `<len> key=value\n`, where `<len>` counts itself, the
    /// space, the body and the trailing newline.
    fn parse(data: &[u8]) -> io::Result<PaxRecords> {
        let mut spans = Vec::new();
        let mut pos = 0usize;
        while pos < data.len() {
            let sp = match data[pos..].iter().position(|b| *b == b' ') {
                Some(i) => pos + i,
                None => return Err(other("malformed pax extensions")),
            };
            let len = std::str::from_utf8(&data[pos..sp])
                .ok()
                .and_then(|s| s.parse::<usize>().ok())
                .ok_or_else(|| other("malformed pax extensions"))?;
            // the length must cover digits+space+body+newline and stay
            // inside the entry data
            let end = match pos.checked_add(len) {
                Some(e) if e <= data.len() && len > sp - pos + 2 => e - 1,
                _ => return Err(other("malformed pax extensions")),
            };
            if data[end] != b'\n' {
                return Err(other("malformed pax extensions"));
            }
            spans.push((sp + 1, end));
            pos += len;
        }
        Ok(PaxRecords { data: data.to_vec(), spans })
    }

    /// The raw value bytes of the first record named `key`.
    fn value(&self, key: &[u8]) -> Option<&[u8]> {
        for &(start, end) in &self.spans {
            let body = &self.data[start..end];
            if let Some(eq) = body.iter().position(|b| *b == b'=') {
                if &body[..eq] == key {
                    return Some(&body[eq + 1..]);
                }
            }
        }
        None
    }
}

fn parse_pax_u64(v: &[u8]) -> Option<u64> {
    std::str::from_utf8(v).ok()?.trim().parse().ok()
}

/// `mtime` records look like `1700000000.123456789` (fraction optional,
/// sign allowed). Returns (seconds, nanoseconds).
fn parse_pax_time(v: &[u8]) -> Option<(i64, u32)> {
    let s = std::str::from_utf8(v).ok()?.trim();
    let (sec, frac) = match s.split_once('.') {
        Some((a, b)) => (a, Some(b)),
        None => (s, None),
    };
    let sec: i64 = sec.parse().ok()?;
    let mut nsec = 0u32;
    if let Some(frac) = frac {
        let mut scaled = 0u64;
        let mut digits = 0u32;
        for d in frac.bytes() {
            if digits == 9 || !d.is_ascii_digit() {
                break;
            }
            scaled = scaled * 10 + (d - b'0') as u64;
            digits += 1;
        }
        if digits > 0 {
            nsec = (scaled * 10u64.pow(9 - digits)) as u32;
        }
    }
    Some((sec, nsec))
}

// ---------------------------------------------------------------------------
// session (one open stream, lazily positioned at an entry's data)
// ---------------------------------------------------------------------------

/// An open decode stream (`BufReader<File>` or `GzDecoder<BufReader<File>>`)
/// positioned at some entry's data.
struct TarSession {
    inner: Box<dyn Read + Send>,
    /// Index of the entry whose data is next in the stream.
    pos: Option<usize>,
    /// Index of the entry whose HEADER the stream will read next.
    next_header: usize,
    /// Data bytes left for entry `pos` (a partial earlier read resumes
    /// here), and the padding after them.
    remaining: u64,
    pad: u64,
}

impl TarSession {
    fn open(path: &Path, gzip: bool) -> io::Result<TarSession> {
        let file = File::open(path)?;
        let inner: Box<dyn Read + Send> = if gzip {
            Box::new(GzDecoder::new(io::BufReader::with_capacity(CHUNK, file)))
        } else {
            Box::new(io::BufReader::with_capacity(CHUNK, file))
        };
        Ok(TarSession { inner, pos: None, next_header: 0, remaining: 0, pad: 0 })
    }

    /// Position the stream at the DATA of entry `idx`. Moving forward
    /// only skips bytes; moving backwards re-opens and rescans (tar
    /// streams cannot seek, least of all through gzip) - the O(n)
    /// goToFile of the old reader.
    fn position(&mut self, idx: usize, path: &Path, gzip: bool) -> io::Result<()> {
        if self.pos == Some(idx) {
            return Ok(());
        }
        if self.next_header > idx + 1 {
            // the target lies behind the stream: restart
            *self = TarSession::open(path, gzip)?;
        }
        while self.next_header <= idx {
            // discard the rest of the previous entry's data + padding
            if self.pos.is_some() {
                if self.remaining > 0 {
                    let mut left = self.remaining;
                    let mut buf = [0u8; CHUNK];
                    while left > 0 {
                        let want = buf.len().min(left as usize);
                        let n = self.inner.read(&mut buf[..want]).map_err(|_| unexpected_eof())?;
                        if n == 0 {
                            return Err(unexpected_eof());
                        }
                        left -= n as u64;
                    }
                }
                if self.pad > 0 {
                    let mut buf = [0u8; BLOCK as usize];
                    self.inner
                        .read_exact(&mut buf[..self.pad as usize])
                        .map_err(|_| unexpected_eof())?;
                }
                self.remaining = 0;
                self.pad = 0;
            }
            let entry = read_effective_header(&mut self.inner)?.ok_or_else(unexpected_eof)?;
            self.pos = Some(self.next_header);
            self.next_header += 1;
            self.remaining = entry.size;
            self.pad = (BLOCK - entry.size % BLOCK) % BLOCK;
            if self.pos == Some(idx) {
                return Ok(());
            }
        }
        unreachable!("position() loop cannot fall through");
    }

    /// Stream the current entry's remaining data into `w` in 64 KiB
    /// chunks. The declared size is never trusted for allocation: the
    /// loop takes what the stream delivers.
    fn stream_into(&mut self, w: &mut dyn Write) -> Result<(), String> {
        let mut buf = vec![0u8; CHUNK];
        while self.remaining > 0 {
            let want = buf.len().min(self.remaining as usize);
            match self.inner.read(&mut buf[..want]) {
                Ok(0) => return Err("archive ended inside an entry (unexpected end of file)".to_string()),
                Ok(n) => {
                    self.remaining -= n as u64;
                    w.write_all(&buf[..n]).map_err(|e| io_text(&e))?;
                }
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                Err(e) => return Err(io_text(&e)),
            }
        }
        Ok(())
    }

    /// Read the current entry's remaining data into a Vec that grows
    /// with the bytes actually produced, never with the declared size.
    fn read_to_vec(&mut self) -> (Vec<u8>, Option<String>) {
        let mut out = Vec::new();
        let mut buf = vec![0u8; CHUNK];
        while self.remaining > 0 {
            let want = buf.len().min(self.remaining as usize);
            match self.inner.read(&mut buf[..want]) {
                Ok(0) => return (out, Some("archive ended inside an entry (unexpected end of file)".to_string())),
                Ok(n) => {
                    self.remaining -= n as u64;
                    out.extend_from_slice(&buf[..n]);
                }
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                Err(e) => return (out, Some(io_text(&e))),
            }
        }
        (out, None)
    }
}

// ---------------------------------------------------------------------------
// reader
// ---------------------------------------------------------------------------

/// A listed tar entry: the shared snapshot plus tar-only payload.
struct TarEntry {
    snap: EntrySnapshot,
    kind: EntryKind,
    /// Hard-link target (relative to the extraction root), for
    /// `EntryKind::Hardlink`.
    hard_target: Option<CString>,
}

/// The tar backend of `pmc_zip_reader_*`. Mirrors the public surface of
/// [`crate::zip::ZipReader`]; see the module docs for the cost model.
pub struct TarReader {
    path: PathBuf,
    gzip: bool,
    entries: Vec<TarEntry>,
    listed: bool,
    /// Set when the listing pass hit an error part-way through; served
    /// once by `next()` so the C++ `parse()` loop can warn like it did
    /// for libarchive read errors, without failing the whole parse.
    list_error: Option<String>,
    list_error_served: bool,
    cursor: Option<usize>,
    snapshot: Option<EntrySnapshot>,
    session: Option<TarSession>,
    pub error: CString,
}

impl TarReader {
    /// `gzip` = the file starts with the gzip magic. The first header
    /// is read eagerly: an unreadable file or not-a-tar fails here, so
    /// `pmc_zip_reader_open` reports it.
    pub fn open(path: &Path, gzip: bool) -> Result<TarReader, String> {
        let mut probe = TarSession::open(path, gzip).map_err(|e| io_text(&e))?;
        match read_effective_header(&mut probe.inner) {
            Ok(_) => {}
            Err(e) => {
                return Err(format!("invalid or unsupported archive file: {}", io_text(&e)));
            }
        }
        Ok(TarReader {
            path: path.to_path_buf(),
            gzip,
            entries: Vec::new(),
            listed: false,
            list_error: None,
            list_error_served: false,
            cursor: None,
            snapshot: None,
            session: None,
            error: CString::new("").unwrap(),
        })
    }

    pub fn last_error(&self) -> &str {
        self.error.to_str().unwrap_or("")
    }

    pub fn snapshot(&self) -> Option<&EntrySnapshot> {
        self.snapshot.as_ref()
    }

    pub fn current_is_hardlink(&self) -> bool {
        match self.cursor {
            Some(i) => self.entries.get(i).map(|e| e.kind) == Some(EntryKind::Hardlink),
            None => false,
        }
    }

    pub(crate) fn set_error(&mut self, msg: String) {
        self.error = error_cstring(msg);
    }

    /// Fill `entries` with one full pass. `list_error` is set when the
    /// archive breaks part-way; the entries before the break survive.
    fn ensure_listed(&mut self) {
        if self.listed {
            return;
        }
        self.listed = true;
        let mut session = match TarSession::open(&self.path, self.gzip) {
            Ok(s) => s,
            Err(e) => {
                self.list_error = Some(io_text(&e));
                return;
            }
        };
        loop {
            let header = match read_effective_header(&mut session.inner) {
                Ok(Some(h)) => h,
                Ok(None) => break,
                Err(e) => {
                    self.list_error = Some(io_text(&e));
                    break;
                }
            };
            let name = String::from_utf8_lossy(&header.name_bytes).into_owned();
            let mode = type_bits(header.kind) | (header.mode & 0o777);
            let snap = EntrySnapshot {
                name: error_cstring(name.clone()),
                name_str: name,
                mode,
                size: header.size,
                mtime_sec: header.mtime_sec,
                mtime_nsec: header.mtime_nsec,
                link_target: header
                    .link_bytes
                    .as_ref()
                    .map(|b| error_cstring(String::from_utf8_lossy(b).into_owned())),
                is_dir: header.kind == EntryKind::Dir,
                is_symlink: header.kind == EntryKind::Symlink,
            };
            let hard_target = if header.kind == EntryKind::Hardlink {
                header.link_bytes.as_ref().map(|b| error_cstring(String::from_utf8_lossy(b).into_owned()))
            } else {
                None
            };
            self.entries.push(TarEntry { snap, kind: header.kind, hard_target });
            // skip the data so the next header read starts clean; on a
            // broken/short archive the entry stays listed (its header
            // was valid) and fails when its data is read, like the zip
            // backend does
            if let Err(e) = skip_entry_data(&mut session.inner, header.size) {
                self.list_error = Some(io_text(&e));
                break;
            }
        }
    }

    pub fn next(&mut self) -> Result<bool, ()> {
        self.ensure_listed();
        let next = self.cursor.map_or(0, |i| i + 1);
        if next < self.entries.len() {
            self.cursor = Some(next);
            self.snapshot = Some(self.entries[next].snap.clone());
            return Ok(true);
        }
        if let Some(err) = self.list_error.take() {
            if !self.list_error_served {
                self.list_error_served = true;
                self.set_error(err);
                return Err(());
            }
        }
        Ok(false)
    }

    pub fn seek(&mut self, name: &str) -> bool {
        self.ensure_listed();
        for (i, e) in self.entries.iter().enumerate() {
            if e.snap.name_str == name {
                self.cursor = Some(i);
                self.snapshot = Some(e.snap.clone());
                return true;
            }
        }
        false
    }

    /// The session positioned at the current entry's data, re-opened
    /// and rescanned when the cursor jumped around.
    fn positioned_session(&mut self) -> Result<&mut TarSession, String> {
        let idx = self.cursor.ok_or_else(|| "no current entry".to_string())?;
        if self.session.is_none() {
            self.session = Some(TarSession::open(&self.path, self.gzip).map_err(|e| io_text(&e))?);
        }
        let path = self.path.clone();
        let gzip = self.gzip;
        self.session
            .as_mut()
            .unwrap()
            .position(idx, &path, gzip)
            .map_err(|e| io_text(&e))?;
        Ok(self.session.as_mut().unwrap())
    }

    pub fn read_current_vec(&mut self) -> (Vec<u8>, Option<String>) {
        let result = match self.positioned_session() {
            Ok(s) => s.read_to_vec(),
            Err(e) => (Vec::new(), Some(e)),
        };
        if let Some(e) = &result.1 {
            self.set_error(e.clone());
        }
        result
    }

    pub fn stream_current_into(&mut self, w: &mut dyn Write) -> Result<(), String> {
        self.positioned_session()?.stream_into(w)
    }

    pub fn extract_current(&mut self, dest: &str, root: Option<&str>) -> Result<(), String> {
        let idx = match self.cursor {
            Some(i) => i,
            None => return Err("no current entry".to_string()),
        };
        let snapshot = self.entries[idx].snap.clone();
        let kind = self.entries[idx].kind;
        let hard_target = self.entries[idx]
            .hard_target
            .as_ref()
            .and_then(|t| t.to_str().ok())
            .map(|s| s.to_string());
        let result = crate::zip::extract_entry(&snapshot, kind, hard_target.as_deref(), dest, root, &mut |w| {
            self.positioned_session()?.stream_into(w)
        });
        if let Err(e) = &result {
            self.set_error(e.clone());
        }
        result
    }
}

fn type_bits(kind: EntryKind) -> u32 {
    match kind {
        EntryKind::File | EntryKind::Hardlink => S_IFREG,
        EntryKind::Dir => S_IFDIR,
        EntryKind::Symlink => S_IFLNK,
        // no S_IFREG: is_file() is false, so collectFiles(onlyFiles)
        // and the C++ File::isFile() keep special entries out, and a
        // direct extraction reports "unsupported" instead of writing
        // wrong data.
        EntryKind::Special | EntryKind::Unsupported => 0,
    }
}
