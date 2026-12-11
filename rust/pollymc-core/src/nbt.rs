//! NBT (Named Binary Tag) reading, writing and editing, replacing
//! libraries/libnbtplusplus for `launcher/minecraft/World.cpp`
//! (level.dat) and `launcher/ui/pages/instance/ServersPage.cpp`
//! (servers.dat). The C++ side talks to it through the `pmc_nbt_*` C ABI
//! in `include/pollymc_core.h` and the small `MMCNbt` wrapper class.
//!
//! The two files arrive UNcompressed: level.dat goes through `GZip::unzip`
//! (Rust since Phase 2) before parsing, servers.dat is read raw - exactly
//! like the old code fed `nbt::io::read_compound` an `istringstream`.
//!
//! Data model decisions (all verified against the original library's
//! sources, see `src/io/stream_reader.cpp` and `include/tag_array.h`):
//!
//! * **Big-endian** wire format throughout, like every NBT
//!   implementation.
//! * **Compound keys are stored sorted by raw bytes** - the old
//!   `tag_compound` used `std::map<std::string, ...>`, so the old
//!   writer emitted keys in sorted order; a `BTreeMap<Vec<u8>, _>` has
//!   exactly that order (`std::string` compares by unsigned char).
//!   Re-serialized files are byte-for-byte identical to the old
//!   writer's output for the same tree.
//! * **Strings stay raw bytes** (`Vec<u8>`): NBT strings are JVM
//!   "modified UTF-8" and hostile files may contain invalid bytes;
//!   the old `tag_string` never validated them either. QString
//!   conversion happens only at the C++ edge.
//! * **Floats/doubles are stored as raw bit patterns** (`u32`/`u64`),
//!   so NaN payloads and signaling NaNs round trip bit-exactly.
//! * Lists keep their element type when empty (an empty list is
//!   written with the type it was created with; `End` for the
//!   undetermined ones, like the old `tag_list`).
//!
//! Hardening beyond the original (listed in the Phase 3 report):
//! nesting depth is limited to **512** (Minecraft's own limit; the old
//! reader allowed 1024 and could overflow the stack far below that on
//! adversarial input), and no length read from the input is ever used
//! to allocate - every declared length is checked against the bytes
//! actually remaining, so a 10-byte file declaring a 2 GB array is an
//! input error, not an allocation.

use std::collections::BTreeMap;
use std::ffi::CString;
use std::os::raw::{c_char, c_int};
use std::panic::{self, AssertUnwindSafe};

use crate::gzip::{into_pmc_buffer, PmcBuffer};
use crate::zip::error_cstring;

/// Tag type ids on the wire (and in the FFI).
pub const TAG_END: u8 = 0;
pub const TAG_BYTE: u8 = 1;
pub const TAG_SHORT: u8 = 2;
pub const TAG_INT: u8 = 3;
pub const TAG_LONG: u8 = 4;
pub const TAG_FLOAT: u8 = 5;
pub const TAG_DOUBLE: u8 = 6;
pub const TAG_BYTE_ARRAY: u8 = 7;
pub const TAG_STRING: u8 = 8;
pub const TAG_LIST: u8 = 9;
pub const TAG_COMPOUND: u8 = 10;
pub const TAG_INT_ARRAY: u8 = 11;
pub const TAG_LONG_ARRAY: u8 = 12;

/// Minecraft's own nesting limit; the old reader allowed 1024.
const MAX_DEPTH: usize = 512;

/// Node-count cap. Without it a hostile list of empty compounds costs
/// ONE input byte per node but ~100 bytes of tree memory (node enum +
/// BTreeMap header), i.e. ~100x amplification; the old reader had no
/// limit at all. 4M nodes is far above anything real (bigtest.nbt is
/// ~1300 nodes) and bounds tree memory at a few hundred MB.
const MAX_NODES: usize = 4 * 1024 * 1024;

// ---------------------------------------------------------------------------
// tree model
// ---------------------------------------------------------------------------

/// One node of the tree. Children of compounds/lists are handles
/// (indices into `PmcNbt::nodes`), so handles stay valid while the tree
/// is edited - removing or replacing a key only orphans the old node,
/// it never moves another one.
enum Value {
    Byte(i8),
    Short(i16),
    Int(i32),
    Long(i64),
    /// Raw IEEE bits, for exact round trips.
    Float(u32),
    Double(u64),
    ByteArray(Vec<u8>),
    /// Raw modified-UTF-8 bytes, never validated.
    Str(Vec<u8>),
    List { elem: u8, items: Vec<u32> },
    Compound(BTreeMap<Vec<u8>, u32>),
    IntArray(Vec<i32>),
    LongArray(Vec<i64>),
}

impl Value {
    fn type_id(&self) -> u8 {
        match self {
            Value::Byte(_) => TAG_BYTE,
            Value::Short(_) => TAG_SHORT,
            Value::Int(_) => TAG_INT,
            Value::Long(_) => TAG_LONG,
            Value::Float(_) => TAG_FLOAT,
            Value::Double(_) => TAG_DOUBLE,
            Value::ByteArray(_) => TAG_BYTE_ARRAY,
            Value::Str(_) => TAG_STRING,
            Value::List { .. } => TAG_LIST,
            Value::Compound(_) => TAG_COMPOUND,
            Value::IntArray(_) => TAG_INT_ARRAY,
            Value::LongArray(_) => TAG_LONG_ARRAY,
        }
    }
}

/// The parsed/edited NBT file, opaque in the header. Node 0 is the root
/// compound; `root_name` is the (usually empty) name of the root tag,
/// which the C++ side requires to be "" like the old `read_compound`
/// callers did.
pub struct PmcNbt {
    nodes: Vec<Value>,
    root_name: Vec<u8>,
    pub(crate) error: CString,
}

// ---------------------------------------------------------------------------
// reading (with the original library's error texts)
// ---------------------------------------------------------------------------

struct Reader<'a> {
    data: &'a [u8],
    pos: usize,
}

impl<'a> Reader<'a> {
    fn remaining(&self) -> usize {
        self.data.len() - self.pos
    }

    fn take(&mut self, n: usize) -> Result<&'a [u8], String> {
        // every declared length is validated against what is actually
        // left before anything is allocated from it
        if self.pos + n > self.data.len() {
            return Err("unexpected end of NBT data".to_string());
        }
        let out = &self.data[self.pos..self.pos + n];
        self.pos += n;
        Ok(out)
    }

    fn u8(&mut self) -> Result<u8, String> {
        Ok(self.take(1)?[0])
    }

    fn i32(&mut self) -> Result<i32, String> {
        let b = self.take(4)?;
        Ok(i32::from_be_bytes([b[0], b[1], b[2], b[3]]))
    }

    fn i64(&mut self) -> Result<i64, String> {
        let b = self.take(8)?;
        Ok(i64::from_be_bytes([b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]]))
    }
}

fn parse_value(ty: u8, reader: &mut Reader, tree: &mut PmcNbt, depth: usize) -> Result<u32, String> {
    if depth > MAX_DEPTH {
        return Err("Too deeply nested".to_string());
    }
    // Reserve this node's handle BEFORE recursing into children, so a
    // parent's handle is always lower than its children's and node 0 is
    // the root (write() and the FFI rely on that). The node-count cap
    // bounds memory amplification from cheap-in-bytes nodes.
    if tree.nodes.len() > MAX_NODES {
        return Err("NBT node limit exceeded".to_string());
    }
    let handle = tree.nodes.len() as u32;
    tree.nodes.push(Value::Byte(0)); // placeholder, replaced below
    let value = match ty {
        TAG_BYTE => Value::Byte(reader.u8()? as i8),
        TAG_SHORT => {
            let b = reader.take(2)?;
            Value::Short(i16::from_be_bytes([b[0], b[1]]))
        }
        TAG_INT => Value::Int(reader.i32()?),
        TAG_LONG => Value::Long(reader.i64()?),
        TAG_FLOAT => {
            let b = reader.take(4)?;
            Value::Float(u32::from_be_bytes([b[0], b[1], b[2], b[3]]))
        }
        TAG_DOUBLE => {
            let b = reader.take(8)?;
            Value::Double(u64::from_be_bytes([b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]]))
        }
        TAG_BYTE_ARRAY => {
            let len = array_len(reader.i32()?, "tag_byte_array")?;
            Value::ByteArray(reader.take(len)?.to_vec())
        }
        TAG_STRING => {
            let b = reader.take(2)?;
            let len = u16::from_be_bytes([b[0], b[1]]) as usize;
            Value::Str(reader.take(len)?.to_vec())
        }
        TAG_LIST => {
            // the element type may be End (empty/undetermined list),
            // like the old reader's read_type(true)
            let elem = tag_type(reader.u8()?, true)?;
            let len = match array_len(reader.i32()?, "tag_list")? {
                0 => 0,
                n => n,
            };
            let mut items = Vec::new();
            if elem != TAG_END {
                for _ in 0..len {
                    items.push(parse_value(elem, reader, tree, depth + 1)?);
                }
            }
            // an End-typed list keeps the length ignored, like the old
            // reader: "In case of tag_end, ignore the length"
            Value::List { elem, items }
        }
        TAG_COMPOUND => {
            let mut map = BTreeMap::new();
            loop {
                let tt = tag_type(reader.u8()?, true)?;
                if tt == TAG_END {
                    break;
                }
                let key = read_key(reader)?;
                let child = parse_value(tt, reader, tree, depth + 1)?;
                map.insert(key, child);
            }
            Value::Compound(map)
        }
        TAG_INT_ARRAY => {
            let len = array_len(reader.i32()?, "tag_int_array")?;
            // the reservation is capped by the bytes that are actually
            // left (4 wire bytes per element): a 20-byte file declaring
            // i32::MAX ints must be an input error, not a 8 GB
            // allocation (allocation failure ABORTS the process;
            // catch_unwind cannot stop it)
            let mut data = Vec::with_capacity(len.min(reader.remaining() / 4));
            for _ in 0..len {
                data.push(reader.i32()?);
            }
            Value::IntArray(data)
        }
        TAG_LONG_ARRAY => {
            let len = array_len(reader.i32()?, "tag_long_array")?;
            // see TAG_INT_ARRAY: cap by remaining input, never by the
            // declared length alone (16 GB at i32::MAX)
            let mut data = Vec::with_capacity(len.min(reader.remaining() / 8));
            for _ in 0..len {
                data.push(reader.i64()?);
            }
            Value::LongArray(data)
        }
        other => return Err(format!("Invalid tag type: {other}")),
    };
    tree.nodes[handle as usize] = value;
    Ok(handle)
}

/// Validate a tag id byte like the old `read_type`.
fn tag_type(id: u8, allow_end: bool) -> Result<u8, String> {
    if id == TAG_END && allow_end {
        return Ok(TAG_END);
    }
    if (TAG_BYTE..=TAG_LONG_ARRAY).contains(&id) {
        return Ok(id);
    }
    Err(format!("Invalid tag type: {id}"))
}

/// Array/string lengths: negative is an error (the old reader failed on
/// `length < 0` with setstate+failbit). The RESERVATION cap by
/// remaining input lives at each call site (byte arrays and strings are
/// taken as one slice, which validates the length before any
/// allocation; int/long arrays cap `with_capacity` - see the call
/// sites).
fn array_len(len: i32, what: &str) -> Result<usize, String> {
    if len < 0 {
        return Err(format!("Error reading length of {what}"));
    }
    Ok(len as usize)
}

fn read_key(reader: &mut Reader) -> Result<Vec<u8>, String> {
    let b = reader.take(2)?;
    let len = u16::from_be_bytes([b[0], b[1]]) as usize;
    Ok(reader.take(len)?.to_vec())
}

impl PmcNbt {
    fn parse(data: &[u8]) -> Result<PmcNbt, String> {
        let mut tree = PmcNbt { nodes: Vec::new(), root_name: Vec::new(), error: CString::new("").unwrap() };
        let mut reader = Reader { data, pos: 0 };
        // the root must be a compound, like read_compound
        let root_ty = tag_type(reader.u8()?, false).map_err(|_| "Tag is not a compound".to_string())?;
        if root_ty != TAG_COMPOUND {
            return Err("Tag is not a compound".to_string());
        }
        tree.root_name = read_key(&mut reader)?;
        let root = parse_value(TAG_COMPOUND, &mut reader, &mut tree, 1)?;
        debug_assert_eq!(root, 0);
        // trailing data after the root's End tag is ignored, exactly
        // like the old reader (which never looked past the root tag)
        Ok(tree)
    }

    fn new_empty() -> PmcNbt {
        PmcNbt {
            nodes: vec![Value::Compound(BTreeMap::new())],
            root_name: Vec::new(),
            error: CString::new("").unwrap(),
        }
    }

    fn write(&self) -> Result<Vec<u8>, String> {
        let mut out = Vec::new();
        out.push(TAG_COMPOUND);
        write_key(&mut out, &self.root_name)?;
        write_value(&self.nodes[0], self, &mut out)?;
        Ok(out)
    }

    fn node(&self, handle: u32) -> Option<&Value> {
        self.nodes.get(handle as usize)
    }

    fn set_error(&mut self, msg: String) {
        self.error = error_cstring(msg);
    }

    // -- typed child access on compounds -------------------------------

    fn compound_child(&self, handle: u32, key: &[u8]) -> Option<u32> {
        match self.node(handle)? {
            Value::Compound(map) => map.get(key).copied(),
            _ => None,
        }
    }
}

// ---------------------------------------------------------------------------
// writing
// ---------------------------------------------------------------------------

fn write_key(out: &mut Vec<u8>, key: &[u8]) -> Result<(), String> {
    if key.len() > u16::MAX as usize {
        return Err(format!("NBT key is too long: {} bytes", key.len()));
    }
    out.extend_from_slice(&(key.len() as u16).to_be_bytes());
    out.extend_from_slice(key);
    Ok(())
}

fn write_value(value: &Value, tree: &PmcNbt, out: &mut Vec<u8>) -> Result<(), String> {
    match value {
        Value::Byte(v) => out.push(*v as u8),
        Value::Short(v) => out.extend_from_slice(&v.to_be_bytes()),
        Value::Int(v) => out.extend_from_slice(&v.to_be_bytes()),
        Value::Long(v) => out.extend_from_slice(&v.to_be_bytes()),
        Value::Float(bits) => out.extend_from_slice(&bits.to_be_bytes()),
        Value::Double(bits) => out.extend_from_slice(&bits.to_be_bytes()),
        Value::ByteArray(data) => {
            write_i32_len(out, data.len(), "byte array")?;
            out.extend_from_slice(data);
        }
        Value::Str(data) => {
            if data.len() > u16::MAX as usize {
                return Err(format!("NBT string is too long: {} bytes", data.len()));
            }
            out.extend_from_slice(&(data.len() as u16).to_be_bytes());
            out.extend_from_slice(data);
        }
        Value::List { elem, items } => {
            out.push(*elem);
            write_i32_len(out, items.len(), "list")?;
            for &item in items {
                write_value(&tree.nodes[item as usize], tree, out)?;
            }
        }
        Value::Compound(map) => {
            for (key, &child) in map {
                out.push(tree.nodes[child as usize].type_id());
                write_key(out, key)?;
                write_value(&tree.nodes[child as usize], tree, out)?;
            }
            out.push(TAG_END);
        }
        Value::IntArray(data) => {
            write_i32_len(out, data.len(), "int array")?;
            for v in data {
                out.extend_from_slice(&v.to_be_bytes());
            }
        }
        Value::LongArray(data) => {
            write_i32_len(out, data.len(), "long array")?;
            for v in data {
                out.extend_from_slice(&v.to_be_bytes());
            }
        }
    }
    Ok(())
}

fn write_i32_len(out: &mut Vec<u8>, len: usize, what: &str) -> Result<(), String> {
    if len > i32::MAX as usize {
        return Err(format!("{what} is too large for NBT"));
    }
    out.extend_from_slice(&(len as i32).to_be_bytes());
    Ok(())
}

/// Deep-copy a node (and everything under it) from one tree into
/// another. Used by servers.dat saving to carry unknown keys over.
fn copy_value(src: &PmcNbt, src_handle: u32, dst: &mut PmcNbt) -> u32 {
    let value = match &src.nodes[src_handle as usize] {
        Value::Byte(v) => Value::Byte(*v),
        Value::Short(v) => Value::Short(*v),
        Value::Int(v) => Value::Int(*v),
        Value::Long(v) => Value::Long(*v),
        Value::Float(v) => Value::Float(*v),
        Value::Double(v) => Value::Double(*v),
        Value::ByteArray(v) => Value::ByteArray(v.clone()),
        Value::Str(v) => Value::Str(v.clone()),
        Value::List { elem, items } => {
            let copied: Vec<u32> = items.iter().map(|&h| copy_value(src, h, dst)).collect();
            Value::List { elem: *elem, items: copied }
        }
        Value::Compound(map) => {
            let mut new_map = BTreeMap::new();
            for (k, &h) in map {
                new_map.insert(k.clone(), copy_value(src, h, dst));
            }
            Value::Compound(new_map)
        }
        Value::IntArray(v) => Value::IntArray(v.clone()),
        Value::LongArray(v) => Value::LongArray(v.clone()),
    };
    let handle = dst.nodes.len() as u32;
    dst.nodes.push(value);
    handle
}

// ---------------------------------------------------------------------------
// C ABI (declared in include/pollymc_core.h)
// ---------------------------------------------------------------------------

fn utf8_bytes(data: *const c_char, len: usize) -> Option<Vec<u8>> {
    if data.is_null() {
        return if len == 0 { Some(Vec::new()) } else { None };
    }
    // SAFETY: the caller guarantees `data` points to `len` readable bytes.
    Some(unsafe { std::slice::from_raw_parts(data as *const u8, len) }.to_vec())
}

/// Parse uncompressed NBT bytes (level.dat arrives through GZip::unzip
/// first, servers.dat is raw). Returns NULL on failure with
/// `out_error` (when non-NULL) set to a freshly allocated buffer the
/// caller frees with pmc_buffer_free.
///
/// Safety: C ABI entry point; `data` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_parse(
    data: *const c_char,
    len: usize,
    out_error: *mut *mut PmcBuffer,
) -> *mut PmcNbt {
    panic::catch_unwind(AssertUnwindSafe(|| {
        let bytes = match utf8_bytes(data, len) {
            Some(b) => b,
            None => {
                if !out_error.is_null() {
                    // SAFETY: caller guarantees writability.
                    unsafe { *out_error = into_pmc_buffer(Vec::new()) };
                }
                return std::ptr::null_mut();
            }
        };
        match PmcNbt::parse(&bytes) {
            Ok(tree) => Box::into_raw(Box::new(tree)),
            Err(e) => {
                if !out_error.is_null() {
                    // SAFETY: caller guarantees writability.
                    unsafe { *out_error = into_pmc_buffer(e.into_bytes()) };
                }
                std::ptr::null_mut()
            }
        }
    }))
    .unwrap_or(std::ptr::null_mut())
}

/// Create an empty tree (root compound, empty root name) - the
/// servers.dat save path starts from one.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_new() -> *mut PmcNbt {
    panic::catch_unwind(AssertUnwindSafe(|| Box::into_raw(Box::new(PmcNbt::new_empty()))))
        .unwrap_or(std::ptr::null_mut())
}

/// Free a tree (NULL allowed).
///
/// Safety: C ABI entry point; takes ownership of `tree`.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_free(tree: *mut PmcNbt) {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if !tree.is_null() {
            // SAFETY: the caller passes the pointer from pmc_nbt_parse/new
            // exactly once.
            drop(unsafe { Box::from_raw(tree) });
        }
    }))
    .unwrap_or(())
}

/// Serialize the tree (root name included). 0 on success, -1 on failure
/// (pmc_nbt_last_error has the text).
///
/// Safety: C ABI entry point; `out` is only written on success and must
/// be freed with pmc_buffer_free.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_write(tree: *mut PmcNbt, out: *mut *mut PmcBuffer) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() || out.is_null() {
            return -1;
        }
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &mut *tree };
        match tree.write() {
            Ok(bytes) => {
                // SAFETY: caller guarantees writability.
                unsafe { *out = into_pmc_buffer(bytes) };
                0
            }
            Err(e) => {
                tree.set_error(e);
                -1
            }
        }
    }))
    .unwrap_or(-1)
}

/// Last error text ("" when none). Borrowed until the next call.
///
/// Safety: C ABI entry point; the result is borrowed from `tree`.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_last_error(tree: *const PmcNbt) -> *const c_char {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return crate::zip::empty_c_str();
        }
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &*tree };
        tree.error.as_ptr() as *const c_char
    }))
    .unwrap_or(crate::zip::empty_c_str())
}

/// The root compound's handle (always 0; exposed for symmetry).
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_root(tree: *const PmcNbt) -> u32 {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return 0;
        }
        0
    }))
    .unwrap_or(0)
}

/// The root tag's name bytes (usually ""). Owned by the returned buffer.
///
/// Safety: C ABI entry point; the result must be freed with
/// pmc_buffer_free.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_root_name(tree: *const PmcNbt, out: *mut *mut PmcBuffer) {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() || out.is_null() {
            return;
        }
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &*tree };
        // SAFETY: caller guarantees writability.
        unsafe { *out = into_pmc_buffer(tree.root_name.clone()) };
    }))
    .unwrap_or(())
}

/// Type id of a node (TAG_* constants), or -1 for an invalid handle.
///
/// Safety: C ABI entry point; `handle` is a node handle from this tree.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_node_type(tree: *const PmcNbt, handle: u32) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return -1;
        }
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &*tree };
        match tree.node(handle) {
            Some(v) => v.type_id() as c_int,
            None => -1,
        }
    }))
    .unwrap_or(-1)
}

/// Handle of a compound's child `key`, 0 when missing or not a
/// compound, and 0 for an invalid parent handle.
///
/// Safety: C ABI entry point; `key` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_compound_get(
    tree: *const PmcNbt,
    handle: u32,
    key: *const c_char,
    key_len: usize,
) -> u32 {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return 0;
        }
        let key = match utf8_bytes(key, key_len) {
            Some(k) => k,
            None => return 0,
        };
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &*tree };
        match tree.node(handle) {
            Some(Value::Compound(_)) => tree.compound_child(handle, &key).unwrap_or(0),
            _ => 0,
        }
    }))
    .unwrap_or(0)
}

macro_rules! nbt_get {
    ($name:ident, $variant:ident, $ty:ty, $outty:ty) => {
        /// Typed child getter: 1 = found (out written), 0 = key missing,
        /// -1 = present but wrong type (or invalid handle).
        ///
        /// Safety: C ABI entry point; `key` is borrowed and `out` only
        /// written on success.
        #[no_mangle]
        pub unsafe extern "C" fn $name(
            tree: *const PmcNbt,
            handle: u32,
            key: *const c_char,
            key_len: usize,
            out: *mut $outty,
        ) -> c_int {
            panic::catch_unwind(AssertUnwindSafe(|| {
                if tree.is_null() || out.is_null() {
                    return -1;
                }
                let key = match utf8_bytes(key, key_len) {
                    Some(k) => k,
                    None => return -1,
                };
                // SAFETY: the caller passes valid handles.
                let tree = unsafe { &*tree };
                let child = match tree.compound_child(handle, &key) {
                    Some(h) => h,
                    None => return 0,
                };
                match tree.node(child) {
                    Some(Value::$variant(v)) => {
                        // SAFETY: caller guarantees writability.
                        unsafe { *out = *v as $ty };
                        1
                    }
                    _ => -1,
                }
            }))
            .unwrap_or(-1)
        }
    };
}

nbt_get!(pmc_nbt_compound_get_byte, Byte, c_int, std::os::raw::c_int);
nbt_get!(pmc_nbt_compound_get_int, Int, i32, i32);
nbt_get!(pmc_nbt_compound_get_long, Long, i64, i64);
nbt_get!(pmc_nbt_compound_get_float_bits, Float, u32, u32);
nbt_get!(pmc_nbt_compound_get_double_bits, Double, u64, u64);

/// String child getter: raw bytes (never validated as UTF-8), owned by
/// the returned buffer. 1 = found, 0 = missing, -1 = wrong type.
///
/// Safety: C ABI entry point; the result must be freed with
/// pmc_buffer_free.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_compound_get_string(
    tree: *const PmcNbt,
    handle: u32,
    key: *const c_char,
    key_len: usize,
    out: *mut *mut PmcBuffer,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() || out.is_null() {
            return -1;
        }
        let key = match utf8_bytes(key, key_len) {
            Some(k) => k,
            None => return -1,
        };
        // SAFETY: the caller passes valid handles.
        let tree = unsafe { &*tree };
        let child = match tree.compound_child(handle, &key) {
            Some(h) => h,
            None => return 0,
        };
        match tree.node(child) {
            Some(Value::Str(v)) => {
                // SAFETY: caller guarantees writability.
                unsafe { *out = into_pmc_buffer(v.clone()) };
                1
            }
            _ => -1,
        }
    }))
    .unwrap_or(-1)
}

/// Raw bytes of a byte_array/int_array/long_array child: 1 = found
/// (`out` written with big-endian data), 0 = missing, -1 = wrong type.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_compound_get_array(
    tree: *const PmcNbt,
    handle: u32,
    key: *const c_char,
    key_len: usize,
    out: *mut *mut PmcBuffer,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() || out.is_null() {
            return -1;
        }
        let key = match utf8_bytes(key, key_len) {
            Some(k) => k,
            None => return -1,
        };
        // SAFETY: the caller passes valid handles.
        let tree = unsafe { &*tree };
        let child = match tree.compound_child(handle, &key) {
            Some(h) => h,
            None => return 0,
        };
        let bytes = match tree.node(child) {
            Some(Value::ByteArray(v)) => v.clone(),
            Some(Value::IntArray(v)) => v.iter().flat_map(|x| x.to_be_bytes()).collect(),
            Some(Value::LongArray(v)) => v.iter().flat_map(|x| x.to_be_bytes()).collect(),
            _ => return -1,
        };
        // SAFETY: caller guarantees writability.
        unsafe { *out = into_pmc_buffer(bytes) };
        1
    }))
    .unwrap_or(-1)
}

macro_rules! nbt_put {
    ($name:ident, $variant:ident, $ty:ty) => {
        /// Typed child setter: replaces or inserts the key. 0 on
        /// success, -1 when the parent is not a compound (or invalid).
        ///
        /// Safety: C ABI entry point; `key` is borrowed for the call only.
        #[no_mangle]
        pub unsafe extern "C" fn $name(
            tree: *mut PmcNbt,
            handle: u32,
            key: *const c_char,
            key_len: usize,
            value: $ty,
        ) -> c_int {
            panic::catch_unwind(AssertUnwindSafe(|| {
                if tree.is_null() {
                    return -1;
                }
                let key = match utf8_bytes(key, key_len) {
                    Some(k) => k,
                    None => return -1,
                };
                // SAFETY: the caller passes a valid tree handle.
                let tree = unsafe { &mut *tree };
                let is_compound = matches!(tree.nodes.get(handle as usize), Some(Value::Compound(_)));
                if !is_compound {
                    return -1;
                }
                let node = tree.nodes.len() as u32;
                tree.nodes.push(Value::$variant(value));
                match tree.nodes.get_mut(handle as usize) {
                    Some(Value::Compound(map)) => {
                        map.insert(key, node);
                        0
                    }
                    _ => -1,
                }
            }))
            .unwrap_or(-1)
        }
    };
}

nbt_put!(pmc_nbt_compound_put_byte, Byte, i8);
nbt_put!(pmc_nbt_compound_put_int, Int, i32);
nbt_put!(pmc_nbt_compound_put_long, Long, i64);

/// String child setter (raw bytes; the C++ side passes UTF-8 from
/// QString).
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_compound_put_string(
    tree: *mut PmcNbt,
    handle: u32,
    key: *const c_char,
    key_len: usize,
    value: *const c_char,
    value_len: usize,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return -1;
        }
        let (key, value) = match (utf8_bytes(key, key_len), utf8_bytes(value, value_len)) {
            (Some(k), Some(v)) => (k, v),
            _ => return -1,
        };
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &mut *tree };
        let is_compound = matches!(tree.nodes.get(handle as usize), Some(Value::Compound(_)));
        if !is_compound {
            return -1;
        }
        let node = tree.nodes.len() as u32;
        tree.nodes.push(Value::Str(value));
        match tree.nodes.get_mut(handle as usize) {
            Some(Value::Compound(map)) => {
                map.insert(key, node);
                0
            }
            _ => -1,
        }
    }))
    .unwrap_or(-1)
}

/// Remove a key from a compound: 0 removed, 1 not present, -1 invalid.
///
/// Safety: C ABI entry point; `key` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_compound_remove(
    tree: *mut PmcNbt,
    handle: u32,
    key: *const c_char,
    key_len: usize,
) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return -1;
        }
        let key = match utf8_bytes(key, key_len) {
            Some(k) => k,
            None => return -1,
        };
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &mut *tree };
        match tree.nodes.get_mut(handle as usize) {
            Some(Value::Compound(map)) => {
                if map.remove(&key).is_some() {
                    0
                } else {
                    1
                }
            }
            _ => -1,
        }
    }))
    .unwrap_or(-1)
}

/// Length of a list child, -1 when not a list or invalid handle.
///
/// Safety: C ABI entry point; `key` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_list_len(tree: *const PmcNbt, handle: u32) -> c_int {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return -1;
        }
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &*tree };
        match tree.node(handle) {
            Some(Value::List { items, .. }) => items.len() as c_int,
            _ => -1,
        }
    }))
    .unwrap_or(-1)
}

/// Handle of list item `index`, 0 when out of range or not a list.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_list_at(tree: *const PmcNbt, handle: u32, index: c_int) -> u32 {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() || index < 0 {
            return 0;
        }
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &*tree };
        match tree.node(handle) {
            Some(Value::List { items, .. }) => items.get(index as usize).copied().unwrap_or(0),
            _ => 0,
        }
    }))
    .unwrap_or(0)
}

/// Create or replace a list child `key` (initially empty, undetermined
/// element type) and return its handle; 0 on invalid parent.
///
/// Safety: C ABI entry point; `key` is borrowed for the call only.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_list_new(
    tree: *mut PmcNbt,
    handle: u32,
    key: *const c_char,
    key_len: usize,
) -> u32 {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return 0;
        }
        let key = match utf8_bytes(key, key_len) {
            Some(k) => k,
            None => return 0,
        };
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &mut *tree };
        let is_compound = matches!(tree.nodes.get(handle as usize), Some(Value::Compound(_)));
        if !is_compound {
            return 0;
        }
        let node = tree.nodes.len() as u32;
        tree.nodes.push(Value::List { elem: TAG_END, items: Vec::new() });
        match tree.nodes.get_mut(handle as usize) {
            Some(Value::Compound(map)) => {
                map.insert(key, node);
                node
            }
            _ => 0,
        }
    }))
    .unwrap_or(0)
}

/// Append a new empty compound to a list, returning its handle (the
/// servers.dat save path).
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_list_append_compound(tree: *mut PmcNbt, handle: u32) -> u32 {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() {
            return 0;
        }
        // SAFETY: the caller passes a valid tree handle.
        let tree = unsafe { &mut *tree };
        let is_list = matches!(tree.nodes.get(handle as usize), Some(Value::List { .. }));
        if !is_list {
            return 0;
        }
        let node = tree.nodes.len() as u32;
        tree.nodes.push(Value::Compound(BTreeMap::new()));
        match tree.nodes.get_mut(handle as usize) {
            Some(Value::List { items, .. }) => {
                items.push(node);
                node
            }
            _ => 0,
        }
    }))
    .unwrap_or(0)
}

/// Append a DEEP COPY of `src_handle` (from `src`, possibly a different
/// tree) to the list `handle`. This is how servers.dat entries carry
/// their unknown keys into the freshly built save file. 0 on failure.
///
/// Safety: C ABI entry point; both handles belong to their trees.
#[no_mangle]
pub unsafe extern "C" fn pmc_nbt_list_append_compound_copy(
    tree: *mut PmcNbt,
    handle: u32,
    src: *const PmcNbt,
    src_handle: u32,
) -> u32 {
    panic::catch_unwind(AssertUnwindSafe(|| {
        if tree.is_null() || src.is_null() {
            return 0;
        }
        // SAFETY: the caller passes valid tree handles.
        let (tree, src) = unsafe { (&mut *tree, &*src) };
        match src.node(src_handle) {
            Some(Value::Compound(_)) => {}
            _ => return 0,
        }
        match tree.node(handle) {
            Some(Value::List { .. }) => {}
            _ => return 0,
        }
        let node = copy_value(src, src_handle, tree);
        match tree.nodes.get_mut(handle as usize) {
            Some(Value::List { items, .. }) => {
                items.push(node);
                node
            }
            _ => 0,
        }
    }))
    .unwrap_or(0)
}
