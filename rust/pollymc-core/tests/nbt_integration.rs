//! Integration tests for the NBT module (`rust/pollymc-core/src/nbt.rs`,
//! C ABI in pollymc_core.h). The differential comparison against the
//! ORIGINAL libnbtplusplus (parse results and re-serialized bytes) runs
//! in the C++ harness `ffi-tests/nbt_differential.cpp`, which compiles
//! the original library from libraries/libnbtplusplus; these Rust tests
//! cover the module itself: lossless round trips, key ordering, hostile
//! inputs and the servers.dat read-modify-write shape.

use pollymc_core::gzip::{pmc_buffer_free, PmcBuffer};
use pollymc_core::nbt::{
    pmc_nbt_compound_get, pmc_nbt_compound_get_byte, pmc_nbt_compound_get_int, pmc_nbt_compound_get_string,
    pmc_nbt_compound_put_string, pmc_nbt_compound_remove, pmc_nbt_free, pmc_nbt_list_append_compound,
    pmc_nbt_list_append_compound_copy, pmc_nbt_list_at, pmc_nbt_list_len, pmc_nbt_list_new, pmc_nbt_new,
    pmc_nbt_node_type, pmc_nbt_parse, pmc_nbt_root_name, pmc_nbt_write, PmcNbt,
};

fn be_u16(v: u16) -> Vec<u8> {
    v.to_be_bytes().to_vec()
}
fn be_i32(v: i32) -> Vec<u8> {
    v.to_be_bytes().to_vec()
}
fn be_i64(v: i64) -> Vec<u8> {
    v.to_be_bytes().to_vec()
}

fn named_str(key: &str, val: &[u8]) -> Vec<u8> {
    let mut v = vec![8u8];
    v.extend(be_u16(key.len() as u16));
    v.extend_from_slice(key.as_bytes());
    v.extend(be_u16(val.len() as u16));
    v.extend_from_slice(val);
    v
}

fn root(entries: &[u8]) -> Vec<u8> {
    let mut v = vec![10u8];
    v.extend(be_u16(0));
    v.extend_from_slice(entries);
    v.push(0);
    v
}

/// Every tag type in one tree.
fn all_types_bytes() -> Vec<u8> {
    // Keys in BYTE-SORTED order (B < I < L < b < c < d < f < i < l <
    // q < s < e-acute), which is what the old std::map<std::string>
    // writer emitted - so the round trip comes back byte-for-byte.
    let mut e = Vec::new();
    // B: ByteArray
    e.extend([7u8]);
    e.extend(be_u16(1));
    e.push(b'B');
    e.extend(be_i32(4));
    e.extend_from_slice(&[1, 2, 3, 255]);
    // I: IntArray
    e.extend([11u8]);
    e.extend(be_u16(1));
    e.push(b'I');
    e.extend(be_i32(2));
    e.extend(be_i32(-1));
    e.extend(be_i32(2147483647));
    // L: LongArray
    e.extend([12u8]);
    e.extend(be_u16(1));
    e.push(b'L');
    e.extend(be_i32(1));
    e.extend(be_i64(i64::MAX));
    // b: Byte
    e.extend([1u8]);
    e.extend(be_u16(1));
    e.push(b'b');
    e.push(0x7f);
    // c: nested Compound with an EMPTY list inside (element type End)
    e.extend([10u8]);
    e.extend(be_u16(1));
    e.push(b'c');
    e.extend([9u8]);
    e.extend(be_u16(1));
    e.push(b'e');
    e.push(0);
    e.extend(be_i32(0));
    e.extend([0u8]); // end of the inner compound
    // d: Double with a NaN payload
    e.extend([6u8]);
    e.extend(be_u16(1));
    e.push(b'd');
    e.extend(0x7ff5_a5a5_a5a5_a5a5u64.to_be_bytes());
    // f: Float with a NaN payload
    e.extend([5u8]);
    e.extend(be_u16(1));
    e.push(b'f');
    e.extend(0x7fa5_a5a5u32.to_be_bytes());
    // i: Int
    e.extend([3u8]);
    e.extend(be_u16(1));
    e.push(b'i');
    e.extend(be_i32(-2147483648));
    // l: Long
    e.extend([4u8]);
    e.extend(be_u16(1));
    e.push(b'l');
    e.extend(be_i64(i64::MIN));
    // q: list of Longs
    e.extend([9u8]);
    e.extend(be_u16(1));
    e.push(b'q');
    e.push(4);
    e.extend(be_i32(3));
    e.extend(be_i64(1));
    e.extend(be_i64(2));
    e.extend(be_i64(-3));
    // s: Short
    e.extend([2u8]);
    e.extend(be_u16(1));
    e.push(b's');
    e.extend((-32768i16).to_be_bytes());
    // e-acute: String with raw bytes (invalid UTF-8 included)
    e.extend(named_str("\u{00e9}", &[0x63, 0x61, 0x66, 0xC3, 0xA9, 0xE9, 0x00, 0xFF]));
    e
}

struct Tree(*mut PmcNbt);
impl Drop for Tree {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { pmc_nbt_free(self.0) };
        }
    }
}

fn parse(bytes: &[u8]) -> Option<Tree> {
    let mut err: *mut PmcBuffer = std::ptr::null_mut();
    let t = unsafe { pmc_nbt_parse(bytes.as_ptr() as *const std::os::raw::c_char, bytes.len(), &mut err) };
    if t.is_null() {
        None
    } else {
        Some(Tree(t))
    }
}

fn write(tree: &Tree) -> Vec<u8> {
    let mut buf: *mut PmcBuffer = std::ptr::null_mut();
    assert_eq!(unsafe { pmc_nbt_write(tree.0, &mut buf) }, 0);
    unsafe {
        let out = std::slice::from_raw_parts((*buf).data, (*buf).len).to_vec();
        pmc_buffer_free(buf);
        out
    }
}

#[test]
fn all_types_round_trip_byte_for_byte() {
    // The fixture is written with keys already in sorted order, so the
    // re-serialized output must be byte-identical - proving losslessness
    // (all 12 types, raw strings, NaN payloads, empty End-lists) and
    // the sorted-key ordering.
    let bytes = root(&all_types_bytes());
    let tree = parse(&bytes).expect("must parse");
    let out = write(&tree);
    assert_eq!(out, bytes, "round trip must be byte-for-byte");
}

#[test]
fn keys_reorder_to_sorted_output() {
    // Keys inserted out of order must come back sorted, matching the
    // old std::map-based writer byte for byte.
    let mut e = named_str("zebra", b"z");
    e.extend(named_str("apple", b"a"));
    e.extend(named_str("mango", b"m"));
    let bytes = root(&e);
    let tree = parse(&bytes).unwrap();
    let out = write(&tree);
    let a = out.windows(5).position(|w| w == b"apple").expect("apple");
    let m = out.windows(5).position(|w| w == b"mango").expect("mango");
    let z = out.windows(5).position(|w| w == b"zebra").expect("zebra");
    assert!(a < m && m < z, "keys must be written sorted (old libnbt++ behavior)");
}

#[test]
fn depth_bomb_is_rejected_with_an_error() {
    // 600 nested compounds: Minecraft allows 512, the old reader 1024;
    // ours must stop at 512 with "Too deeply nested" and no stack
    // overflow.
    let mut bytes = vec![10u8];
    bytes.extend(be_u16(0));
    for _ in 0..600 {
        bytes.push(10);
        bytes.extend(be_u16(0));
    }
    for _ in 0..600 {
        bytes.push(0); // every nested compound needs its own End
    }
    bytes.push(0); // ... and the root compound too
    assert!(parse(&bytes).is_none(), "depth bomb must fail");
    // and 500 deep is fine
    let mut ok = vec![10u8];
    ok.extend(be_u16(0));
    for _ in 0..500 {
        ok.push(10);
        ok.extend(be_u16(0));
    }
    for _ in 0..500 {
        ok.push(0);
    }
    ok.push(0);
    assert!(parse(&ok).is_some(), "500 deep must parse");
}

#[test]
fn negative_lengths_are_rejected() {
    for (tag, name) in [(7u8, "byte array"), (9u8, "list"), (11u8, "int array"), (12u8, "long array")] {
        let mut e = vec![tag];
        e.extend(be_u16(1));
        e.push(b'x');
        if tag == 9 {
            e.push(4); // list element type Long
        }
        e.extend(be_i32(-1));
        assert!(parse(&root(&e)).is_none(), "negative length for a {name} must fail");
    }
}

#[test]
fn huge_declared_lengths_do_not_allocate() {
    // A tiny file declaring a 2 GB byte array: parse must fail with an
    // end-of-data error, fast, without a 2 GB allocation.
    let mut e = vec![7u8];
    e.extend(be_u16(1));
    e.push(b'B');
    e.extend(be_i32(0x7fff_ffff));
    e.extend_from_slice(b"only a few bytes follow");
    let bytes = root(&e);
    let tree = parse(&bytes);
    assert!(tree.is_none(), "must fail on the lying length");
}

#[test]
fn invalid_tag_ids_are_rejected() {
    let mut e = vec![99u8];
    e.extend(be_u16(1));
    e.push(b'x');
    e.push(0);
    assert!(parse(&root(&e)).is_none(), "invalid tag id inside a compound");
    let mut b = vec![42u8];
    b.extend(be_u16(0));
    assert!(parse(&b).is_none(), "root must be a compound");
}

#[test]
fn truncation_at_every_offset_fails_cleanly() {
    let bytes = root(&all_types_bytes());
    for cut in 0..bytes.len() {
        let result = std::panic::catch_unwind(|| parse(&bytes[..cut]));
        match result {
            Ok(None) => {}                     // clean parse error
            Ok(Some(_)) => panic!("truncated at {cut} bytes parsed?!"),
            Err(_) => panic!("truncated at {cut} bytes must not panic"),
        }
    }
}

#[test]
fn trailing_data_is_ignored_like_the_old_reader() {
    let mut bytes = root(&all_types_bytes());
    bytes.extend_from_slice(b"trailing garbage after the root tag");
    let tree = parse(&bytes).expect("trailing data is ignored, like libnbt++");
    let out = write(&tree);
    assert_eq!(out.as_slice(), &bytes[..out.len()], "trailing bytes are dropped on write");
}

#[test]
fn empty_input_and_wrong_root_fail() {
    assert!(parse(&[]).is_none());
    let mut b = vec![4u8];
    b.extend(be_u16(0));
    b.extend(be_i64(1));
    assert!(parse(&b).is_none());
}

#[test]
fn end_type_list_ignores_length_like_libnbt() {
    // [End element type, length 7] parses as an EMPTY list (the old
    // reader ignored the length for End-typed lists) and rewrites with
    // the length it actually has.
    let mut e = vec![9u8];
    e.extend(be_u16(1));
    e.push(b'q');
    e.push(0);
    e.extend(be_i32(7));
    let bytes = root(&e);
    let tree = parse(&bytes).unwrap();
    let out = write(&tree);
    let tree = parse(&out).unwrap();
    let out2 = write(&tree);
    assert_eq!(out, out2, "the rewritten (empty) list must round trip");
}

#[test]
fn root_name_round_trips() {
    let mut bytes = vec![10u8];
    bytes.extend(be_u16(4));
    bytes.extend_from_slice(b"name");
    bytes.push(0);
    let tree = parse(&bytes).unwrap();
    let mut name_buf: *mut PmcBuffer = std::ptr::null_mut();
    unsafe { pmc_nbt_root_name(tree.0, &mut name_buf) };
    let name = unsafe {
        let s = std::slice::from_raw_parts((*name_buf).data, (*name_buf).len).to_vec();
        pmc_buffer_free(name_buf);
        s
    };
    assert_eq!(name, b"name");
    assert_eq!(write(&tree), bytes);
}

// ---------------------------------------------------------------------------
// the servers.dat read-modify-write shape
// ---------------------------------------------------------------------------

#[test]
fn servers_dat_read_modify_write_preserves_unknown_keys() {
    // A servers.dat-shaped tree: root -> "servers" list of compounds,
    // one entry carrying a key the launcher does not know about.
    let mut entry = named_str("ip", b"mc.example.com");
    entry.extend(named_str("name", b"Example"));
    entry.extend(named_str("icon", b"aWNvbg=="));
    entry.extend(named_str("unknownFutureKey", b"precious value"));
    let mut e = vec![9u8];
    e.extend(be_u16(7));
    e.extend_from_slice(b"servers");
    e.push(10); // list element type: Compound
    e.extend(be_i32(1));
    // list elements carry no name of their own, but a compound payload
    // still consists of named children + End
    e.extend_from_slice(&entry);
    e.push(0);
    let bytes = root(&e);
    let tree = parse(&bytes).unwrap();

    // read path: list -> entry -> string
    let servers = unsafe { pmc_nbt_compound_get(tree.0, 0, b"servers\0".as_ptr() as _, 7) };
    assert!(servers != 0);
    assert_eq!(unsafe { pmc_nbt_list_len(tree.0, servers) }, 1);
    let entry_handle = unsafe { pmc_nbt_list_at(tree.0, servers, 0) };
    let mut buf: *mut PmcBuffer = std::ptr::null_mut();
    assert_eq!(unsafe { pmc_nbt_compound_get_string(tree.0, entry_handle, b"ip\0".as_ptr() as _, 2, &mut buf) }, 1);
    let ip = unsafe {
        let s = std::slice::from_raw_parts((*buf).data, (*buf).len).to_vec();
        pmc_buffer_free(buf);
        s
    };
    assert_eq!(ip, b"mc.example.com");

    // write path: a NEW tree, list "servers", copy the entry over,
    // update the known key - the unknown key must survive
    let out_tree = Tree(unsafe { pmc_nbt_new() });
    let out_list = unsafe { pmc_nbt_list_new(out_tree.0, 0, b"servers\0".as_ptr() as _, 7) };
    let copy = unsafe { pmc_nbt_list_append_compound_copy(out_tree.0, out_list, tree.0, entry_handle) };
    assert!(copy != 0);
    assert_eq!(
        unsafe { pmc_nbt_compound_put_string(out_tree.0, copy, b"name\0".as_ptr() as _, 4, b"Renamed".as_ptr() as _, 7) },
        0
    );

    let out_bytes = write(&out_tree);
    assert!(out_bytes.windows(16).any(|w| w == b"unknownFutureKey"), "unknown key must survive");
    assert!(out_bytes.windows(7).any(|w| w == b"Renamed"));

    // the copy must be independent: editing it must not touch the source
    let mut buf: *mut PmcBuffer = std::ptr::null_mut();
    assert_eq!(unsafe { pmc_nbt_compound_get_string(tree.0, entry_handle, b"name\0".as_ptr() as _, 4, &mut buf) }, 1);
    let orig_name = unsafe {
        let s = std::slice::from_raw_parts((*buf).data, (*buf).len).to_vec();
        pmc_buffer_free(buf);
        s
    };
    assert_eq!(orig_name, b"Example", "deep copy must not alias the source");
}

#[test]
fn append_compound_and_node_types() {
    let tree = Tree(unsafe { pmc_nbt_new() });
    let list = unsafe { pmc_nbt_list_new(tree.0, 0, b"entries\0".as_ptr() as _, 7) };
    let c1 = unsafe { pmc_nbt_list_append_compound(tree.0, list) };
    assert!(c1 != 0);
    assert_eq!(unsafe { pmc_nbt_list_len(tree.0, list) }, 1);
    assert_eq!(unsafe { pmc_nbt_node_type(tree.0, c1) }, 10 /* Compound */);
    // invalid handles report -1 / 0 instead of crashing
    assert_eq!(unsafe { pmc_nbt_node_type(tree.0, 999_999) }, -1);
    assert_eq!(unsafe { pmc_nbt_list_at(tree.0, list, 5) }, 0);
    assert_eq!(unsafe { pmc_nbt_list_len(tree.0, c1) }, -1);
}


#[test]
fn huge_declared_int_and_long_array_lengths_do_not_allocate() {
    // i32::MAX declared length with (almost) no data: the reservation is
    // capped by the remaining input, so this fails with an input error
    // instead of aborting on an 8/16 GB allocation
    for (tag, elem) in [(11u8, 4usize), (12u8, 8usize)] {
        let mut e = vec![tag];
        e.extend(be_u16(1));
        e.push(b'x');
        e.extend(be_i32(i32::MAX));
        e.extend_from_slice(b"only a few bytes follow");
        let bytes = root(&e);
        assert!(parse(&bytes).is_none(), "tag {tag} must fail on the lying length");
    }
}

#[test]
fn huge_declared_list_lengths_of_every_element_type_fail_cleanly() {
    // a list declaring i32::MAX elements of each type: the element
    // reads must fail immediately (except the End element type, where
    // the length is IGNORED - the empty list is legal, like libnbt++)
    for elem in 0u8..=12 {
        let mut e = vec![9u8];
        e.extend(be_u16(1));
        e.push(b'q');
        e.push(elem);
        e.extend(be_i32(i32::MAX));
        e.push(0); // one byte of payload, not i32::MAX elements
        let bytes = root(&e);
        let parsed = parse(&bytes);
        if elem == 0 {
            assert!(parsed.is_some(), "End-typed list ignores the length (libnbt++ semantics)");
        } else {
            assert!(parsed.is_none(), "element type {elem} must fail on the lying length");
        }
    }
}

#[test]
fn node_count_cap_bounds_memory_amplification() {
    // a list of empty compounds costs ONE input byte per node (the
    // End byte) but ~100 bytes of tree memory per node; the cap stops
    // this at MAX_NODES instead of letting a 20 MB input build a 2 GB
    // tree
    let ok_count = 100_000usize; // far below the cap
    let mut e = vec![9u8];
    e.extend(be_u16(1));
    e.push(b'q');
    e.push(10); // element type: Compound
    e.extend(be_i32(ok_count as i32));
    for _ in 0..ok_count {
        e.push(0); // empty compound = just its End byte
    }
    let bytes = root(&e);
    assert!(parse(&bytes).is_some(), "{ok_count} empty compounds are fine");

    let bomb_count = 5 * 1024 * 1024usize; // above MAX_NODES (4 Mi)
    let mut e = vec![9u8];
    e.extend(be_u16(1));
    e.push(b'q');
    e.push(10);
    e.extend(be_i32(bomb_count as i32));
    for _ in 0..bomb_count {
        e.push(0);
    }
    let bytes = root(&e);
    match parse(&bytes) {
        None => {} // the cap fired
        Some(_) => panic!("{} nodes must exceed the node cap", bomb_count + 2),
    }
}


// ---------------------------------------------------------------------------
// A3/A4: acceptTextures is a BYTE; remove-then-write on save
// ---------------------------------------------------------------------------

fn servers_dat_with(accept_textures: Option<u8>) -> Vec<u8> {
    let mut entry = named_str("ip", b"mc.example.com");
    entry.extend(named_str("name", b"Example"));
    entry.extend(named_str("unknownFutureKey", b"keep me"));
    if let Some(v) = accept_textures {
        entry.extend([1u8]);
        entry.extend(be_u16(14));
        entry.extend_from_slice(b"acceptTextures");
        entry.push(v);
    }
    let mut e = vec![9u8];
    e.extend(be_u16(7));
    e.extend_from_slice(b"servers");
    e.push(10);
    e.extend(be_i32(1));
    e.extend_from_slice(&entry);
    e.push(0);
    root(&e)
}

#[test]
fn accept_textures_byte_survives_read_and_read_modify_write() {
    let bytes = servers_dat_with(Some(1));

    // READ: the entry's acceptTextures=1b is a Byte tag. The byte
    // getter must return it; the int getter must NOT (that mismatch
    // flipped ALWAYS servers to NEVER in the C++ port).
    let tree = parse(&bytes).unwrap();
    let servers = unsafe { pmc_nbt_compound_get(tree.0, 0, b"servers\0".as_ptr() as _, 7) };
    let entry = unsafe { pmc_nbt_list_at(tree.0, servers, 0) };
    let mut b: std::os::raw::c_int = 0;
    assert_eq!(unsafe { pmc_nbt_compound_get_byte(tree.0, entry, b"acceptTextures\0".as_ptr() as _, 14, &mut b) }, 1);
    assert_eq!(b, 1, "the byte getter must read 1b");
    let mut i: i32 = 0;
    assert_eq!(
        unsafe { pmc_nbt_compound_get_int(tree.0, entry, b"acceptTextures\0".as_ptr() as _, 14, &mut i) },
        -1,
        "the int getter must refuse a Byte tag (exactly one tag type, like the old read_int)"
    );
    drop(tree);

    // READ-MODIFY-WRITE through the FFI the way ServersPage does it:
    // copy the entry (unknown keys carried over), the byte survives
    let tree = parse(&bytes).unwrap();
    let out_tree = Tree(unsafe { pmc_nbt_new() });
    let out_list = unsafe { pmc_nbt_list_new(out_tree.0, 0, b"servers\0".as_ptr() as _, 7) };
    let servers = unsafe { pmc_nbt_compound_get(tree.0, 0, b"servers\0".as_ptr() as _, 7) };
    let entry = unsafe { pmc_nbt_list_at(tree.0, servers, 0) };
    let copy = unsafe { pmc_nbt_list_append_compound_copy(out_tree.0, out_list, tree.0, entry) };
    assert!(copy != 0);
    let mut b: std::os::raw::c_int = 0;
    assert_eq!(unsafe { pmc_nbt_compound_get_byte(out_tree.0, copy, b"acceptTextures\0".as_ptr() as _, 14, &mut b) }, 1);
    assert_eq!(b, 1, "acceptTextures must survive the copy");
    let out_bytes = write(&out_tree);
    assert!(out_bytes.windows(14).any(|w| w == b"acceptTextures"));
    assert!(out_bytes.windows(15).any(|w| w == b"unknownFutureKe"), "unknown keys intact");
}

#[test]
fn remove_then_write_actually_removes_the_key() {
    // A4: a save that goes back to ASK (or clears the icon) must REMOVE
    // the key - overwriting known keys alone can never delete one.
    let bytes = servers_dat_with(Some(1));
    let tree = parse(&bytes).unwrap();
    let servers = unsafe { pmc_nbt_compound_get(tree.0, 0, b"servers\0".as_ptr() as _, 7) };
    let entry = unsafe { pmc_nbt_list_at(tree.0, servers, 0) };

    // remove + write + reparse: acceptTextures gone, unknown keys intact
    assert_eq!(unsafe { pmc_nbt_compound_remove(tree.0, entry, b"acceptTextures\0".as_ptr() as _, 14) }, 0);
    let out_bytes = write(&tree);
    assert!(!out_bytes.windows(14).any(|w| w == b"acceptTextures"), "removed key must stay removed");
    assert!(out_bytes.windows(15).any(|w| w == b"unknownFutureKe"), "unknown keys must survive the remove");
    // removing a missing key reports "not present" instead of failing
    assert_eq!(unsafe { pmc_nbt_compound_remove(tree.0, entry, b"acceptTextures\0".as_ptr() as _, 14) }, 1);
}

#[test]
fn failed_append_returns_zero_never_the_root() {
    // A5: handle 0 IS the root compound. A failed append must return
    // 0 so the C++ wrapper can surface an invalid Compound - if the
    // FFI returned something usable, writes would land in the root.
    let tree = Tree(unsafe { pmc_nbt_new() });
    // the root is a compound, not a list: appending to it must fail
    assert_eq!(unsafe { pmc_nbt_list_append_compound(tree.0, 0) }, 0);
    // cross-tree copy onto a non-list fails the same way
    assert_eq!(unsafe { pmc_nbt_list_append_compound_copy(tree.0, 0, tree.0, 0) }, 0);
    // ... and a valid list still works
    let list = unsafe { pmc_nbt_list_new(tree.0, 0, b"servers\0".as_ptr() as _, 7) };
    assert!(unsafe { pmc_nbt_list_append_compound(tree.0, list) } != 0);
}
