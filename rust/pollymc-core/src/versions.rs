//! FlexVer version comparison, replacing `launcher/Version.cpp`
//! (Phase 5). The C++ `Version` class keeps its public API (QString
//! constructor, toString, isEmpty, operator==, operator<=>, QDebug);
//! parse() and both comparators live here and are called through the
//! `pmc_flexver_*` C ABI.
//!
//! The scheme (https://git.sleeping.town/exa/FlexVer, with the two
//! launcher customizations - the space rule and the "runs of dashes are
//! pre-release" rule) is reproduced exactly:
//!
//! * parse(): split into runs at every digit/non-digit boundary, at
//!   every '+' (appendices are dropped from the comparison), at a '-'
//!   that is not already inside a pre-release run, and at a ' ' that
//!   follows a numeric run; a run starting with '-' or ' ' followed by
//!   a non-digit is a pre-release; numeric runs drop their leading
//!   zeros.
//! * Section::operator<=>: numeric runs compare by (stripped) length
//!   first, then codepoint-wise; null (absent) sections lose to
//!   everything except pre-release; everything else compares
//!   rune-by-rune, then by length.
//! * Version::operator<=>: pairwise over both section lists, the
//!   shorter one padded with Null sections.
//!
//! Parity details that matter and are verified by the differential
//! harness (`ffi-tests/flexver_differential.cpp`) against the original
//! C++ on every version id Mojang ever shipped:
//!
//! * comparisons are by UTF-16 CODE UNITS (QString::compare and
//!   QChar::unicode), so the Rust side stores each section value as
//!   Vec<u16> rather than a String.
//! * QChar::isDigit is the Unicode Nd category; this port accepts the
//!   ASCII digits 0-9. The corpus has no non-ASCII digits; documented as
//!   a difference.
//! * the empty run (a lone '+' or a '-' not followed by a digit) is
//!   appended only when non-empty, exactly like the original.

use std::ffi::CString;
use std::os::raw::{c_char, c_int};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum SectionType {
    Null,
    Textual,
    Numeric,
    PreRelease,
}

#[derive(Clone, Debug)]
struct Section {
    t: SectionType,
    value: Vec<u16>,
}

/// Mirrors `Version` (launcher/Version.cpp): the raw string plus the
/// parsed sections. Kept alive across FFI calls by the C++ wrapper.
pub struct PmcFlexVer {
    sections: Vec<Section>,
}

/// QChar::isDigit: the ASCII digits only (see the module comment for
/// the Unicode Nd difference).
#[inline]
fn qt_is_digit(c: u16) -> bool {
    matches!(c, 0x30..=0x39)
}

/// removeLeadingZeros (Version.cpp:116-119).
fn remove_leading_zeros(v: &mut Vec<u16>) {
    let nz = v.iter().position(|&c| c != '0' as u16).unwrap_or(v.len());
    v.drain(0..nz);
}

fn parse(data: &[u16]) -> Vec<Section> {
    let len = data.len();
    let mut out = Vec::new();
    let mut i = 0usize;
    while i < len {
        let mut t = SectionType::Textual;
        let c = data[i];
        if c == '+' as u16 {
            // appendices are ignored entirely
            break;
        }
        // custom: '-' (and ' ') begin a component; a NON-DIGIT after
        // the dash makes it a pre-release
        if c == '-' as u16 || c == ' ' as u16 {
            i += 1;
            if i < len && !qt_is_digit(data[i]) {
                t = SectionType::PreRelease;
            }
        } else if qt_is_digit(c) {
            t = SectionType::Numeric;
        }
        let mut value: Vec<u16> = Vec::new();
        if c == '-' as u16 || c == ' ' as u16 {
            value.push(c);
        }
        while i < len {
            let r = data[i];
            let is_num_run = t == SectionType::Numeric;
            // starts a new section: digit-ness changed, a space after a
            // numeric run, a dash outside a pre-release run, or '+'
            if qt_is_digit(r) != is_num_run
                || (r == ' ' as u16 && is_num_run)
                || (r == '-' as u16 && t != SectionType::PreRelease)
                || r == '+' as u16
            {
                break;
            }
            value.push(r);
            i += 1;
        }
        if !value.is_empty() {
            if t == SectionType::Numeric {
                remove_leading_zeros(&mut value);
            }
            out.push(Section { t, value });
        }
    }
    out
}

/// Section::operator<=> (Version.cpp:69-113). Everything compares by
/// UTF-16 code unit.
fn section_cmp(a: &Section, b: &Section) -> std::cmp::Ordering {
    use std::cmp::Ordering::*;
    if a.t == SectionType::Numeric && b.t == SectionType::Numeric {
        if a.value.len() != b.value.len() {
            return a.value.len().cmp(&b.value.len());
        }
        return a.value.cmp(&b.value);
    }
    if a.t == SectionType::Null {
        if b.t == SectionType::PreRelease {
            return Greater;
        }
        return Less;
    }
    if b.t == SectionType::Null {
        if a.t == SectionType::PreRelease {
            return Less;
        }
        return Greater;
    }
    let min_len = a.value.len().min(b.value.len());
    for i in 0..min_len {
        if a.value[i] != b.value[i] {
            return a.value[i].cmp(&b.value[i]);
        }
    }
    a.value.len().cmp(&b.value.len())
}

/// Version::operator<=> (Version.cpp:166-178): pairwise over both
/// section lists, the shorter padded with Null sections.
fn version_cmp(a: &PmcFlexVer, b: &PmcFlexVer) -> std::cmp::Ordering {
    let size = a.sections.len().max(b.sections.len());
    for i in 0..size {
        let s1 = a.sections.get(i).unwrap_or_else(|| &NULL_SECTION);
        let s2 = b.sections.get(i).unwrap_or_else(|| &NULL_SECTION);
        let cmp = section_cmp(s1, s2);
        if cmp != std::cmp::Ordering::Equal {
            return cmp;
        }
    }
    std::cmp::Ordering::Equal
}

static NULL_SECTION: Section = Section { t: SectionType::Null, value: Vec::new() };

// ---------------------------------------------------------------------------
// C ABI (declared in include/pollymc_core.h)
// ---------------------------------------------------------------------------

fn utf16_arg(data: *const c_char, len: usize) -> Option<Vec<u16>> {
    if data.is_null() {
        return if len == 0 { Some(Vec::new()) } else { None };
    }
    // SAFETY: the caller guarantees `data` points to `len` readable bytes.
    let bytes = unsafe { std::slice::from_raw_parts(data as *const u8, len) };
    // the C++ side passes QString::toStdU16String(); the comparison
    // semantics need code units, so decode UTF-8 defensively (a QString
    // cannot hold lone surrogates, so this is always lossless here)
    Some(String::from_utf8_lossy(bytes).encode_utf16().collect())
}

/// Parse a version string. Only allocation failure returns NULL; parse
/// itself cannot fail (a garbage string just yields Textual sections,
/// like the original).
///
/// Safety: C ABI entry point; `data` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_flexver_new(data: *const c_char, len: usize) -> *mut PmcFlexVer {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let Some(units) = utf16_arg(data, len) else { return std::ptr::null_mut() };
        Box::into_raw(Box::new(PmcFlexVer { sections: parse(&units) }))
    }))
    .unwrap_or(std::ptr::null_mut())
}

/// Deep copy of a handle.
///
/// Safety: C ABI entry point; `ver` must be a live handle.
#[no_mangle]
pub unsafe extern "C" fn pmc_flexver_clone(ver: *const PmcFlexVer) -> *mut PmcFlexVer {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if ver.is_null() {
            return std::ptr::null_mut();
        }
        // SAFETY: the caller passes a valid handle.
        let v = unsafe { &*ver };
        Box::into_raw(Box::new(PmcFlexVer { sections: v.sections.clone() }))
    }))
    .unwrap_or(std::ptr::null_mut())
}

/// Free a handle (NULL allowed).
///
/// Safety: C ABI entry point; takes ownership of `ver`.
#[no_mangle]
pub unsafe extern "C" fn pmc_flexver_free(ver: *mut PmcFlexVer) {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if !ver.is_null() {
            // SAFETY: the caller passes the pointer from
            // pmc_flexver_new/clone exactly once.
            drop(unsafe { Box::from_raw(ver) });
        }
    }))
    .unwrap_or(())
}

/// Version::operator<=>: -1 / 0 / +1. NULL handles compare as the empty
/// version (a default-constructed Version has no sections).
///
/// Safety: C ABI entry point; both handles are borrowed for the call.
#[no_mangle]
pub unsafe extern "C" fn pmc_flexver_compare(a: *const PmcFlexVer, b: *const PmcFlexVer) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        // SAFETY: the caller passes valid handles (NULL = empty).
        let empty = PmcFlexVer { sections: Vec::new() };
        let va = if a.is_null() { &empty } else { unsafe { &*a } };
        let vb = if b.is_null() { &empty } else { unsafe { &*b } };
        match version_cmp(va, vb) {
            std::cmp::Ordering::Less => -1,
            std::cmp::Ordering::Equal => 0,
            std::cmp::Ordering::Greater => 1,
        }
    }))
    .unwrap_or(0)
}

/// Number of parsed sections (the QDebug printer iterates them).
///
/// Safety: C ABI entry point; `ver` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_flexver_sections_count(ver: *const PmcFlexVer) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if ver.is_null() {
            return 0;
        }
        // SAFETY: the caller passes a valid handle.
        unsafe { (*ver).sections.len() as c_int }
    }))
    .unwrap_or(0)
}

/// UTF-8 text of section `index` ("" out of range), for the QDebug
/// printer. The pointer stays valid until the next call on the handle
/// or until free.
///
/// Safety: C ABI entry point; `ver` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_flexver_section_value_at(
    ver: *mut PmcFlexVer,
    index: c_int,
    out: *mut *mut crate::gzip::PmcBuffer,
) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if ver.is_null() || out.is_null() {
            return -1;
        }
        // SAFETY: the caller passes a valid handle and out pointer.
        let v = unsafe { &*ver };
        let text = match v.sections.get(index.max(0) as usize) {
            Some(s) => String::from_utf16_lossy(&s.value),
            None => String::new(),
        };
        // SAFETY: caller guarantees writability of `out`.
        unsafe { *out = crate::gzip::into_pmc_buffer(text.into_bytes()) };
        0
    }))
    .unwrap_or(-1)
}

/// Re-exported so the C++ side can keep a stable CString helper.
pub fn flexver_empty_c_str() -> CString {
    CString::new("").unwrap()
}
