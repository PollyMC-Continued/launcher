//! Integration tests for the mod metadata readers
//! (`rust/pollymc-core/src/modmeta.rs`, Phase 4). Parser-parity against
//! the ORIGINAL C++ (Qt 6 JSON + toml++ + INIFile + QDCSS) is covered
//! by the C++ differential harness `ffi-tests/modmeta_differential.cpp`
//! on the real-file corpus; these Rust tests pin the parser behavior on
//! hand-built inputs and the hostile-input rules (no panics across the
//! FFI, no allocation sized from input, bounded work, defined behavior
//! on invalid UTF-8).

use pollymc_core::modmeta::{
    pmc_modmeta_all_toml_mod_ids, pmc_modmeta_breaks_count, pmc_modmeta_break_at,
    pmc_modmeta_dependencies_count, pmc_modmeta_dependency_at, pmc_modmeta_dependency_range_at,
    pmc_modmeta_dependency_range_id_at, pmc_modmeta_dependency_ranges_count,
    pmc_modmeta_description, pmc_modmeta_free, pmc_modmeta_homeurl, pmc_modmeta_icon_file,
    pmc_modmeta_license_description_at, pmc_modmeta_license_id_at, pmc_modmeta_license_is_raw,
    pmc_modmeta_license_name_at, pmc_modmeta_license_raw_at, pmc_modmeta_license_url_at,
    pmc_modmeta_licenses_count, pmc_modmeta_mod_id, pmc_modmeta_name, pmc_modmeta_nested_mod_info,
    pmc_modmeta_parse_fabric, pmc_modmeta_parse_forge_ini, pmc_modmeta_parse_litemod, pmc_modmeta_parse_mcmod_info,
    pmc_modmeta_parse_mcmod_toml, pmc_modmeta_parse_nilmod, pmc_modmeta_parse_quilt,
    pmc_modmeta_quilt_error, pmc_modmeta_reported_version, pmc_modmeta_status, pmc_modmeta_version,
    PmcModMeta,
};

struct Meta(*mut PmcModMeta);
impl Drop for Meta {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { pmc_modmeta_free(self.0) };
        }
    }
}

type ParseFn = unsafe extern "C" fn(*const std::os::raw::c_char, usize) -> *mut PmcModMeta;

fn parse(f: ParseFn, bytes: &[u8]) -> Meta {
    let m = unsafe { f(bytes.as_ptr() as *const _, bytes.len()) };
    assert!(!m.is_null(), "allocation failure");
    Meta(m)
}

fn parse_nilmod(bytes: &[u8], fname: &str) -> Meta {
    let m = unsafe {
        pollymc_core::modmeta::pmc_modmeta_parse_nilmod(
            bytes.as_ptr() as *const _,
            bytes.len(),
            fname.as_ptr() as *const _,
            fname.len(),
        )
    };
    assert!(!m.is_null(), "allocation failure");
    Meta(m)
}

macro_rules! str_field {
    ($meta:expr, $getter:ident) => {
        unsafe { std::ffi::CStr::from_ptr($getter($meta.0)) }.to_string_lossy().into_owned()
    };
}

#[test]
fn fabric_happy_path_and_sorted_icon_keys() {
    let m = parse(
        pmc_modmeta_parse_fabric,
        br#"{
        "schemaVersion": 1,
        "id": "examplemod",
        "version": "1.0.0",
        "name": "Example Mod",
        "description": "desc",
        "authors": [{"name": "Alice"}, "Bob", 42],
        "contact": {"homepage": "https://example.com", "issues": "https://issues"},
        "license": "MIT",
        "icon": {"16x16": "icon16.png", "128x128": "icon128.png"},
        "depends": {"minecraft": "1.20", "examplelib": ">=1.0 <2.0", "other": [">=1.0"]},
        "breaks": {"badmod": "*", "alsobad": ">=1.0", "minecraft": "*"}
    }"#,
    );
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "examplemod");
    assert_eq!(str_field!(m, pmc_modmeta_version), "1.0.0");
    assert_eq!(str_field!(m, pmc_modmeta_name), "Example Mod");
    assert_eq!(str_field!(m, pmc_modmeta_homeurl), "https://example.com");
    // the largest NxN icon wins
    assert_eq!(str_field!(m, pmc_modmeta_icon_file), "icon128.png");
    // authors: object -> name, string -> as-is, number -> "" (QJsonValue::toString)
    unsafe {
        assert_eq!(pmc_modmeta_authors_count_stub(m.0), 3);
    }
    // depends: fabricloader/minecraft/java/fabric-* filtered, ranges kept for strings only
    unsafe {
        assert_eq!(pmc_modmeta_dependencies_count(m.0), 2);
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_at(m.0, 0)).to_string_lossy(), "examplelib");
        assert_eq!(pmc_modmeta_dependency_ranges_count(m.0), 1);
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_range_id_at(m.0, 0)).to_string_lossy(), "examplelib");
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_range_at(m.0, 0)).to_string_lossy(), ">=1.0 <2.0");
        // breaks: only "any version" predicates, minecraft filtered
        assert_eq!(pmc_modmeta_breaks_count(m.0), 1);
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_break_at(m.0, 0)).to_string_lossy(), "badmod");
    }
    assert_eq!(unsafe { pmc_modmeta_licenses_count(m.0) }, 1);
    assert_eq!(unsafe { pmc_modmeta_license_is_raw(m.0, 0) }, 1);
    assert_eq!(str_field!(m, pmc_modmeta_version), "1.0.0");
}

// authors_count via the count getter (helper alias for readability)
unsafe fn pmc_modmeta_authors_count_stub(m: *mut PmcModMeta) -> i32 {
    pollymc_core::modmeta::pmc_modmeta_authors_count(m)
}

#[test]
fn fabric_non_square_icon_takes_first_sorted_key() {
    // {"64x32"} only: the reconstructed "64x64" key does not exist, so
    // the value is "" - upstream behavior (bug-compatible)
    let m = parse(pmc_modmeta_parse_fabric, br#"{"schemaVersion":1,"id":"m","icon":{"64x32":"a.png","8x8":"b.png"}}"#);
    // largest parses as 64, but the lookup key becomes "64x64" which is
    // not in the map -> "" (upstream is bug-compatible with exactly this)
    assert_eq!(str_field!(m, pmc_modmeta_icon_file), "");
    // largest==0 (no NxM keys parse): take the first (sorted)
    let m = parse(pmc_modmeta_parse_fabric, br#"{"schemaVersion":1,"id":"m","icon":{"zeta":"z.png","alpha":"a.png"}}"#);
    assert_eq!(str_field!(m, pmc_modmeta_icon_file), "a.png");
}

#[test]
fn fabric_schema_version_must_be_a_number() {
    // schemaVersion as a STRING is not >= 1 (QJsonValue::toInt only
    // accepts numbers) - the whole schema block is skipped
    let m = parse(pmc_modmeta_parse_fabric, br#"{"schemaVersion":"1","id":"m"}"#);
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "m");
    assert_eq!(str_field!(m, pmc_modmeta_name), "m"); // name defaults to mod_id
    assert_eq!(unsafe { pmc_modmeta_authors_count_stub(m.0) }, 0);
}

#[test]
fn fabric_array_input_is_an_empty_object() {
    // QJsonDocument::object() on an array: empty object; fields stay default
    let m = parse(pmc_modmeta_parse_fabric, br#"[1, 2, 3]"#);
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "");
}

#[test]
fn fabric_qt_json_leniencies_parse() {
    // BOM + raw newline inside a string: both accepted by Qt (probe),
    // so the preprocess layer must make them parse, with the newline
    // preserved in the value
    let mut bytes = b"\xEF\xBB\xBF{\"schemaVersion\":1,\"id\":\"m\",\"description\":\"a\nb\"}".to_vec();
    let m = parse(pmc_modmeta_parse_fabric, &bytes);
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "m");
    assert_eq!(str_field!(m, pmc_modmeta_description), "a\nb");
    // invalid UTF-8 -> Qt's JSON parser REJECTS the document (verified
    // against the real Qt on the corpus: every field ends up empty),
    // so the Rust port rejects it too instead of lossy-repairing
    bytes = b"{\"schemaVersion\":1,\"id\":\"m\xff\"}".to_vec();
    let m = parse(pmc_modmeta_parse_fabric, &bytes);
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "");
    // trailing garbage / comments / trailing commas are rejected by Qt
    // (probe) and must remain rejected
    assert!(std::panic::catch_unwind(|| {
        let m = parse(pmc_modmeta_parse_fabric, b"{\"id\":1} extra");
        assert_eq!(str_field!(m, pmc_modmeta_mod_id), "");
    })
    .is_ok());
}

#[test]
fn mcmod_info_old_array_format_and_name_filter() {
    let m = parse(
        pmc_modmeta_parse_mcmod_info,
        br#"[{"modid":"mod_example","name":"Example Mod","version":"1","url":"example.com",
            "authorList":["A","B"],"logoFile":"logo.png",
            "requiredMods":["mod_MinecraftForge","mod_dep:1.2","thing@dist","mod_other"]}]"#,
    );
    // "Example Mod" is deliberately ignored upstream
    assert_eq!(str_field!(m, pmc_modmeta_name), "");
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "example"); // mod_ stripped
    assert_eq!(str_field!(m, pmc_modmeta_homeurl), "http://example.com");
    assert_eq!(unsafe { pmc_modmeta_authors_count_stub(m.0) }, 2);
    assert_eq!(str_field!(m, pmc_modmeta_icon_file), "logo.png");
    // requiredMods: Forge/mod_MinecraftForge skipped, ":" part kept,
    // "@" stripped, "mod_" stripped
    unsafe {
        assert_eq!(pmc_modmeta_dependencies_count(m.0), 3);
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_at(m.0, 0)).to_string_lossy(), "1.2");
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_at(m.0, 1)).to_string_lossy(), "thing");
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_at(m.0, 2)).to_string_lossy(), "other");
    }
}

#[test]
fn mcmod_info_modlist_version_warning_channel() {
    // modListVersion as string "2" (the "some mods set the number with
    // quotes" case) parses to 2 -> no warning
    let m = parse(pmc_modmeta_parse_mcmod_info, br#"{"modListVersion":"2","modList":[]}"#);
    assert_eq!(unsafe { pmc_modmeta_status(m.0) }, 0);
    // missing key -> version 0 -> the warning fires with 0
    let m = parse(pmc_modmeta_parse_mcmod_info, br#"{"modlist":[{"modid":"x"}]}"#);
    assert_eq!(unsafe { pmc_modmeta_status(m.0) }, 4);
    assert_eq!(unsafe { pmc_modmeta_reported_version(m.0) }, 0);
}

#[test]
fn mods_toml_happy_path_and_dep_flavors() {
    let m = parse(
        pmc_modmeta_parse_mcmod_toml,
        br#"
modLoader = "javafml"
loaderVersion = "[40,)"
license = "All Rights Reserved"

[[mods]]
modId = "coolmod"
version = "2.1"
displayName = "Cool Mod"
description = "words"
authors = "Someone"

[[dependencies.coolmod]]
modId = "forge"
mandatory = true
versionRange = "[40,)"

[[dependencies.coolmod]]
modId = "neolib"
type = "required"
versionRange = "[1.3.8,1.4)"

[[dependencies.coolmod]]
modId = "broken"
type = "incompatible"
versionRange = "[1,)"
"#,
    );
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "coolmod");
    assert_eq!(str_field!(m, pmc_modmeta_version), "2.1");
    assert_eq!(unsafe { pmc_modmeta_authors_count_stub(m.0) }, 1);
    assert_eq!(unsafe { pmc_modmeta_licenses_count(m.0) }, 1);
    assert_eq!(unsafe { pmc_modmeta_license_is_raw(m.0, 0) }, 1);
    unsafe {
        // forge ignored; neolib kept with range; broken -> breaks
        assert_eq!(pmc_modmeta_dependencies_count(m.0), 1);
        assert_eq!(pmc_modmeta_dependency_ranges_count(m.0), 1);
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_range_at(m.0, 0)).to_string_lossy(), "[1.3.8,1.4)");
        assert_eq!(pmc_modmeta_breaks_count(m.0), 1);
    }
}

#[test]
fn mods_toml_dependencies_array_and_first_key_fallback() {
    // dependencies as a top-level ARRAY (not per-mod table)
    let m = parse(
        pmc_modmeta_parse_mcmod_toml,
        br#"
[[mods]]
modId = "a"
version = "1"

[[dependencies]]
modId = "lib"
mandatory = true
"#,
    );
    assert_eq!(unsafe { pmc_modmeta_dependencies_count(m.0) }, 1);

    // dependencies table WITHOUT our mod id: the first key is used -
    // toml++'s table is a std::map, so "first" is the ALPHABETICALLY
    // first key, not the first in the file (xaeros-minimap corpus
    // case: akey < zkey)
    let m = parse(
        pmc_modmeta_parse_mcmod_toml,
        br#"
[[mods]]
modId = "a"

[dependencies]
zkey = [{ modId = "zlib", mandatory = true }]
akey = [{ modId = "alib", mandatory = true }]
"#,
    );
    unsafe {
        assert_eq!(pmc_modmeta_dependencies_count(m.0), 1);
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_at(m.0, 0)).to_string_lossy(), "alib");
    }
}

#[test]
fn mods_toml_status_channel() {
    let m = parse(pmc_modmeta_parse_mcmod_toml, b"not = 'a toml file'");
    assert_eq!(unsafe { pmc_modmeta_status(m.0) }, 1); // no [[mods]]
    let m = parse(pmc_modmeta_parse_mcmod_toml, b"[mods]\nlength = 3\n");
    assert_eq!(unsafe { pmc_modmeta_status(m.0) }, 1); // mods not an array
    let m = parse(pmc_modmeta_parse_mcmod_toml, b"mods = [3]\n");
    assert_eq!(unsafe { pmc_modmeta_status(m.0) }, 3); // [[0]] not a table
}

#[test]
fn quilt_partial_state_survives_require_failures() {
    // id/version parse, then metadata.contact.homepage is NOT a string
    // -> requireString throws; name/authors collected so far survive
    let m = parse(
        pmc_modmeta_parse_quilt,
        br#"{
        "schema_version": 1,
        "quilt_loader": {
            "id": "qm",
            "version": "0.3",
            "metadata": {
                "name": "Quilt Mod",
                "contributors": {"alice": "owner", "bob": "dev"},
                "contact": {"homepage": 42}
            }
        }
    }"#,
    );
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "qm");
    assert_eq!(str_field!(m, pmc_modmeta_name), "Quilt Mod");
    unsafe {
        assert_eq!(pmc_modmeta_authors_count_stub(m.0), 2); // sorted keys: alice, bob
        // the failure is reported with the old requireString wording
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_quilt_error(m.0)).to_string_lossy(), "Value is not a string");
    }
}

#[test]
fn quilt_breaks_and_optional_deps() {
    let m = parse(
        pmc_modmeta_parse_quilt,
        br#"{
        "schema_version": 1,
        "quilt_loader": {
            "id": "qm",
            "version": "1",
            "breaks": ["plain", {"id": "with-versions", "versions": "*"}, {"id": "restricted", "versions": ">=2"}, {"id": "minecraft", "versions": "*"}],
            "depends": ["minecraft", "quilt_base", {"id": "optional-lib", "optional": true}, {"id": "real-lib"}, 42]
        }
    }"#,
    );
    unsafe {
        // plain + with-versions (any) kept; restricted (>=2) dropped; minecraft dropped
        assert_eq!(pmc_modmeta_breaks_count(m.0), 2);
        // minecraft filtered, quilt_ prefix filtered, optional skipped,
        // numbers skipped
        assert_eq!(pmc_modmeta_dependencies_count(m.0), 1);
        assert_eq!(std::ffi::CStr::from_ptr(pmc_modmeta_dependency_at(m.0, 0)).to_string_lossy(), "real-lib");
    }
}

#[test]
fn forge_ini_old_format() {
    let m = parse(
        pmc_modmeta_parse_forge_ini,
        b"forge.major.number=14\nforge.minor.number=23\nforge.revision.number=5\nforge.build.number=41\n",
    );
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "Forge");
    assert_eq!(str_field!(m, pmc_modmeta_version), "14.23.5.41");
    // defaults when keys are missing
    let m = parse(pmc_modmeta_parse_forge_ini, b"forge.major.number=1\n");
    assert_eq!(str_field!(m, pmc_modmeta_version), "1.0.0.0");
}

#[test]
fn litemod_json() {
    let m = parse(
        pmc_modmeta_parse_litemod,
        br#"{"name":"name","version":"1.0","mcversion":"1.7.10","author":"me","revision":2}"#,
    );
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "name");
    assert_eq!(str_field!(m, pmc_modmeta_version), "1.0");
    // version wins over revision; revision as a NUMBER reads as ""
    // (QJsonValue::toString only accepts strings - upstream behavior)
    let m = parse(pmc_modmeta_parse_litemod, br#"{"name":"n","revision":7}"#);
    assert_eq!(str_field!(m, pmc_modmeta_version), "");
    let m = parse(pmc_modmeta_parse_litemod, br#"{"name":"n","revision":"7"}"#);
    assert_eq!(str_field!(m, pmc_modmeta_version), "7");
}

#[test]
fn nilmod_css_last_value_wins() {
    let m = parse_nilmod(b"@nilmod {\n  id: something;\n  name: First;\n  name: Second;\n  version: 0.1;\n}\n", "test.nilmod.css");
    assert_eq!(str_field!(m, pmc_modmeta_name), "Second");
    assert_eq!(str_field!(m, pmc_modmeta_version), "0.1");
    assert_eq!(str_field!(m, pmc_modmeta_mod_id), "test");
    // version missing -> "?" default; quoted values also work
    let m = parse_nilmod(b"@nilmod { name: \"Quoted Name\"; authors: 'someone' }\n", "x.nilmod.css");
    assert_eq!(str_field!(m, pmc_modmeta_name), "Quoted Name");
    assert_eq!(unsafe { pmc_modmeta_authors_count_stub(m.0) }, 1);
    assert_eq!(str_field!(m, pmc_modmeta_version), "?");
}

#[test]
fn all_toml_ids_and_nested_info() {
    use pollymc_core::gzip::{pmc_buffer_free, PmcBuffer};
    let toml = b"[[mods]]\nmodId = \"first\"\nversion = \"1\"\n[[mods]]\nmodId = \"second\"\n";
    let mut buf: *mut PmcBuffer = std::ptr::null_mut();
    assert_eq!(unsafe { pmc_modmeta_all_toml_mod_ids(toml.as_ptr() as *const _, toml.len(), &mut buf) }, 0);
    let joined = unsafe {
        let s = std::slice::from_raw_parts((*buf).data, (*buf).len).to_vec();
        pmc_buffer_free(buf);
        s
    };
    assert_eq!(joined, b"first\0second");

    let mut id: *mut PmcBuffer = std::ptr::null_mut();
    let mut ver: *mut PmcBuffer = std::ptr::null_mut();
    assert_eq!(
        unsafe { pmc_modmeta_nested_mod_info(toml.as_ptr() as *const _, toml.len(), b"mods.toml\0".as_ptr() as _, 8, &mut id, &mut ver) },
        1
    );
    let (id_s, ver_s) = unsafe {
        let a = std::slice::from_raw_parts((*id).data, (*id).len).to_vec();
        let b = std::slice::from_raw_parts((*ver).data, (*ver).len).to_vec();
        pmc_buffer_free(id);
        pmc_buffer_free(ver);
        (a, b)
    };
    assert_eq!(id_s, b"first");
    assert_eq!(ver_s, b"1");
}

// ---------------------------------------------------------------------------
// hostile input
// ---------------------------------------------------------------------------

#[test]
fn no_panic_or_huge_allocation_on_hostile_input() {
    // run the whole battery; the ulimit-v verification run catches any
    // oversized allocation loudly
    let depth_bomb_json = format!("{}1{}", "[".repeat(200_000), "]".repeat(200_000));
    let huge_string = format!("{{\"id\":\"{}\"}}", "a".repeat(4_000_000));
    let cases: Vec<Vec<u8>> = vec![
        depth_bomb_json.into_bytes(),
        huge_string.into_bytes(),
        b"{\"id\":"[..].to_vec(),
        vec![b'{'],
        (0..=255u8).collect(),
        b"\\u0000"[..].to_vec(),
        b"{\"schemaVersion\":9999999999999999999999,\"id\":\"x\"}"[..].to_vec(),
        // toml bombs
        format!("[[mods]]\nmodId = \"{}\"\n", "a".repeat(4_000_000)).into_bytes(),
        b"["[..].to_vec(),
        b"mods = [{}]"[..].to_vec(),
        // nilmod css bombs: unterminated braces / quotes
        b"@nilmod { name: \"unterminated"[..].to_vec(),
        b"@nilmod { name: '"[..].to_vec(),
        format!("@nilmod {{ name: {}; }}", "{".repeat(100_000)).into_bytes(),
        // INI bombs
        format!("{}=x\n", "k".repeat(4_000_000)).into_bytes(),
        b"=;=\n"[..].to_vec(),
    ];
    let parsers: [ParseFn; 6] = [
        pmc_modmeta_parse_fabric,
        pmc_modmeta_parse_mcmod_info,
        pmc_modmeta_parse_mcmod_toml,
        pmc_modmeta_parse_quilt,
        pmc_modmeta_parse_forge_ini,
        pmc_modmeta_parse_litemod,
    ];
    for p in parsers {
        for case in &cases {
            let result = std::panic::catch_unwind(|| {
                let m = unsafe { p(case.as_ptr() as *const _, case.len()) };
                if !m.is_null() {
                    unsafe { pmc_modmeta_free(m) };
                }
            });
            assert!(result.is_ok(), "parser panicked on a {} byte case", case.len());
        }
    }
    // nilmod with its extra fname argument
    for case in &cases {
        let result = std::panic::catch_unwind(|| {
            let m = unsafe {
                pollymc_core::modmeta::pmc_modmeta_parse_nilmod(
                    case.as_ptr() as *const _,
                    case.len(),
                    b"x.nilmod.css".as_ptr() as *const _,
                    13,
                )
            };
            if !m.is_null() {
                unsafe { pmc_modmeta_free(m) };
            }
        });
        assert!(result.is_ok());
    }
}

#[test]
fn truncation_at_every_offset_of_a_real_shaped_file() {
    // a representative fabric.mod.json; every truncation must parse
    // without panicking (fields just end up default/partial)
    let full = br#"{"schemaVersion":1,"id":"mod","version":"1.0","name":"Mod","authors":["a"],"contact":{"homepage":"https://x"},"license":["MIT"],"icon":{"32x32":"i.png"},"depends":{"lib":">=1"},"breaks":{"bad":"*"}}"#;
    for cut in 0..full.len() {
        let result = std::panic::catch_unwind(|| {
            let m = unsafe { pmc_modmeta_parse_fabric(full[..cut].as_ptr() as *const _, cut) };
            if !m.is_null() {
                unsafe { pmc_modmeta_free(m) };
            }
        });
        assert!(result.is_ok(), "truncation at {cut} panicked");
    }
    // single-byte flips on a mods.toml (bounded corpus of positions)
    let toml = b"[[mods]]\nmodId = \"a\"\nversion = \"1\"\n[dependencies.a]\nmodId = \"b\"\nmandatory = true\n";
    for i in 0..toml.len() {
        let mut flipped = toml.to_vec();
        flipped[i] ^= 0x40;
        let result = std::panic::catch_unwind(|| {
            let m = unsafe { pmc_modmeta_parse_mcmod_toml(flipped.as_ptr() as *const _, flipped.len()) };
            if !m.is_null() {
                unsafe { pmc_modmeta_free(m) };
            }
        });
        assert!(result.is_ok(), "flip at {i} panicked");
    }
}

#[test]
fn null_safety() {
    // NULL data + len 0 means the empty string and must still parse
    let m = unsafe { pmc_modmeta_parse_fabric(std::ptr::null(), 0) };
    assert!(!m.is_null());
    unsafe { pmc_modmeta_free(m) };
    unsafe { pmc_modmeta_free(std::ptr::null_mut()) };
    // NULL handles on getters
    unsafe {
        assert_eq!(pmc_modmeta_status(std::ptr::null()), 0);
        assert_eq!(pmc_modmeta_dependencies_count(std::ptr::null()), -1);
        assert_eq!(pmc_modmeta_licenses_count(std::ptr::null()), -1);
        assert_eq!(pmc_modmeta_license_is_raw(std::ptr::null(), 0), -1);
    }
    assert_eq!(unsafe { pmc_modmeta_all_toml_mod_ids(std::ptr::null(), 5, &mut std::ptr::null_mut()) }, -1);
}
