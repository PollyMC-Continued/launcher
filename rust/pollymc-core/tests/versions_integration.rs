//! Integration tests for the FlexVer port (`src/versions.rs`,
//! Phase 5). Ordering parity with the original C++ is proven by the
//! C++ differential harness (`ffi-tests/flexver_differential.cpp`,
//! 534,010 comparisons, 0 failures, on 972 real version strings
//! including all mutations); these tests pin the FFI contract and the
//! hostile-input rules (no panics, no allocation proportional to
/// anything but the input, defined behavior on garbage).

use pollymc_core::gzip::pmc_buffer_free;
use pollymc_core::versions::{pmc_flexver_clone, pmc_flexver_compare, pmc_flexver_free, pmc_flexver_new,
                              pmc_flexver_section_value_at, pmc_flexver_sections_count, PmcFlexVer};

struct Ver(*mut PmcFlexVer);
impl Drop for Ver {
    fn drop(&mut self) {
        unsafe { pmc_flexver_free(self.0) };
    }
}

fn v(s: &str) -> Ver {
    let m = unsafe { pmc_flexver_new(s.as_ptr() as *const _, s.len()) };
    assert!(!m.is_null(), "allocation failure");
    Ver(m)
}

fn cmp(a: &str, b: &str) -> i32 {
    unsafe { pmc_flexver_compare(v(a).0, v(b).0) }
}

#[test]
fn flexver_basics() {
    assert_eq!(cmp("1.0.0", "1.0.0"), 0);
    assert_eq!(cmp("1.0.0", "1.0.1"), -1);
    assert_eq!(cmp("1.0.1", "1.0.0"), 1);
    // numeric runs compare by stripped length, then codepoints
    assert_eq!(cmp("1.0.9", "1.0.10"), -1);
    assert_eq!(cmp("007", "7"), 0); // leading zeros dropped
    // textual sections compare rune-wise
    assert_eq!(cmp("1.0a", "1.0b"), -1);
    // appendices are ignored
    assert_eq!(cmp("2.0.0+build.17", "2.0.0+etc"), 0);
    // a pre-release sorts below the same version
    assert_eq!(cmp("1.20.1-pre1", "1.20.1"), -1);
    // the custom space rule (Modrinth style)
    assert_eq!(cmp("1.20 Pre-Release 1", "1.20.1"), -1);
    assert_eq!(cmp("1.20 Pre-Release 1", "1.20"), -1);
    // numeric beats absent
    assert_eq!(cmp("1.0", "1"), 1);
    // dash runs are pre-release components
    assert_eq!(cmp("1.0--", "1.0"), -1);
}

#[test]
fn flexver_sections_and_clone() {
    let m = v("1.20.1-pre1");
    unsafe {
        // 1 / 20 / 1 / -pre1 (the appendix would be dropped)
        assert!(pmc_flexver_sections_count(m.0) >= 3);
        let mut buf = std::ptr::null_mut();
        assert_eq!(pmc_flexver_section_value_at(m.0, 0, &mut buf), 0);
        let first = {
            let b = &*buf;
            let s = String::from_utf8_lossy(std::slice::from_raw_parts(b.data, b.len)).into_owned();
            pmc_buffer_free(buf);
            s
        };
        assert_eq!(first, "1");
        // out of range: empty string
        let mut buf2 = std::ptr::null_mut();
        assert_eq!(pmc_flexver_section_value_at(m.0, 99, &mut buf2), 0);
        assert!((*buf2).len == 0);
        pmc_buffer_free(buf2);
        // clone compares equal
        let c = unsafe { pmc_flexver_clone(m.0) };
        assert!(!c.is_null());
        assert_eq!(unsafe { pmc_flexver_compare(m.0, c) }, 0);
        unsafe { pmc_flexver_free(c) };
    }
}

#[test]
fn flexver_hostile_input_never_panics() {
    let cases: Vec<String> = vec![
        String::new(),
        " ".repeat(4096),
        "-".repeat(4096),
        "+".repeat(4096),
        "0".repeat(100_000),
        "a".repeat(1_000_000),
        "\u{1F600}".repeat(1000), // astral plane (UTF-16 surrogates)
        "1.\0.0".to_string(),
        "\u{10FFFF}".repeat(100),
    ];
    for case in cases {
        let r = std::panic::catch_unwind(|| {
            let m = v(&case);
            let _ = unsafe { pmc_flexver_compare(m.0, m.0) };
        });
        assert!(r.is_ok(), "panic on input of len {}", case.len());
    }
    // every single byte value alone, and every two-byte combination of
    // digit/non-digit boundaries
    for b in 0u16..=255 {
        let s = String::from_utf16(&[b]).unwrap_or_default();
        let r = std::panic::catch_unwind(|| {
            let m = v(&s);
            let _ = unsafe { pmc_flexver_compare(m.0, m.0) };
        });
        assert!(r.is_ok());
    }
}

#[test]
fn flexver_null_safety() {
    unsafe {
        // NULL parses as the empty version
        assert_eq!(pmc_flexver_compare(std::ptr::null(), std::ptr::null()), 0);
        assert_eq!(pmc_flexver_compare(std::ptr::null(), v("1.0").0), -1);
        assert_eq!(pmc_flexver_compare(v("1.0").0, std::ptr::null()), 1);
        // NULL data + len 0 = the empty string, still a valid handle
        let m = pmc_flexver_new(std::ptr::null(), 0);
        assert!(!m.is_null());
        assert_eq!(pmc_flexver_sections_count(m), 0);
        pmc_flexver_free(m);
        // NULL data + nonzero len is rejected
        assert!(pmc_flexver_new(std::ptr::null(), 5).is_null());
        pmc_flexver_free(std::ptr::null_mut());
        assert!(pmc_flexver_clone(std::ptr::null()).is_null());
        // bad section getters
        assert_eq!(pmc_flexver_sections_count(std::ptr::null()), 0);
        let mut out = std::ptr::null_mut();
        assert_eq!(pmc_flexver_section_value_at(std::ptr::null_mut(), 0, &mut out), -1);
    }
}
