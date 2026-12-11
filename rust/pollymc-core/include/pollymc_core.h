/*
 * pollymc_core.h - C ABI of the pollymc-core Rust crate (rust/pollymc-core).
 *
 * Hand-written; keep in sync with the Rust sources under
 * rust/pollymc-core/src/ and the module docs there. All exported
 * symbols are prefixed pmc_.
 *
 * Boundary rules that apply to every function in this header:
 *
 *  - Ownership: memory passed by pointer is *borrowed* for the duration of
 *    the call only, unless a function explicitly documents a destructor
 *    pairing. Opaque handles own their internals and have their own free
 *    functions (pmc_buffer_free, pmc_zip_reader_free, ...). Strings
 *    returned as `const char*` are borrowed from the callee and only stay
 *    valid as documented per function - C++ callers must copy immediately
 *    (QString::fromUtf8 etc.).
 *  - Threads: stateless functions may be called from any thread. Handles
 *    (pmc_zip_reader/pmc_zip_writer/pmc_buffer) are NOT thread-safe; each
 *    belongs to the thread that created it, exactly like the libarchive
 *    objects they replace.
 *  - Errors: no function lets a Rust panic or allocation failure unwind into
 *    C/C++; panics are caught (and the crate aborts on panic in its build
 *    profiles). Invalid arguments yield the documented error value instead.
 *  - Callbacks: they cross a C ABI boundary and must not throw exceptions.
 *  - Strings: UTF-8 pointer + length pairs never include a terminator;
 *    NULL with length 0 is the empty string, NULL with a non-zero length
 *    is an invalid argument.
 */

#ifndef POLLYMC_CORE_H
#define POLLYMC_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==========================================================================
 * murmur2 - CurseForge fingerprint hash (replaces the hash core of
 * libraries/murmur2; the C++ facade Murmur2::hash() now calls this).
 * ========================================================================== */

/*
 * Callback trio mirroring Murmur2::Reader (libraries/murmur2/src/MurmurHash2.h):
 *
 *   read:   copy at most n bytes into buf and return how many were copied
 *           (same contract as Reader::read; <= 0 means "nothing was read").
 *   eof:    true when the stream is exhausted (Reader::eof).
 *   reset:  rewind to the beginning (Reader::goToBeginning).
 *
 * All three callbacks receive the same caller-defined `user` pointer.
 */
typedef int pmc_murmur2_read_fn(void* user, char* buf, int n);
typedef bool pmc_murmur2_eof_fn(void* user);
typedef void pmc_murmur2_reset_fn(void* user);

typedef struct pmc_murmur2_reader {
    pmc_murmur2_read_fn* read;   /* required, may not be NULL */
    pmc_murmur2_eof_fn* eof;     /* required, may not be NULL */
    pmc_murmur2_reset_fn* reset; /* required, may not be NULL */
    void* user;                  /* passed to every callback above */
} pmc_murmur2_reader;

/*
 * Byte filter, mirroring the filter_out argument of Murmur2::hash(): return
 * true to exclude `byte` from the hash. NULL keeps every byte.
 */
typedef bool pmc_murmur2_filter_fn(void* user, char byte);

/*
 * Streamed Murmur2 hash (CurseForge fingerprint variant: fixed seed 1).
 *
 * Bit-for-bit identical to the previous pure-C++ Murmur2::hash(): the stream
 * is read twice (one pass to count the unfiltered length, one pass to mix),
 * filtered bytes contribute neither length nor data, and the length wraps at
 * 32 bits.
 *
 *   reader      callbacks, driven exactly like the old C++ loop; read is
 *               called with at most `buffer_size` per call.
 *   buffer_size read chunk size (the C++ default was 4 MiB); must be > 0 -
 *               with 0 the call loops forever, exactly as before.
 *   filter      optional byte filter (NULL = keep everything). `filter_user`
 *               is only ever touched when `filter` is non-NULL.
 *
 * Returns the 32-bit hash, or 0 if `reader` is NULL, a callback pointer is
 * NULL, or an internal error occurred. (A genuine hash may of course also be
 * 0.)
 */
uint32_t pmc_murmur2_hash(const pmc_murmur2_reader* reader,
                          size_t buffer_size,
                          pmc_murmur2_filter_fn* filter,
                          void* filter_user);

/* ==========================================================================
 * gzip (replaces the zlib core of launcher/GZip.cpp; see src/gzip.rs)
 * ========================================================================== */

/*
 * Error/status codes of the streaming reader below. The values are the
 * public zlib constants the old GZip::readGzFileByBlocks() switched over
 * (Z_OK=0, Z_ERRNO=-1, Z_DATA_ERROR=-3, Z_MEM_ERROR=-4), so the existing
 * zerr() translation in GZip.cpp keeps working unchanged.
 */
#define PMC_GZIP_OK 0             /* success (or callback stopped the stream) */
#define PMC_GZIP_ERRNO (-1)       /* the file could not be opened or read */
#define PMC_GZIP_DATA_ERROR (-3)  /* not gzip / corrupt / truncated data */
#define PMC_GZIP_MEM_ERROR (-4)   /* out of memory */

/*
 * A heap buffer of bytes returned by the FFI. Owned by the caller; free
 * with pmc_buffer_free(). data is never NULL for a non-NULL buffer, even
 * when len is 0.
 */
typedef struct pmc_buffer {
    uint8_t* data;
    size_t len;
} pmc_buffer;

void pmc_buffer_free(pmc_buffer* buf);

/*
 * GZip::unzip core: decompress the FIRST gzip member of data (the old
 * zlib loop used windowBits = 16 + MAX_WBITS and stopped at the first
 * Z_STREAM_END: trailing members/garbage are ignored, truncated or CRC-
 * corrupt input fails). Returns NULL on failure; on success the caller
 * owns the returned buffer. data is borrowed for the call only.
 */
pmc_buffer* pmc_gzip_inflate(const uint8_t* data, size_t len);

/*
 * GZip::zip core: compress data into one valid gzip member at zlib's
 * default level (6). The empty-input special case of GZip::zip stays in
 * the C++ wrapper. Returns NULL on failure; the caller owns the buffer.
 */
pmc_buffer* pmc_gzip_deflate(const uint8_t* data, size_t len);

/*
 * Block callback of the streaming reader below: return false to stop
 * early (which reports success, mirroring the old inf() loop). data is
 * only valid for the duration of the callback.
 */
typedef bool pmc_gzip_block_fn(void* user, const uint8_t* data, size_t len);

/*
 * GZip::readGzFileByBlocks core: stream the first gzip member of the
 * UTF-8 file at path through block in 16 KiB chunks. Returns one of the
 * PMC_GZIP_* codes above. path is borrowed for the call only.
 */
int pmc_gzip_inflate_file_by_blocks(const char* path, size_t path_len, void* user, pmc_gzip_block_fn* block);

/* ==========================================================================
 * zip (replaces the libarchive core of launcher/archive/ArchiveReader.cpp,
 * launcher/archive/ArchiveWriter.cpp and launcher/MMCZip.cpp; see
 * src/zip.rs). Supported: zip with deflate/stored entries, zip64 in and
 * out. NOT supported (rejected with an error, see src/zip.rs docs):
 * other container formats, non-deflate zip compression methods,
 * encrypted archives.
 * ========================================================================== */

typedef struct pmc_zip_reader pmc_zip_reader;
typedef struct pmc_zip_writer pmc_zip_writer;

/*
 * Metadata of the reader's current entry. name and link_target are UTF-8
 * and borrowed from the reader: they stay valid only until the next call
 * on that reader (next/seek/read/extract) or until it is freed - copy
 * them immediately. link_target is NULL unless the entry is a symlink
 * (zip stores the target as the entry data). mode carries unix
 * st_mode-style bits (synthesized 0100644/040755 for DOS-created zips);
 * is_file mirrors the old File::isFile() (AE_IFREG).
 */
typedef struct pmc_zip_entry {
    const char* name;
    const char* link_target; /* NULL when not a symlink entry */
    uint64_t size;           /* uncompressed size from the central directory */
    int64_t mtime_sec;       /* unix seconds (extended timestamp field if present, DOS time otherwise) */
    int32_t mtime_nsec;      /* always 0 (kept for future parity) */
    uint32_t mode;           /* unix st_mode-style bits incl. file type */
    bool is_dir;
    bool is_file;
    bool is_symlink;
    bool is_hardlink;        /* tar hard links only; always false for zip */
} pmc_zip_entry;

/*
 * ArchiveReader::openFile equivalent: open an archive for reading.
 * The format is detected from the file's magic bytes, never its
 * extension: zip (deflate/stored/zip64, including junk-prefixed
 * self-extractor zips), plain tar, or gzip-compressed tar (.tar.gz /
 * .tgz - Java runtime downloads are tarballs on every non-Windows
 * runtimeOS). NULL on failure (cannot open, unsupported format).
 * Free with pmc_zip_reader_free. path is UTF-8, borrowed for the call
 * only.
 */
pmc_zip_reader* pmc_zip_reader_open(const char* path, size_t path_len);

/* Free a reader (NULL allowed). */
void pmc_zip_reader_free(pmc_zip_reader* reader);

/*
 * ArchiveReader::File::readNextHeader equivalent: advance to the next
 * entry. Returns 1 and fills *out, 0 at the end of the archive, or -1 on
 * a read error (iteration stops; the text is in pmc_zip_reader_last_error).
 * out is borrowed for the call only and may be NULL to just advance.
 */
int pmc_zip_reader_next(pmc_zip_reader* reader, pmc_zip_entry* out);

/*
 * Snapshot of the current entry (after a successful next/seek): fills
 * *out and returns 1, or returns 0 when no entry is current. out is
 * borrowed for the call only.
 */
int pmc_zip_reader_current(pmc_zip_reader* reader, pmc_zip_entry* out);

/*
 * ArchiveReader::goToFile equivalent: seek to the first entry whose name
 * is exactly name (byte-exact, case-sensitive like the old filename ==
 * comparison). Returns 1 and makes that entry current, or 0 when not
 * found. name is borrowed for the call only.
 */
int pmc_zip_reader_seek(pmc_zip_reader* reader, const char* name, size_t name_len);

/*
 * Last error text ("" when none). Borrowed from the reader; copy it
 * immediately. Mirrors the old File::error()/archive_error_string().
 */
const char* pmc_zip_reader_last_error(pmc_zip_reader* reader);

/*
 * ArchiveReader::File::readAll equivalent: read the whole current entry
 * into a buffer (small entries only - the whole entry ends up in memory,
 * like readAll). The buffer is stored through *out; it is NULL only on a
 * failed allocation or invalid argument. On a read failure the buffer
 * holds the partial data and *out_status (when not NULL) is non-zero,
 * exactly like readAll returned partial data with a warning. Free the
 * buffer with pmc_buffer_free.
 */
void pmc_zip_reader_read_current(pmc_zip_reader* reader, pmc_buffer** out, int* out_status);

/* ==========================================================================
 * zip writing (ArchiveWriter equivalent) */

/*
 * ArchiveWriter::open equivalent: create a new zip at path (truncating).
 * NULL on failure. Free with pmc_zip_writer_free, which finalizes the
 * archive unless pmc_zip_writer_close already did (the old ArchiveWriter
 * destructor called close() too).
 */
pmc_zip_writer* pmc_zip_writer_open(const char* path, size_t path_len);

/* Free a writer (NULL allowed). */
void pmc_zip_writer_free(pmc_zip_writer* writer);

/*
 * ArchiveWriter::addFile(fileName, fileDest) equivalent: add a file from
 * the filesystem, preserving mtime/permissions; symlinks are stored as
 * symlink entries. 0 on success, -1 on failure (reason in
 * pmc_zip_writer_last_error). Both strings are borrowed.
 */
int pmc_zip_writer_add_file(pmc_zip_writer* writer, const char* fs_path, size_t fs_path_len,
                            const char* dest_name, size_t dest_name_len);

/*
 * ArchiveWriter::addFile(fileDest, data) equivalent (perm 0644, no
 * mtime - DOS epoch, like the old entry which set none). 0/-1 as above.
 */
int pmc_zip_writer_add_bytes(pmc_zip_writer* writer, const char* dest_name, size_t dest_name_len,
                             const uint8_t* data, size_t len);

/*
 * ArchiveWriter::addFile(ArchiveReader::File*) equivalent: copy the
 * reader's CURRENT entry into the writer (re-deflated, like the old
 * libarchive copy; stored entries included). dest_name NULL or empty
 * keeps the entry's own name. 0/-1 as above. reader is borrowed, not
 * consumed.
 */
int pmc_zip_writer_add_from_reader(pmc_zip_writer* writer, pmc_zip_reader* reader,
                                   const char* dest_name, size_t dest_name_len);

/*
 * ArchiveWriter::close() equivalent: write the central directory and
 * finalize. 0 on success, -1 on failure. Idempotent.
 */
int pmc_zip_writer_close(pmc_zip_writer* writer);

/*
 * Last error text of the writer ("" when none). Borrowed; copy it.
 */
const char* pmc_zip_writer_last_error(pmc_zip_writer* writer);

/* ==========================================================================
 * zip extraction (replaces ArchiveWriter::createDiskWriter() +
 * ArchiveReader::File::writeFile(archive*, ...)). */

/*
 * Extract the reader's CURRENT entry to dest_path with the security
 * policy of the old disk writer (ARCHIVE_EXTRACT_TIME | PERM |
 * SECURE_NODOTDOT | SECURE_SYMLINKS + the willEscapeRoot() check):
 *
 *  - rejects destinations with ".." components (in '/' or '\'
 *    separated form);
 *  - rejects destinations outside root when a root is given;
 *  - rejects symlink targets that are absolute, contain "..", or
 *    resolve outside the root (zip-slip);
 *  - refuses to write through symlinked directories;
 *  - restores mtime and permissions where the platform allows.
 *
 * root NULL (or root_len 0) = no root check (the MMCZip::extractFile
 * case of the old API, which passed no root to writeFile; the SECURE_
 * flags still applied). Returns 0 on success, -1 on failure with the
 * reason in pmc_zip_reader_last_error. Both strings are borrowed.
 */
int pmc_zip_extract_current(pmc_zip_reader* reader, const char* dest_path, size_t dest_path_len,
                            const char* root, size_t root_len);

/* ==========================================================================
 * NBT (replaces libraries/libnbtplusplus for World.cpp level.dat and
 * ServersPage.cpp servers.dat; Rust side in src/nbt.rs).
 *
 * The tree is opaque and owned by Rust; nodes are addressed by opaque
 * uint32_t handles that stay valid for the lifetime of the tree (a
 * removed or replaced node only orphans its old handle, it never moves
 * another). Handles are only meaningful for the tree they came from.
 * Strings are raw bytes (NBT is modified UTF-8 and hostile files may
 * contain invalid bytes); compound keys serialize sorted, matching the
 * old std::map-based writer byte for byte. The data is expected
 * UNcompressed: level.dat goes through GZip first. */

typedef struct pmc_nbt pmc_nbt;

/* NBT tag type ids, also returned by pmc_nbt_node_type. */
enum {
    PMC_NBT_END = 0,
    PMC_NBT_BYTE = 1,
    PMC_NBT_SHORT = 2,
    PMC_NBT_INT = 3,
    PMC_NBT_LONG = 4,
    PMC_NBT_FLOAT = 5,
    PMC_NBT_DOUBLE = 6,
    PMC_NBT_BYTE_ARRAY = 7,
    PMC_NBT_STRING = 8,
    PMC_NBT_LIST = 9,
    PMC_NBT_COMPOUND = 10,
    PMC_NBT_INT_ARRAY = 11,
    PMC_NBT_LONG_ARRAY = 12
};

/*
 * Parse uncompressed NBT bytes. Returns NULL on failure with
 * *out_error (when non-NULL) set to a freshly allocated buffer the
 * caller frees with pmc_buffer_free. Root must be a compound (the old
 * nbt::io::read_compound contract); nesting depth is limited to 512
 * (Minecraft's own limit); no length from the input is trusted for
 * allocation. Trailing data after the root tag is ignored, like the
 * old reader.
 */
pmc_nbt* pmc_nbt_parse(const char* data, size_t len, pmc_buffer** out_error);

/* An empty tree: root compound with an empty name. Free with
 * pmc_nbt_free. */
pmc_nbt* pmc_nbt_new(void);
void pmc_nbt_free(pmc_nbt* tree);

/* Serialize (root name included). 0 on success (*out is a buffer to
 * free with pmc_buffer_free), -1 on failure (pmc_nbt_last_error). */
int pmc_nbt_write(pmc_nbt* tree, pmc_buffer** out);
const char* pmc_nbt_last_error(const pmc_nbt* tree);

/* The root compound's handle (always 0) and the root tag's name. */
uint32_t pmc_nbt_root(const pmc_nbt* tree);
void pmc_nbt_root_name(const pmc_nbt* tree, pmc_buffer** out);

/* Tag type id (PMC_NBT_*) of a node, -1 for an invalid handle. */
int pmc_nbt_node_type(const pmc_nbt* tree, uint32_t handle);

/* Handle of a compound's child `key`, 0 when missing or the parent is
 * not a compound. */
uint32_t pmc_nbt_compound_get(const pmc_nbt* tree, uint32_t handle,
                              const char* key, size_t key_len);

/* Typed child getters: 1 = found (*out written), 0 = key missing,
 * -1 = present but wrong type / invalid handle. Floats/doubles come
 * out as raw IEEE bit patterns so NaN payloads survive exactly.
 * get_string/get_array hand out owned buffers (raw bytes for strings;
 * big-endian data for the array types). */
int pmc_nbt_compound_get_byte(const pmc_nbt* tree, uint32_t handle,
                              const char* key, size_t key_len, int* out);
int pmc_nbt_compound_get_int(const pmc_nbt* tree, uint32_t handle,
                             const char* key, size_t key_len, int32_t* out);
int pmc_nbt_compound_get_long(const pmc_nbt* tree, uint32_t handle,
                              const char* key, size_t key_len, int64_t* out);
int pmc_nbt_compound_get_float_bits(const pmc_nbt* tree, uint32_t handle,
                                     const char* key, size_t key_len, uint32_t* out);
int pmc_nbt_compound_get_double_bits(const pmc_nbt* tree, uint32_t handle,
                                      const char* key, size_t key_len, uint64_t* out);
int pmc_nbt_compound_get_string(const pmc_nbt* tree, uint32_t handle,
                                 const char* key, size_t key_len, pmc_buffer** out);
int pmc_nbt_compound_get_array(const pmc_nbt* tree, uint32_t handle,
                               const char* key, size_t key_len, pmc_buffer** out);

/* Typed child setters (replace or insert). 0 on success, -1 when the
 * parent is not a compound. */
int pmc_nbt_compound_put_byte(pmc_nbt* tree, uint32_t handle,
                              const char* key, size_t key_len, int8_t value);
int pmc_nbt_compound_put_int(pmc_nbt* tree, uint32_t handle,
                             const char* key, size_t key_len, int32_t value);
int pmc_nbt_compound_put_long(pmc_nbt* tree, uint32_t handle,
                              const char* key, size_t key_len, int64_t value);
int pmc_nbt_compound_put_string(pmc_nbt* tree, uint32_t handle,
                                const char* key, size_t key_len,
                                const char* value, size_t value_len);

/* Remove a key from a compound: 0 = removed, 1 = not present,
 * -1 = invalid. */
int pmc_nbt_compound_remove(pmc_nbt* tree, uint32_t handle,
                            const char* key, size_t key_len);

/* List access: length (-1 when not a list), item handle (0 when out of
 * range), a new (or replaced) empty list child, a new empty compound
 * appended to a list, and a deep copy of a compound from (possibly)
 * another tree appended to a list - the servers.dat read-modify-write
 * uses it so unknown keys survive. */
int pmc_nbt_list_len(const pmc_nbt* tree, uint32_t handle);
uint32_t pmc_nbt_list_at(const pmc_nbt* tree, uint32_t handle, int index);
uint32_t pmc_nbt_list_new(pmc_nbt* tree, uint32_t handle,
                          const char* key, size_t key_len);
uint32_t pmc_nbt_list_append_compound(pmc_nbt* tree, uint32_t handle);
uint32_t pmc_nbt_list_append_compound_copy(pmc_nbt* tree, uint32_t handle,
                                           const pmc_nbt* src, uint32_t src_handle);

/* ==========================================================================
 * mod metadata readers (replaces the ModUtils parsers in launcher/
 * minecraft/mod/tasks/LocalModParseTask.cpp; Rust side in src/modmeta.rs).
 *
 * Every parser returns an OPAQUE, Rust-owned result handle that carries
 * the fields the C++ wrapper copies into ModDetails. Field pointers are
 * borrowed: they stay valid until the next getter call on the same
 * handle or until pmc_modmeta_free. Lists are count + at(i) getters;
 * empty index -> "". Licenses come back in two shapes (the C++ side
 * builds ModLicense, including its QUrl rules). */

typedef struct pmc_modmeta pmc_modmeta;

/* One parser per metadata format; bytes in (the raw file contents),
 * result out. NULL only on allocation failure - parse errors are part
 * of the result, like the old code returning partially filled
 * ModDetails. data is borrowed for the call only. */
pmc_modmeta* pmc_modmeta_parse_mcmod_info(const char* data, size_t len);
pmc_modmeta* pmc_modmeta_parse_mcmod_toml(const char* data, size_t len);
pmc_modmeta* pmc_modmeta_parse_fabric(const char* data, size_t len);
pmc_modmeta* pmc_modmeta_parse_quilt(const char* data, size_t len);
pmc_modmeta* pmc_modmeta_parse_forge_ini(const char* data, size_t len);
pmc_modmeta* pmc_modmeta_parse_litemod(const char* data, size_t len);
/* nilmods need the file name: the mod id is derived from it */
pmc_modmeta* pmc_modmeta_parse_nilmod(const char* data, size_t len,
                                       const char* fname, size_t fname_len);

/* ReadAllTOMLModIds: every [[mods]] modId, NUL-separated, in one
 * buffer to free with pmc_buffer_free. 0 on success, -1 on a bad
 * pointer (an unparsable file yields an empty buffer, like the old
 * code returned an empty list). */
int pmc_modmeta_all_toml_mod_ids(const char* data, size_t len, pmc_buffer** out);

/* ReadNestedModInfo: 1 = recognized (both out buffers set, free with
 * pmc_buffer_free), 0 = not a readable format / did not parse. */
int pmc_modmeta_nested_mod_info(const char* data, size_t len,
                                const char* fname, size_t fname_len,
                                pmc_buffer** id_out, pmc_buffer** version_out);

void pmc_modmeta_free(pmc_modmeta* meta);

/* Status/warning channel so the C++ wrappers reproduce the old
 * qWarnings byte-for-byte: */
enum {
    PMC_MODMETA_OK = 0,
    PMC_MODMETA_TOML_NO_MODS_ARRAY = 1,   /* "Couldn't find [[mods]] array!" */
    PMC_MODMETA_TOML_NO_MODS_ENTRY = 2,   /* "[[mods]] didn't have an element at index 0!" */
    PMC_MODMETA_TOML_MODS_NOT_A_TABLE = 3, /* "[[mods]] was not a table!" */
    PMC_MODMETA_MCMODINFO_VERSION = 4    /* 'modListVersion' is not 2 (warning only) */
};
int pmc_modmeta_status(const pmc_modmeta* meta);
/* the version value the old mcmod.info warning printed */
int pmc_modmeta_reported_version(const pmc_modmeta* meta);
/* the quilt requireXxx failure text ("" when none), for the old
 * "Unable to parse mod info:" qWarning */
const char* pmc_modmeta_quilt_error(pmc_modmeta* meta);

/* Scalar fields, all borrowed pointers. */
const char* pmc_modmeta_mod_id(pmc_modmeta* meta);
const char* pmc_modmeta_name(pmc_modmeta* meta);
const char* pmc_modmeta_version(pmc_modmeta* meta);
const char* pmc_modmeta_mcversion(pmc_modmeta* meta);
const char* pmc_modmeta_homeurl(pmc_modmeta* meta);
const char* pmc_modmeta_description(pmc_modmeta* meta);
const char* pmc_modmeta_issue_tracker(pmc_modmeta* meta);
const char* pmc_modmeta_icon_file(pmc_modmeta* meta);

/* List fields: count (-1 for NULL) + borrowed entry pointer. */
int pmc_modmeta_authors_count(const pmc_modmeta* meta);
const char* pmc_modmeta_author_at(pmc_modmeta* meta, int index);
int pmc_modmeta_dependencies_count(const pmc_modmeta* meta);
const char* pmc_modmeta_dependency_at(pmc_modmeta* meta, int index);
int pmc_modmeta_breaks_count(const pmc_modmeta* meta);
const char* pmc_modmeta_break_at(pmc_modmeta* meta, int index);

/* Dependency ranges: (id, range) pairs by index. */
int pmc_modmeta_dependency_ranges_count(const pmc_modmeta* meta);
const char* pmc_modmeta_dependency_range_id_at(pmc_modmeta* meta, int index);
const char* pmc_modmeta_dependency_range_at(pmc_modmeta* meta, int index);

/* Licenses: each entry is either a raw string (build ModLicense(raw) in
 * C++, which re-runs the QUrl split there) or the four fields. */
int pmc_modmeta_licenses_count(const pmc_modmeta* meta);
int pmc_modmeta_license_is_raw(const pmc_modmeta* meta, int index); /* 1 raw, 0 fields, -1 oob */
const char* pmc_modmeta_license_raw_at(pmc_modmeta* meta, int index);
const char* pmc_modmeta_license_name_at(pmc_modmeta* meta, int index);
const char* pmc_modmeta_license_id_at(pmc_modmeta* meta, int index);
const char* pmc_modmeta_license_url_at(pmc_modmeta* meta, int index);
const char* pmc_modmeta_license_description_at(pmc_modmeta* meta, int index);

/* ==========================================================================
 * FlexVer version comparison (replaces the parser and both comparators
 * of launcher/Version.{h,cpp}; Rust side in src/versions.rs). The C++
 * Version class keeps its public API and holds one of these handles. */

typedef struct pmc_flexver pmc_flexver;

/* Parse a version string (the UTF-8 bytes of the QString). Only an
 * allocation failure returns NULL: a garbage string simply produces
 * textual sections, exactly like the original parse(). data is
 * borrowed for the call only. */
pmc_flexver* pmc_flexver_new(const char* data, size_t len);
pmc_flexver* pmc_flexver_clone(const pmc_flexver* ver);
void pmc_flexver_free(pmc_flexver* ver);

/* Version::operator<=>: -1 / 0 / +1. NULL handles compare as the
 * empty (default-constructed) version. */
int pmc_flexver_compare(const pmc_flexver* a, const pmc_flexver* b);

/* the QDebug printer iterates the parsed section values */
int pmc_flexver_sections_count(const pmc_flexver* ver);
/* UTF-8 text of section `index` ("" when out of range); free with
 * pmc_buffer_free. 0 on success, -1 on a bad pointer. */
int pmc_flexver_section_value_at(pmc_flexver* ver, int index, pmc_buffer** out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* POLLYMC_CORE_H */
