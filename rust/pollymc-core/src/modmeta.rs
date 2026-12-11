//! Mod metadata readers, replacing the `ModUtils` namespace of
//! `launcher/minecraft/mod/tasks/LocalModParseTask.cpp` (Phase 4).
//!
//! Ports: ReadMCModInfo (mcmod.info), ReadMCModTOML (mods.toml /
//! neoforge.mods.toml), ReadFabricModInfo (fabric.mod.json),
//! ReadQuiltModInfo (quilt.mod.json), ReadForgeInfo
//! (forgeversion.properties via INIFile's old-format parser),
//! ReadLiteModInfo (litemod.json), ReadNilModInfo (nilmod.css via a
//! QDCSS port), ReadAllTOMLModIds and ReadNestedModInfo, plus the
//! `matchesAnyVersion`/`jsonMatchesAnyVersion` helpers.
//!
//! The C++ side keeps its signatures: thin wrappers in
//! LocalModParseTask.cpp call the `pmc_modmeta_*` C ABI and fill
//! `ModDetails`. `ModLicense` construction stays in C++ (its QUrl
//! rules are Qt-specific): each license entry comes back as either a
//! raw string (the C++ single-argument constructor re-parses it) or
//! four fields.
//!
//! Parser-parity decisions (all verified against the real Qt 6.8 /
//! toml++ 3.4 by `ffi-tests/modmeta_differential.cpp` and the
//! `qt_json_probe`):
//!
//! * JSON objects iterate in SORTED key order in Qt 6 (the probe prints
//!   `alpha bravo echo mike zeta` for a file that declares them
//!   differently), and serde_json's default BTreeMap sorts the same
//!   way, so `icon` "take the first" and `contributors` key order
//!   match without extra machinery.
//! * QJsonValue::toString(default) returns the default for EVERY
//!   non-string (number, bool, null, array, object); QJsonValue::toInt
//!   accepts only JSON numbers. Both are replicated by the `qt_`
//!   helpers on serde_json::Value.
//! * QJsonDocument accepts a UTF-8 BOM, invalid UTF-8 (replaced with
//!   U+FFFD) and RAW control characters inside strings; serde_json
//!   rejects all three, so `qt_json_preprocess` repairs the bytes
//!   before parsing (escaping control characters as \u00XX and
//!   lossy-converting invalid UTF-8). Trailing garbage, trailing
//!   commas and comments are rejected by BOTH parsers (probe-verified).
//! * TOML: toml++ iterates tables in file order, so the toml crate is
//!   used with `preserve_order`; `as_string()` is exact-type in both.
//! * The old `ReadMCModTOML` qWarnings ("Corrupted mods.toml? ...") are
//!   reproduced by the C++ wrapper from the status the Rust side
//!   reports, so the log texts stay identical.

use std::ffi::CString;
use std::os::raw::{c_char, c_int};

use serde_json::Value as J;

// ---------------------------------------------------------------------------
// Qt-semantics JSON layer
// ---------------------------------------------------------------------------

/// Repair the bytes the way QJsonDocument tolerates them: strip a UTF-8
/// BOM, turn invalid UTF-8 into U+FFFD (QString::fromUtf8 semantics,
/// which Qt's JSON parser uses) and escape raw control characters
/// inside string literals as \u00XX so serde_json accepts them with the
/// same resulting value Qt produces.
fn qt_json_preprocess(bytes: &[u8]) -> Option<Vec<u8>> {
    // caller validated UTF-8; a BOM is tolerated (probe) and stripped
    let s = std::str::from_utf8(bytes).ok()?;
    let s = s.strip_prefix('\u{feff}').unwrap_or(s);
    let mut out = Vec::with_capacity(s.len());
    let mut in_string = false;
    let mut chars = s.chars().peekable();
    while let Some(ch) = chars.next() {
        if in_string && (ch as u32) < 0x20 {
            // raw control character inside a string: Qt stores it as-is
            out.extend_from_slice(format!("\\u{:04x}", ch as u32).as_bytes());
            continue;
        }
        if !in_string && ch == '"' {
            in_string = true;
        } else if in_string && ch == '"' {
            in_string = false;
        } else if in_string && ch == '\\' {
            match chars.peek().copied() {
                Some(next) if matches!(next, '"' | '\\' | '/' | 'b' | 'f' | 'n' | 'r' | 't' | 'u') => {
                    // a valid (or \u) escape: keep both characters; a
                    // broken \uXXXX still errors in serde_json, exactly
                    // like Qt's "invalid escape sequence"
                    chars.next(); // consume what we peeked
                    let mut buf = [0u8; 4];
                    out.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
                    out.extend_from_slice(next.encode_utf8(&mut buf).as_bytes());
                }
                Some(next) => {
                    // Qt treats EVERY escaped character outside the valid
                    // set as a literal: \5 -> "5", \q -> "q",
                    // \x41 -> "x41" (esc_probe). serde_json would
                    // reject the whole document, so the backslash is
                    // dropped here and the character emitted verbatim
                    // (and consumed - peek() alone would re-emit it).
                    let next = chars.next().unwrap();
                    let mut buf = [0u8; 4];
                    out.extend_from_slice(next.encode_utf8(&mut buf).as_bytes());
                }
                None => {
                    // trailing backslash: leave it, the input is broken
                    // and both parsers reject it
                    out.push(b'\\');
                }
            }
            continue;
        }
        let mut buf = [0u8; 4];
        out.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
    }
    Some(out)
}

fn qt_json_parse(bytes: &[u8]) -> Option<J> {
    // Qt's JSON parser REJECTS invalid UTF-8 outright (verified on the
    // corpus: a flipped byte in a multi-byte sequence makes
    // QJsonDocument fail and every field ends up empty), so no lossy
    // repair: the preprocess itself fails on invalid UTF-8
    let pre = qt_json_preprocess(bytes)?;
    serde_json::from_slice::<J>(&pre).ok()
}

/// QJsonValue::toString(def): the default for every non-string.
fn qt_string(v: Option<&J>) -> String {
    match v {
        Some(J::String(s)) => s.clone(),
        _ => String::new(),
    }
}

/// QJsonValue::toInt(def): only JSON numbers convert; integers and
/// doubles alike (Qt truncates the double).
fn qt_int(v: Option<&J>, def: i32) -> i32 {
    match v {
        Some(J::Number(n)) => {
            if let Some(i) = n.as_i64() {
                i as i32
            } else if let Some(f) = n.as_f64() {
                f as i32
            } else {
                def
            }
        }
        _ => def,
    }
}

/// QString::toInt() on the base-10 text: "2" -> 2, " 2" -> 0, "2x" -> 0
/// (used for the "Some mods set the number with quotes" mcmod.info
/// case). QString::toInt actually returns failure and the old code
/// keeps 0 then.
fn qt_string_to_int(s: &str) -> i32 {
    s.parse::<i32>().map(|v| v.clamp(i32::MIN, i32::MAX)).unwrap_or(0)
}

/// `matchesAnyVersion` (LocalModParseTask.cpp:37-39).
fn matches_any_version(predicate: &str) -> bool {
    let p = predicate.trim();
    p.is_empty() || p == "*" || p == "x" || p == "[0,)" || p == "[1,)" || p == "(,)"
}

/// `jsonMatchesAnyVersion` (LocalModParseTask.cpp:42-55).
fn json_matches_any_version(v: Option<&J>) -> bool {
    match v {
        None | Some(J::Null) => true,
        Some(J::String(s)) => matches_any_version(s),
        Some(J::Array(a)) => a.iter().any(|e| matches!(e, J::String(s) if matches_any_version(s))),
        _ => false,
    }
}

// ---------------------------------------------------------------------------
// result model (mirrors ModDetails; bundled* fields stay C++-side)
// ---------------------------------------------------------------------------

/// One license entry: either the raw string form (the C++
/// single-argument ModLicense constructor re-parses it, including its
/// QUrl handling) or the four-field form.
pub enum License {
    Raw(String),
    Fields { name: String, id: String, url: String, description: String },
}

/// Status/warning channel for the C++ wrappers, so their qWarnings
/// stay byte-identical to the old ones.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum MetaStatus {
    Ok = 0,
    /// ReadMCModTOML: "Couldn't find [[mods]] array!"
    TomlNoModsArray = 1,
    /// ReadMCModTOML: "[[mods]] didn't have an element at index 0!"
    TomlNoModsEntry = 2,
    /// ReadMCModTOML: "[[mods]] was not a table!"
    TomlModsNotATable = 3,
    /// ReadMCModInfo: 'modListVersion' is not "2" (warning only) -
    /// reported_version carries the value the old code printed.
    McmodInfoVersion = 4,
}

pub struct ModMeta {
    pub mod_id: String,
    pub name: String,
    pub version: String,
    pub mcversion: String,
    pub homeurl: String,
    pub description: String,
    pub issue_tracker: String,
    pub authors: Vec<String>,
    pub licenses: Vec<License>,
    pub icon_file: String,
    pub dependencies: Vec<String>,
    /// (id, range) pairs; the C++ side inserts them into a QHash.
    pub dependency_ranges: Vec<(String, String)>,
    pub breaks: Vec<String>,
    pub status: MetaStatus,
    pub reported_version: i32,
    /// ReadQuiltModInfo catch-path: set when a requireXxx threw; the
    /// fields collected before the throw survive, like the old code.
    pub quilt_error: Option<String>,
}

impl ModMeta {
    fn empty() -> ModMeta {
        ModMeta {
            mod_id: String::new(),
            name: String::new(),
            version: String::new(),
            mcversion: String::new(),
            homeurl: String::new(),
            description: String::new(),
            issue_tracker: String::new(),
            authors: Vec::new(),
            licenses: Vec::new(),
            icon_file: String::new(),
            dependencies: Vec::new(),
            dependency_ranges: Vec::new(),
            breaks: Vec::new(),
            status: MetaStatus::Ok,
            reported_version: 0,
            quilt_error: None,
        }
    }
}

/// Qt's "prepend http://" fixup (ReadMCModInfo / ReadMCModTOML).
fn fix_up_url(url: &str) -> String {
    if url.is_empty() {
        return String::new();
    }
    for prefix in ["http://", "https://", "ftp://"] {
        if url.starts_with(prefix) {
            return url.to_string();
        }
    }
    format!("http://{url}")
}

// ---------------------------------------------------------------------------
// ReadMCModInfo (LocalModParseTask.cpp:58-159)
// ---------------------------------------------------------------------------

pub fn parse_mcmod_info(contents: &[u8]) -> ModMeta {
    let mut result = ModMeta::empty();
    let Some(doc) = qt_json_parse(contents) else { return result };

    let get_info_from_array = |arr: &[J], out: &mut ModMeta| {
        let Some(J::Object(first)) = arr.first() else { return };
        out.mod_id = qt_string(first.get("modid"));
        let name = qt_string(first.get("name"));
        // ignore example mods where the author didn't change the name
        if name != "Example Mod" {
            out.name = name;
        }
        out.version = qt_string(first.get("version"));
        let homeurl = qt_string(first.get("url"));
        let homeurl = homeurl.trim();
        out.homeurl = if homeurl.is_empty() { String::new() } else { fix_up_url(homeurl) };
        out.description = qt_string(first.get("description"));

        // authorList, else authors (both must be arrays; QJsonValue::toArray
        // returns an empty array for non-arrays, and .size()==0 then falls
        // through - so a non-array authorList does NOT fall back)
        let mut authors = first.get("authorList").and_then(|v| match v {
            J::Array(a) => Some(a),
            _ => None,
        });
        if authors.as_ref().map(|a| a.is_empty()).unwrap_or(true) {
            authors = first.get("authors").and_then(|v| match v {
                J::Array(a) => Some(a),
                _ => None,
            });
        }
        if let Some(a) = authors {
            for author in a {
                out.authors.push(qt_string(Some(author)));
            }
        }

        if first.contains_key("logoFile") {
            out.icon_file = qt_string(first.get("logoFile"));
        }

        if out.mod_id.starts_with("mod_") {
            out.mod_id = out.mod_id.chars().skip(4).collect();
        }

        let add_dep = |out: &mut ModMeta, mut dep: String| {
            if dep == "mod_MinecraftForge" || dep == "Forge" {
                return;
            }
            if dep.contains(':') {
                // QString::section(":", 1): everything AFTER the first ':'
                dep = dep.splitn(2, ':').nth(1).unwrap_or_default().to_string();
            }
            if dep.contains('@') {
                dep = dep.split('@').next().unwrap_or_default().to_string();
            }
            if dep.starts_with("mod_") {
                dep = dep.chars().skip(4).collect();
            }
            out.dependencies.push(dep);
        };

        if first.contains_key("requiredMods") {
            if let Some(J::Array(deps)) = first.get("requiredMods") {
                for dep in deps {
                    add_dep(out, qt_string(Some(dep)));
                }
            }
        } else if first.contains_key("dependencies") {
            if let Some(J::Array(deps)) = first.get("dependencies") {
                for dep in deps {
                    add_dep(out, qt_string(Some(dep)));
                }
            }
        }
    };

    match &doc {
        J::Array(arr) => get_info_from_array(arr, &mut result),
        J::Object(obj) => {
            // the version warning the old code printed
            let mut val = obj.get("modinfoversion");
            if val.is_none() {
                val = obj.get("modListVersion");
            }
            let mut version = match val {
                None => -1,
                Some(v) => qt_int(Some(v), -1),
            };
            if version < 0 {
                version = qt_string_to_int(&qt_string(val));
            }
            result.reported_version = version;
            if version != 2 {
                result.status = MetaStatus::McmodInfoVersion;
            }

            let mut arr_val = obj.get("modlist");
            if arr_val.is_none() {
                arr_val = obj.get("modList");
            }
            if let Some(J::Array(arr)) = arr_val {
                get_info_from_array(arr, &mut result);
            }
        }
        _ => {}
    }
    result
}

// ---------------------------------------------------------------------------
// ReadMCModTOML (LocalModParseTask.cpp:162-324)
// ---------------------------------------------------------------------------

fn toml_string(v: Option<&toml::Value>) -> Option<String> {
    match v {
        Some(toml::Value::String(s)) => Some(s.clone()),
        _ => None,
    }
}

/// toml::parse(contents.toStdString()) - the old code first made a
/// QString from the bytes, so invalid UTF-8 became replacement
/// characters before toml++ ever saw it.
fn toml_parse(contents: &[u8]) -> Option<toml::Table> {
    let s = String::from_utf8_lossy(contents);
    s.parse::<toml::Table>().ok()
}

pub fn parse_mcmod_toml(contents: &[u8]) -> ModMeta {
    let mut details = ModMeta::empty();
    let Some(toml_data) = toml_parse(contents) else { return details };

    let Some(toml_mods_arr) = toml_data.get("mods").and_then(|v| v.as_array()) else {
        details.status = MetaStatus::TomlNoModsArray;
        return details;
    };
    let Some(toml_mods_table0) = toml_mods_arr.first() else {
        details.status = MetaStatus::TomlNoModsEntry;
        return details;
    };
    let Some(mods_table) = toml_mods_table0.as_table() else {
        details.status = MetaStatus::TomlModsNotATable;
        return details;
    };

    if let Some(s) = toml_string(mods_table.get("modId")) {
        details.mod_id = s;
    }
    if let Some(s) = toml_string(mods_table.get("version")) {
        details.version = s;
    }
    if let Some(s) = toml_string(mods_table.get("displayName")) {
        details.name = s;
    }
    if let Some(s) = toml_string(mods_table.get("description")) {
        details.description = s;
    }

    // optional properties - root table first, then [[mods]]
    let root_or_mods_string = |key: &str| -> Option<String> {
        if let Some(s) = toml_string(toml_data.get(key)) {
            return Some(s);
        }
        toml_string(mods_table.get(key))
    };

    if let Some(authors) = root_or_mods_string("authors") {
        if !authors.is_empty() {
            details.authors.push(authors);
        }
    }

    let homeurl = root_or_mods_string("displayURL").unwrap_or_default();
    details.homeurl = if homeurl.is_empty() { String::new() } else { fix_up_url(&homeurl) };

    details.issue_tracker = root_or_mods_string("issueTrackerURL").unwrap_or_default();

    if let Some(license) = root_or_mods_string("license") {
        if !license.is_empty() {
            details.licenses.push(License::Raw(license));
        }
    }

    details.icon_file = root_or_mods_string("logoFile").unwrap_or_default();

    let parse_dep = |details: &mut ModMeta, dependencies: &Vec<toml::Value>| {
        const IGNORE_IDS: [&str; 4] = ["", "forge", "neoforge", "minecraft"];
        for dep in dependencies {
            let Some(dep_table) = dep.as_table() else { continue };
            let Some(mod_id) = toml_string(dep_table.get("modId")) else { continue };
            if IGNORE_IDS.contains(&mod_id.as_str()) {
                continue;
            }
            let is_neoforge_dep =
                toml_string(dep_table.get("type")).as_deref() == Some("required");
            let is_forge_dep = matches!(dep_table.get("mandatory"), Some(toml::Value::Boolean(true)));
            if is_neoforge_dep || is_forge_dep {
                let id = mod_id.clone();
                details.dependencies.push(id.clone());
                if let Some(range) = toml_string(dep_table.get("versionRange")) {
                    let range = range.trim();
                    if !range.is_empty() {
                        details.dependency_ranges.push((id, range.to_string()));
                    }
                }
            } else if toml_string(dep_table.get("type")).as_deref() == Some("incompatible") {
                let range = toml_string(dep_table.get("versionRange")).unwrap_or_default();
                if matches_any_version(&range) {
                    details.breaks.push(mod_id.clone());
                }
            }
        }
    };

    if let Some(dep_value) = toml_data.get("dependencies") {
        if let Some(array) = dep_value.as_array() {
            parse_dep(&mut details, array);
        } else if let Some(dep_table) = dep_value.as_table() {
            let mut expected_key = details.mod_id.clone();
            if !dep_table.contains_key(&expected_key) {
                if let Some((first, _)) = dep_table.iter().next() {
                    expected_key = first.clone();
                }
            }
            if let Some(array) = dep_table.get(&expected_key).and_then(|v| v.as_array()) {
                parse_dep(&mut details, array);
            }
        }
    }

    details
}

// ---------------------------------------------------------------------------
// ReadFabricModInfo (LocalModParseTask.cpp:327-439)
// ---------------------------------------------------------------------------

fn json_license(value: Option<&J>, out: &mut ModMeta) {
    let Some(value) = value else { return };
    match value {
        J::Array(arr) => {
            for l in arr {
                match l {
                    J::String(s) => out.licenses.push(License::Raw(s.clone())),
                    J::Object(obj) => out.licenses.push(License::Fields {
                        name: qt_string(obj.get("name")),
                        id: qt_string(obj.get("id")),
                        url: qt_string(obj.get("url")),
                        description: qt_string(obj.get("description")),
                    }),
                    _ => {}
                }
            }
        }
        J::String(s) => out.licenses.push(License::Raw(s.clone())),
        J::Object(obj) => out.licenses.push(License::Fields {
            name: qt_string(obj.get("name")),
            id: qt_string(obj.get("id")),
            url: qt_string(obj.get("url")),
            description: qt_string(obj.get("description")),
        }),
        _ => {}
    }
}

/// The "take the largest NxM icon" rule of fabric/quilt (identical in
/// both readers). Non-square maps like {"64x32": ...} are effectively
/// unsupported upstream (the reconstructed key "64x64" may not exist)
/// - replicated faithfully.
fn json_icon(value: Option<&J>, out: &mut ModMeta) {
    let Some(value) = value else { return };
    match value {
        J::Object(obj) => {
            let mut largest: i32 = 0;
            for key in obj.keys() {
                // key.split('x').first().toInt()
                let first = key.split('x').next().unwrap_or("");
                let size = qt_string_to_int(first);
                if size > largest {
                    largest = size;
                }
            }
            if largest > 0 {
                let key = format!("{largest}x{largest}");
                out.icon_file = qt_string(obj.get(&key));
            } else {
                // parsing the sizes failed: take the first (objects are
                // sorted, so this is the alphabetically-first key)
                if let Some((_, v)) = obj.iter().next() {
                    out.icon_file = qt_string(Some(v));
                }
            }
        }
        J::String(s) => out.icon_file = s.clone(),
        _ => {}
    }
}

pub fn parse_fabric(contents: &[u8]) -> ModMeta {
    let mut details = ModMeta::empty();
    let Some(doc) = qt_json_parse(contents) else { return details };
    // QJsonDocument::object() on a non-object is an empty object: every
    // value lookup misses and the schema block is skipped
    let object = match &doc {
        J::Object(o) => o,
        _ => return details,
    };

    let schema_version = if object.contains_key("schemaVersion") {
        qt_int(object.get("schemaVersion"), 0)
    } else {
        0
    };

    details.mod_id = qt_string(object.get("id"));
    details.version = qt_string(object.get("version"));
    details.name = if object.contains_key("name") {
        qt_string(object.get("name"))
    } else {
        details.mod_id.clone()
    };
    details.description = qt_string(object.get("description"));

    if schema_version >= 1 {
        if let Some(J::Array(authors)) = object.get("authors") {
            for author in authors {
                match author {
                    J::Object(obj) => details.authors.push(qt_string(obj.get("name"))),
                    _ => details.authors.push(qt_string(Some(author))),
                }
            }
        }

        if let Some(J::Object(contact)) = object.get("contact") {
            if let Some(home) = contact.get("homepage") {
                details.homeurl = qt_string(Some(home));
            }
            if let Some(issues) = contact.get("issues") {
                details.issue_tracker = qt_string(Some(issues));
            }
        }

        if object.contains_key("license") {
            json_license(object.get("license"), &mut details);
        }

        if object.contains_key("icon") {
            json_icon(object.get("icon"), &mut details);
        }

        if let Some(J::Object(depends)) = object.get("depends") {
            for key in depends.keys() {
                if key != "fabricloader" && key != "minecraft" && key != "java" && !key.starts_with("fabric-") {
                    details.dependencies.push(key.clone());
                    // a single string is a version predicate; arrays are
                    // alternatives and are left alone
                    if let Some(J::String(p)) = depends.get(key) {
                        let predicate = p.trim();
                        if !predicate.is_empty() {
                            details.dependency_ranges.push((key.clone(), predicate.to_string()));
                        }
                    }
                }
            }
        }

        if let Some(J::Object(breaks)) = object.get("breaks") {
            for key in breaks.keys() {
                if key != "fabricloader" && key != "minecraft" && json_matches_any_version(breaks.get(key)) {
                    details.breaks.push(key.clone());
                }
            }
        }
    }
    details
}

// ---------------------------------------------------------------------------
// ReadQuiltModInfo (LocalModParseTask.cpp:442-565)
// ---------------------------------------------------------------------------

/// Json::requireString - throws "X is not a string" (Json.cpp:189-195).
fn require_string(value: Option<&J>, what: &str) -> Result<String, String> {
    match value {
        Some(J::String(s)) => Ok(s.clone()),
        _ => Err(format!("{what} is not a string")),
    }
}

/// Json::requireObject(const QJsonDocument&, what) - throws
/// "what is not an object" (Json.cpp:89+).
fn require_object<'a>(doc: &'a J, what: &str) -> Result<&'a serde_json::Map<String, J>, String> {
    match doc {
        J::Object(o) => Ok(o),
        _ => Err(format!("{what} is not an object")),
    }
}

pub fn parse_quilt(contents: &[u8]) -> ModMeta {
    let mut details = ModMeta::empty();
    let Some(doc) = qt_json_parse(contents) else { return details };

    // every requireXxx throw leaves the fields collected so far in
    // place and only logs - replicated by returning the partial state
    let r = (|| -> Result<(), String> {
        let object = require_object(&doc, "quilt.mod.json")?;

        let schema_version = qt_int(object.get("schema_version"), 0);
        if schema_version != 1 {
            return Ok(());
        }

        let mod_info = match object.get("quilt_loader") {
            Some(v @ J::Object(_)) => v.as_object().unwrap(),
            _ => return Err("Quilt mod info is not an object".to_string()),
        };

        details.mod_id = require_string(mod_info.get("id"), "Mod ID")?;
        details.version = require_string(mod_info.get("version"), "Mod version")?;

        let mod_metadata = mod_info.get("metadata").and_then(|v| v.as_object());

        if let Some(md) = mod_metadata {
            details.name = match md.get("name") {
                Some(J::String(s)) => s.clone(),
                _ => details.mod_id.clone(),
            };
            details.description = qt_string(md.get("description"));

            if let Some(J::Object(contributors)) = md.get("contributors") {
                // we don't care about the role, only the names (keys)
                details.authors.extend(contributors.keys().cloned());
            }

            if let Some(J::Object(contact)) = md.get("contact") {
                if contact.contains_key("homepage") {
                    details.homeurl = require_string(contact.get("homepage"), "Value")?;
                }
                if contact.contains_key("issues") {
                    details.issue_tracker = require_string(contact.get("issues"), "Value")?;
                }
            }

            if md.contains_key("license") {
                json_license(md.get("license"), &mut details);
            }

            if md.contains_key("icon") {
                json_icon(md.get("icon"), &mut details);
            }
        }

        // breaks/depends live inside quilt_loader
        if let Some(J::Array(breaks)) = mod_info.get("breaks") {
            for entry in breaks {
                match entry {
                    J::String(s) => details.breaks.push(s.clone()),
                    J::Object(obj) => {
                        let id = qt_string(obj.get("id"));
                        if !id.is_empty() && id != "minecraft" && json_matches_any_version(obj.get("versions")) {
                            details.breaks.push(id);
                        }
                    }
                    _ => {}
                }
            }
        }

        if let Some(J::Array(depends)) = mod_info.get("depends") {
            for obj in depends {
                let mod_id = match obj {
                    J::String(s) => s.clone(),
                    J::Object(o) => {
                        if matches!(o.get("optional"), Some(J::Bool(true))) {
                            continue;
                        }
                        qt_string(o.get("id"))
                    }
                    _ => continue,
                };
                if mod_id != "minecraft" && !mod_id.starts_with("quilt_") {
                    details.dependencies.push(mod_id);
                }
            }
        }
        Ok(())
    })();

    if let Err(e) = r {
        details.quilt_error = Some(e);
    }
    details
}

// ---------------------------------------------------------------------------
// ReadForgeInfo (LocalModParseTask.cpp:567-585, INIFile old format)
// ---------------------------------------------------------------------------

/// The INIFile::loadFile path a forgeversion.properties actually takes
/// (no ConfigVersion -> parseOldFileFormat, INIFile.cpp:118-152):
/// line-based, '#' comments (bug-compatible truncation loop), '='
/// split, \-unescape, conditional unquoting.
pub fn parse_forge_ini(contents: &[u8]) -> ModMeta {
    let mut details = ModMeta::empty();
    details.name = "Minecraft Forge".to_string();
    details.mod_id = "Forge".to_string();
    details.homeurl = "http://www.minecraftforge.net/forum/".to_string();

    let text = String::from_utf8_lossy(contents);
    let mut map: Vec<(String, String)> = Vec::new();

    for line_raw in text.split('\n') {
        // comment stripping: the old loop restarts the search one past
        // the previous '#', truncating at the FIRST '#' in the RAW
        // line every time it finds an unescaped one (see INIFile.cpp
        // 132-137) - replicated exactly
        let mut line = line_raw.to_string();
        let mut comment_index: i64 = 0;
        loop {
            let Some(pos) = find_char_from(&line, '#', comment_index + 1) else { break };
            comment_index = pos;
            if pos > 0 && line.as_bytes().get(pos.saturating_sub(1) as usize) == Some(&b'\\') {
                continue;
            }
            // truncate at the first '#' of the RAW line
            let first = line_raw.find('#').map(|i| i as i64).unwrap_or(-1);
            line = line_raw[..first.max(0) as usize].trim().to_string();
            // Qt continues searching for more unescaped '#' in the
            // truncated line; with the first '#' gone the search finds
            // nothing new, so one truncation is the observable effect
            break;
        }

        let Some(eq) = line.find('=') else { continue };
        let key = line[..eq].trim().to_string();
        let value_str = line[eq + 1..].trim().to_string();
        let value_str = unquote(&unescape_ini(&value_str));
        map.push((key, value_str));
    }

    let get = |k: &str, def: &str| -> String {
        map.iter()
            .rev()
            .find(|(key, _)| key == k)
            .map(|(_, v)| v.clone())
            .unwrap_or_else(|| def.to_string())
    };
    let major = get("forge.major.number", "0");
    let minor = get("forge.minor.number", "0");
    let revision = get("forge.revision.number", "0");
    let build = get("forge.build.number", "0");
    details.version = format!("{major}.{minor}.{revision}.{build}");
    details
}

fn find_char_from(s: &str, c: char, from: i64) -> Option<i64> {
    if from < 0 {
        return None;
    }
    let mut idx: i64 = 0;
    for (i, ch) in s.char_indices() {
        let _ = i;
        if idx >= from && ch == c {
            return Some(idx);
        }
        idx += 1;
    }
    None
}

/// INIFile's unescape (INIFile.cpp:78-103): \n and \t become the
/// control characters, \# becomes #, everything else after a
/// backslash is taken literally.
fn unescape_ini(orig: &str) -> String {
    let mut out = String::new();
    let mut prev_backslash = false;
    for c in orig.chars() {
        if prev_backslash {
            match c {
                'n' => out.push('\n'),
                't' => out.push('\t'),
                '#' => out.push('#'),
                _ => out.push(c),
            }
            prev_backslash = false;
        } else if c == '\\' {
            prev_backslash = true;
        } else {
            out.push(c);
        }
    }
    out
}

/// INIFile's unquote (INIFile.cpp:105-116): only when the value needs
/// quoting (contains ; = or ,) AND is wrapped in double quotes.
fn unquote(s: &str) -> String {
    if (s.contains(';') || s.contains('=') || s.contains(',')) && s.starts_with('"') && s.ends_with('"') {
        s.chars().skip(1).take(s.chars().count().saturating_sub(2)).collect()
    } else {
        s.to_string()
    }
}

// ---------------------------------------------------------------------------
// ReadLiteModInfo (LocalModParseTask.cpp:587-609)
// ---------------------------------------------------------------------------

pub fn parse_litemod(contents: &[u8]) -> ModMeta {
    let mut details = ModMeta::empty();
    let Some(doc) = qt_json_parse(contents) else { return details };
    let J::Object(object) = &doc else { return details };

    if object.contains_key("name") {
        let name = qt_string(object.get("name"));
        details.mod_id = name.clone();
        details.name = name;
    }
    if object.contains_key("version") {
        details.version = qt_string(object.get("version"));
    } else {
        details.version = qt_string(object.get("revision"));
    }
    details.mcversion = qt_string(object.get("mcversion"));
    let author = qt_string(object.get("author"));
    if !author.is_empty() {
        details.authors.push(author);
    }
    details.description = qt_string(object.get("description"));
    details.homeurl = qt_string(object.get("url"));
    details
}

// ---------------------------------------------------------------------------
// ReadNilModInfo (LocalModParseTask.cpp:612-635, QDCSS port)
// ---------------------------------------------------------------------------

/// Port of QDCSS (libraries/qdcss/src/qdcss.cpp): regex ruleset scan
/// `[#.]?(@?\w+?)\s*\{(.*?)\}` (dot-matches-everything) and rule scan
/// `(\S+?)\s*:\s*("..."|'...'|plain)`; `get` returns the LAST declared
/// value of `selector.property`.
fn qdcss_parse(input: &str) -> Vec<(String, Vec<String>)> {
    // hand-rolled equivalent of the two QRegularExpressions; the
    // lookbehind (?<!\\) in the value alternation becomes a check on
    // the character before the closing quote
    let mut out: Vec<(String, Vec<String>)> = Vec::new();

    let bytes: Vec<char> = input.chars().collect();
    let n = bytes.len();
    let mut i = 0usize;
    while i < n {
        // find '{' with the selector pattern before it:
        // [#.]?(@?\w+?)\s*\{
        if let Some(open) = (0..n).skip(i).find(|&p| bytes[p] == '{') {
            // walk the selector backwards from open
            let mut s = open;
            // skip whitespace before '{'
            while s > 0 && bytes[s - 1].is_whitespace() {
                s -= 1;
            }
            let sel_end = s;
            // selector = @?\w+? (lazy, but anchored at the end here)
            let mut q = sel_end;
            if q > 0 && (bytes[q - 1].is_alphanumeric() || bytes[q - 1] == '_') {
                while q > 0 && (bytes[q - 1].is_alphanumeric() || bytes[q - 1] == '_') {
                    q -= 1;
                }
                if q > 0 && bytes[q - 1] == '@' {
                    q -= 1;
                }
                // an optional single '#'/.' before the selector is
                // consumed by the match position but sits OUTSIDE the
                // capture group, so it never becomes part of the key
            } else {
                // no selector word: this '{' is not part of a ruleset
                i = open + 1;
                continue;
            }
            let selector: String = bytes[q..sel_end].iter().collect();

            // matching close brace for the LAZY (.*?) - the first '}'
            // after open
            let Some(close) = (open + 1..n).find(|&p| bytes[p] == '}') else { break };
            let rules: String = bytes[open + 1..close].iter().collect();
            parse_qdcss_rules(&selector, &rules, &mut out);
            i = close + 1;
        } else {
            break;
        }
    }
    out
}

fn parse_qdcss_rules(selector: &str, rules: &str, out: &mut Vec<(String, Vec<String>)>) {
    // (\S+?)\s*:\s*("...not-ending-with-\..."|'...'|plain)\s*(;|$)
    let mut chars = rules.char_indices().peekable();
    let mut rest = rules;
    let mut offset = 0usize;
    while let Some(rel) = rest.find(':') {
        let _ = chars.next();
        // property: \S+? lazy before the ':' -> the ':' must be the
        // first one after a run of non-space
        let prop_end = offset + rel;
        let before = &rules[..prop_end];
        // the property must be the last non-space run ending at prop_end
        let prop_start = before
            .rfind(|c: char| c.is_whitespace())
            .map(|p| p + 1)
            .unwrap_or(0);
        let property = &rules[prop_start..prop_end];
        if property.is_empty() {
            // no property before this ':' - skip past it
            offset = prop_end + 1;
            rest = &rules[offset..];
            continue;
        }

        // value after ':' (skipping whitespace)
        let mut v = prop_end + 1;
        let rules_len = rules.len();
        let bytes = rules.as_bytes();
        while v < rules_len && (bytes[v] as char).is_whitespace() {
            v += 1;
        }
        let branch = if v < rules_len && bytes[v] == b'"' {
            // double-quoted, lazy, not ending with an escaped quote
            match find_unescaped_quote(rules, v, '"') {
                Some(end) => PlainValue::Match(&rules[v + 1..end], end + 1),
                // unterminated quote: this alternative fails, the
                // engine backtracks to the plain branch
                None => plain_value(rules, v),
            }
        } else if v < rules_len && bytes[v] == b'\'' {
            match find_unescaped_quote(rules, v, '\'') {
                Some(end) => PlainValue::Match(&rules[v + 1..end], end + 1),
                None => plain_value(rules, v),
            }
        } else {
            plain_value(rules, v)
        };
        let (value, next) = match branch {
            PlainValue::Match(v, n) => (v, n),
            PlainValue::NoMatch => {
                // the whole rule fails; the regex engine retries from
                // the next start position - our scan continues after
                // the ':' we were looking at
                offset = prop_end + 1;
                rest = &rules[offset.min(rules.len())..];
                continue;
            }
        };

        let key = format!("{selector}.{property}");
        if let Some(entry) = out.iter_mut().find(|(k, _)| *k == key) {
            entry.1.push(value.to_string());
        } else {
            out.push((key, vec![value.to_string()]));
        }

        // continue after the value, skipping the terminating ';' if
        // present
        let mut n2 = next;
        while n2 < rules_len && (bytes[n2] as char).is_whitespace() {
            n2 += 1;
        }
        if n2 < rules_len && bytes[n2] == b';' {
            n2 += 1;
        }
        offset = n2;
        if offset >= rules_len {
            break;
        }
        rest = &rules[offset..];
    }
}

/// Result of the plain-value branch of the rule regex.
enum PlainValue<'a> {
    Match(&'a str, usize),
    /// the alternation (and with it the whole rule) fails
    NoMatch,
}

fn plain_value(rules: &str, start: usize) -> PlainValue<'_> {
    // (\S+?)\s*(?:;|$): the non-space run must be followed by
    // optional whitespace and then a ';' or the end of the rules
    // text; otherwise this branch fails and, because it is the last
    // alternative, the whole rule match fails. PCRE's $ also matches
    // in front of one final newline (DOLLAR_ENDONLY is not set), which
    // for our purposes behaves like the end.
    let bytes = rules.as_bytes();
    let mut end = start;
    while end < rules.len() && !(bytes[end] as char).is_whitespace() && bytes[end] != b';' {
        end += 1;
    }
    // what follows the run (through whitespace)?
    let mut after = end;
    while after < rules.len() && (bytes[after] as char).is_whitespace() {
        after += 1;
    }
    if after >= rules.len() || bytes[after] == b';' {
        // lazy: the run may also stop earlier - but stopping earlier
        // only helps when a ';' or the end follows the shorter run's
        // whitespace, which cannot happen before a non-space run ends
        // (the first following non-space char is not ';' or the run
        // would have stopped there). So the full run is the lazy answer.
        PlainValue::Match(&rules[start..end], end)
    } else {
        PlainValue::NoMatch
    }
}

fn find_unescaped_quote(s: &str, open_quote: usize, quote: char) -> Option<usize> {
    let bytes = s.as_bytes();
    let mut i = open_quote + 1;
    while i < s.len() {
        if bytes[i] as char == quote {
            // (?<!\\): the preceding backslash must not be a lone one
            let mut backslashes = 0;
            let mut j = i;
            while j > open_quote + 1 && bytes[j - 1] == b'\\' {
                backslashes += 1;
                j -= 1;
            }
            if backslashes % 2 == 0 {
                return Some(i);
            }
        }
        i += 1;
    }
    None
}

/// ReadNilModInfo: get() returns the LAST declared value.
pub fn parse_nilmod(contents: &[u8], fname: &str) -> ModMeta {
    let mut details = ModMeta::empty();
    let text = String::from_utf8_lossy(contents);
    let data = qdcss_parse(&text);

    let get_last = |key: &str| -> Option<String> {
        data.iter()
            .find(|(k, _)| k == key)
            .and_then(|(_, values)| values.last().cloned())
    };

    if let Some(name) = get_last("@nilmod.name") {
        details.name = name;
    }
    if let Some(desc) = get_last("@nilmod.description") {
        details.description = desc;
    }
    if let Some(authors) = get_last("@nilmod.authors") {
        details.authors.push(authors);
    }
    // version()->value_or("?")
    details.version = get_last("@nilmod.version").unwrap_or_else(|| "?".to_string());
    // fname.remove(".nilmod.css") removes EVERY occurrence
    details.mod_id = fname.replace(".nilmod.css", "");
    details
}

// ---------------------------------------------------------------------------
// ReadAllTOMLModIds / ReadNestedModInfo (LocalModParseTask.cpp:639-715)
// ---------------------------------------------------------------------------

pub fn all_toml_mod_ids(contents: &[u8]) -> Vec<String> {
    let mut ids = Vec::new();
    let Some(toml_data) = toml_parse(contents) else { return ids };
    if let Some(mods_arr) = toml_data.get("mods").and_then(|v| v.as_array()) {
        for entry in mods_arr {
            if let Some(table) = entry.as_table() {
                if let Some(mod_id) = toml_string(table.get("modId")) {
                    ids.push(mod_id);
                }
            }
        }
    }
    ids
}

/// (mod_id, version); empty id means "not recognized".
pub fn nested_mod_info(contents: &[u8], metadata_file_name: &str) -> (String, String) {
    match metadata_file_name {
        "fabric.mod.json" | "quilt.mod.json" => {
            let Some(doc) = qt_json_parse(contents) else { return (String::new(), String::new()) };
            let J::Object(object) = &doc else { return (String::new(), String::new()) };
            if metadata_file_name == "fabric.mod.json" {
                (
                    qt_string(object.get("id")),
                    qt_string(object.get("version")),
                )
            } else {
                let loader = object.get("quilt_loader").and_then(|v| v.as_object());
                match loader {
                    Some(l) => (qt_string(l.get("id")), qt_string(l.get("version"))),
                    None => (String::new(), String::new()),
                }
            }
        }
        _ => {
            // mods.toml / neoforge.mods.toml: first [[mods]] entry with a
            // modId
            let Some(toml_data) = toml_parse(contents) else { return (String::new(), String::new()) };
            if let Some(mods_arr) = toml_data.get("mods").and_then(|v| v.as_array()) {
                for entry in mods_arr {
                    let Some(table) = entry.as_table() else { continue };
                    let Some(mod_id) = toml_string(table.get("modId")) else { continue };
                    let version = toml_string(table.get("version")).unwrap_or_default();
                    return (mod_id, version);
                }
            }
            (String::new(), String::new())
        }
    }
}

// ---------------------------------------------------------------------------
// C ABI (declared in include/pollymc_core.h)
// ---------------------------------------------------------------------------

/// Mirrors `struct pmc_modmeta`; opaque in the header. Owned buffers
/// are CString/Vec so the getters can hand out stable pointers.
pub struct PmcModMeta {
    inner: ModMeta,
    strings: Vec<CString>,
}

fn utf8_arg(data: *const c_char, len: usize) -> Option<Vec<u8>> {
    if data.is_null() {
        return if len == 0 { Some(Vec::new()) } else { None };
    }
    // SAFETY: the caller guarantees `data` points to `len` readable bytes.
    Some(unsafe { std::slice::from_raw_parts(data as *const u8, len) }.to_vec())
}

macro_rules! modmeta_parse_ffi {
    ($name:ident, $parser:path) => {
        /// Parse one metadata format into an opaque result handle.
        /// NULL only when the allocator failed; parse errors are part of
        /// the result (status/getters), like the old code returning
        /// partially-filled or empty ModDetails.
        ///
        /// Safety: C ABI entry point; `data` is borrowed for the call only.
        #[no_mangle]
        pub unsafe extern "C" fn $name(data: *const c_char, len: usize) -> *mut PmcModMeta {
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let bytes = match utf8_arg(data, len) {
                    Some(b) => b,
                    None => return std::ptr::null_mut(),
                };
                let inner = $parser(&bytes);
                Box::into_raw(Box::new(PmcModMeta { inner, strings: Vec::new() }))
            }))
            .unwrap_or(std::ptr::null_mut())
        }
    };
}

modmeta_parse_ffi!(pmc_modmeta_parse_mcmod_info, parse_mcmod_info);
modmeta_parse_ffi!(pmc_modmeta_parse_mcmod_toml, parse_mcmod_toml);
modmeta_parse_ffi!(pmc_modmeta_parse_fabric, parse_fabric);
modmeta_parse_ffi!(pmc_modmeta_parse_quilt, parse_quilt);
modmeta_parse_ffi!(pmc_modmeta_parse_forge_ini, parse_forge_ini);
modmeta_parse_ffi!(pmc_modmeta_parse_litemod, parse_litemod);

/// The nilmod reader also needs the file name (the id comes from it).
///
/// Safety: C ABI entry point; both strings are borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_parse_nilmod(
    data: *const c_char,
    len: usize,
    fname: *const c_char,
    fname_len: usize,
) -> *mut PmcModMeta {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let (Some(bytes), Some(fname)) = (utf8_arg(data, len), utf8_arg(fname, fname_len)) else {
            return std::ptr::null_mut();
        };
        let fname = String::from_utf8_lossy(&fname).into_owned();
        let inner = parse_nilmod(&bytes, &fname);
        Box::into_raw(Box::new(PmcModMeta { inner, strings: Vec::new() }))
    }))
    .unwrap_or(std::ptr::null_mut())
}

/// Every entry of ReadAllTOMLModIds, NUL-separated, in a buffer to free
/// with pmc_buffer_free. NULL on parse failure (the C++ side treats
/// that as an empty list, like the old code).
///
/// Safety: C ABI entry point; `data` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_all_toml_mod_ids(
    data: *const c_char,
    len: usize,
    out: *mut *mut crate::gzip::PmcBuffer,
) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let Some(bytes) = utf8_arg(data, len) else { return -1 };
        let ids = all_toml_mod_ids(&bytes);
        let joined: Vec<u8> = ids.join("\0").into_bytes();
        // SAFETY: caller guarantees writability.
        unsafe { *out = crate::gzip::into_pmc_buffer(joined) };
        0
    }))
    .unwrap_or(-1)
}

/// ReadNestedModInfo: 1 = recognized (id_out/version_out set), 0 = the
/// metadata is not one of the readable formats or did not parse. The
/// out buffers must be freed with pmc_buffer_free.
///
/// Safety: C ABI entry point; `data`/`fname` borrowed, out buffers owned.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_nested_mod_info(
    data: *const c_char,
    len: usize,
    fname: *const c_char,
    fname_len: usize,
    id_out: *mut *mut crate::gzip::PmcBuffer,
    version_out: *mut *mut crate::gzip::PmcBuffer,
) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let (Some(bytes), Some(fname)) = (utf8_arg(data, len), utf8_arg(fname, fname_len)) else {
            return 0;
        };
        let fname = String::from_utf8_lossy(&fname).into_owned();
        let (id, version) = nested_mod_info(&bytes, &fname);
        // SAFETY: caller guarantees writability.
        unsafe {
            *id_out = crate::gzip::into_pmc_buffer(id.into_bytes());
            *version_out = crate::gzip::into_pmc_buffer(version.into_bytes());
        }
        1
    }))
    .unwrap_or(0)
}

/// Free a metadata result (NULL allowed).
///
/// Safety: C ABI entry point; takes ownership of `meta`.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_free(meta: *mut PmcModMeta) {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if !meta.is_null() {
            // SAFETY: the caller passes the pointer from the parse
            // functions exactly once.
            drop(unsafe { Box::from_raw(meta) });
        }
    }))
    .unwrap_or(())
}

/// The status/warning channel for the C++ wrappers (MetaStatus).
///
/// Safety: C ABI entry point; `meta` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_status(meta: *const PmcModMeta) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if meta.is_null() {
            return 0;
        }
        // SAFETY: the caller passes a valid handle.
        unsafe { (*meta).inner.status as c_int }
    }))
    .unwrap_or(0)
}

/// The version value the old mcmod.info code printed in its warning.
///
/// Safety: C ABI entry point; `meta` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_reported_version(meta: *const PmcModMeta) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if meta.is_null() {
            return 0;
        }
        // SAFETY: the caller passes a valid handle.
        unsafe { (*meta).inner.reported_version }
    }))
    .unwrap_or(0)
}

/// The quilt requireXxx failure text ("" when none), for the old
/// "Unable to parse mod info:" qWarning.
///
/// Safety: C ABI entry point; the result is borrowed until the next call.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_quilt_error(meta: *mut PmcModMeta) -> *const c_char {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        if meta.is_null() {
            return crate::zip::empty_c_str();
        }
        // SAFETY: the caller passes a valid handle; the message is
        // cached in the handle so the pointer stays valid until free
        let meta = unsafe { &mut *meta };
        let msg = error_cstring(meta.inner.quilt_error.clone().unwrap_or_default());
        let ptr = msg.as_ptr();
        meta.strings.push(msg);
        ptr
    }))
    .unwrap_or(crate::zip::empty_c_str())
}

/// Internal helper: build the CString the same way zip.rs does.
fn error_cstring(msg: String) -> CString {
    // NUL bytes in a message would truncate the CString; replace them
    // (error texts are human-readable by construction)
    CString::new(msg.replace('\0', " ")).unwrap_or_default()
}

impl PmcModMeta {
    fn borrow(meta: *const PmcModMeta) -> Option<&'static ModMeta> {
        if meta.is_null() {
            return None;
        }
        // SAFETY: the caller passes a valid handle for the duration of
        // the call.
        Some(unsafe { &(*meta).inner })
    }

    /// Stable CString for a field, cached in the handle.
    fn cached_str(meta: *mut PmcModMeta, f: impl FnOnce(&ModMeta) -> &str) -> *const c_char {
        if meta.is_null() {
            return crate::zip::empty_c_str();
        }
        // SAFETY: the caller passes a valid handle.
        let m = unsafe { &mut *meta };
        let owned = f(&m.inner).to_string();
        let c = error_cstring(owned);
        let ptr = c.as_ptr();
        m.strings.push(c);
        ptr
    }
}

macro_rules! modmeta_str_getter {
    ($name:ident, $field:ident) => {
        /// Borrowed field pointer; stays valid until the next getter
        /// call on the same handle or until pmc_modmeta_free.
        ///
        /// Safety: C ABI entry point; `meta` is borrowed.
        #[no_mangle]
        pub unsafe extern "C" fn $name(meta: *mut PmcModMeta) -> *const c_char {
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                PmcModMeta::cached_str(meta, |m| m.$field.as_str())
            }))
            .unwrap_or(crate::zip::empty_c_str())
        }
    };
}

modmeta_str_getter!(pmc_modmeta_mod_id, mod_id);
modmeta_str_getter!(pmc_modmeta_name, name);
modmeta_str_getter!(pmc_modmeta_version, version);
modmeta_str_getter!(pmc_modmeta_mcversion, mcversion);
modmeta_str_getter!(pmc_modmeta_homeurl, homeurl);
modmeta_str_getter!(pmc_modmeta_description, description);
modmeta_str_getter!(pmc_modmeta_issue_tracker, issue_tracker);
modmeta_str_getter!(pmc_modmeta_icon_file, icon_file);

macro_rules! modmeta_list_ffi {
    ($count:ident, $at:ident, $field:ident) => {
        /// Number of list entries (-1 for a NULL handle).
        ///
        /// Safety: C ABI entry point; `meta` is borrowed.
        #[no_mangle]
        pub unsafe extern "C" fn $count(meta: *const PmcModMeta) -> c_int {
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                PmcModMeta::borrow(meta).map(|m| m.$field.len() as c_int).unwrap_or(-1)
            }))
            .unwrap_or(-1)
        }

        /// Borrowed entry pointer ("" for out-of-range).
        ///
        /// Safety: C ABI entry point; `meta` is borrowed.
        #[no_mangle]
        pub unsafe extern "C" fn $at(meta: *mut PmcModMeta, index: c_int) -> *const c_char {
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                PmcModMeta::cached_str(meta, |m| {
                    m.$field.get(index.max(0) as usize).map(String::as_str).unwrap_or("")
                })
            }))
            .unwrap_or(crate::zip::empty_c_str())
        }
    };
}

modmeta_list_ffi!(pmc_modmeta_authors_count, pmc_modmeta_author_at, authors);
modmeta_list_ffi!(pmc_modmeta_dependencies_count, pmc_modmeta_dependency_at, dependencies);
modmeta_list_ffi!(pmc_modmeta_breaks_count, pmc_modmeta_break_at, breaks);

/// Number of dependency ranges (-1 for NULL).
///
/// Safety: C ABI entry point; `meta` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_dependency_ranges_count(meta: *const PmcModMeta) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        PmcModMeta::borrow(meta).map(|m| m.dependency_ranges.len() as c_int).unwrap_or(-1)
    }))
    .unwrap_or(-1)
}

/// Borrowed id of dependency range `index` ("" out of range).
///
/// Safety: C ABI entry point; `meta` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_dependency_range_id_at(meta: *mut PmcModMeta, index: c_int) -> *const c_char {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        PmcModMeta::cached_str(meta, |m| {
            m.dependency_ranges.get(index.max(0) as usize).map(|(id, _)| id.as_str()).unwrap_or("")
        })
    }))
    .unwrap_or(crate::zip::empty_c_str())
}

/// Borrowed range text of dependency range `index` ("" out of range).
///
/// Safety: C ABI entry point; `meta` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_dependency_range_at(meta: *mut PmcModMeta, index: c_int) -> *const c_char {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        PmcModMeta::cached_str(meta, |m| {
            m.dependency_ranges
                .get(index.max(0) as usize)
                .map(|(_, range)| range.as_str())
                .unwrap_or("")
        })
    }))
    .unwrap_or(crate::zip::empty_c_str())
}

/// Number of license entries (-1 for NULL).
///
/// Safety: C ABI entry point; `meta` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_licenses_count(meta: *const PmcModMeta) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        PmcModMeta::borrow(meta).map(|m| m.licenses.len() as c_int).unwrap_or(-1)
    }))
    .unwrap_or(-1)
}

/// License entry shape: 1 = raw string (build ModLicense(raw) in C++),
/// 0 = four fields, -1 out of range.
///
/// Safety: C ABI entry point; `meta` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_license_is_raw(meta: *const PmcModMeta, index: c_int) -> c_int {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        PmcModMeta::borrow(meta)
            .and_then(|m| match m.licenses.get(index.max(0) as usize) {
                Some(License::Raw(_)) => Some(1),
                Some(License::Fields { .. }) => Some(0),
                None => None,
            })
            .unwrap_or(-1)
    }))
    .unwrap_or(-1)
}

/// Borrowed raw license text of entry `index` (only valid when
/// license_is_raw returned 1).
///
/// Safety: C ABI entry point; `meta` is borrowed.
#[no_mangle]
pub unsafe extern "C" fn pmc_modmeta_license_raw_at(meta: *mut PmcModMeta, index: c_int) -> *const c_char {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        PmcModMeta::cached_str(meta, |m| {
            match m.licenses.get(index.max(0) as usize) {
                Some(License::Raw(s)) => s.as_str(),
                _ => "",
            }
        })
    }))
    .unwrap_or(crate::zip::empty_c_str())
}

macro_rules! modmeta_license_field {
    ($name:ident, $field:ident) => {
        /// Borrowed field of the four-field license form.
        ///
        /// Safety: C ABI entry point; `meta` is borrowed.
        #[no_mangle]
        pub unsafe extern "C" fn $name(meta: *mut PmcModMeta, index: c_int) -> *const c_char {
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                PmcModMeta::cached_str(meta, |m| {
                    match m.licenses.get(index.max(0) as usize) {
                        Some(License::Fields { $field, .. }) => $field.as_str(),
                        _ => "",
                    }
                })
            }))
            .unwrap_or(crate::zip::empty_c_str())
        }
    };
}

modmeta_license_field!(pmc_modmeta_license_name_at, name);
modmeta_license_field!(pmc_modmeta_license_id_at, id);
modmeta_license_field!(pmc_modmeta_license_url_at, url);
modmeta_license_field!(pmc_modmeta_license_description_at, description);


#[cfg(test)]
mod preprocess_tests {
    use super::qt_json_preprocess;

    #[test]
    fn invalid_escape_becomes_literal_character() {
        // the mutated corpus case: \u0027 with its 'u' flipped to '5'
        let out = qt_json_preprocess(b"{\"a\":\"That\\50027s\"}").unwrap();
        assert_eq!(String::from_utf8_lossy(&out), "{\"a\":\"That50027s\"}");
    }

    #[test]
    fn valid_escape_is_untouched() {
        let out = qt_json_preprocess(b"{\"a\":\"x\\u003cy\"}").unwrap();
        assert_eq!(String::from_utf8_lossy(&out), "{\"a\":\"x\\u003cy\"}");
    }
}

