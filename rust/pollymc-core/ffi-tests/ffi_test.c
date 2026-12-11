/* ffi_test.c - standalone C test for the pollymc_core C ABI (Phase 2).
 *
 * Proves that the hand-written header (rust/pollymc-core/include/
 * pollymc_core.h) and the zip/gzip FFI work without any Qt around: a plain
 * C compiler, the staticlib and the system libs the Rust std needs.
 *
 * Build (from the repo root, after `cargo build`):
 *   cc rust/pollymc-core/ffi-tests/ffi_test.c \
 *      -I rust/pollymc-core/include \
 *      target/debug/libpollymc_core.a -lpthread -ldl -lm -o /tmp/ffi_test
 * (adjust the .a path to the build profile used; -lpthread -ldl -lm are
 * the system libs Rust's std needs on Linux - the same list
 * cmake/RustCore.cmake links). On Windows/MSYS2 use the .a from the
 * matching cargo target triple and drop the system libs.
 *
 * Every check aborts with a message; reaching the final "ALL C FFI TESTS
 * PASSED" line means the whole cycle worked.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h> /* access, R_OK/X_OK for the tar exec-bit check */

#include "pollymc_core.h"

static int failures = 0;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);    \
            failures++;                                                      \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static void write_file(const char* path, const char* data, size_t len)
{
    FILE* f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(2);
    }
    if (len && fwrite(data, 1, len, f) != len) {
        perror("fwrite");
        exit(2);
    }
    fclose(f);
}

/* typed block callback for the streaming tests */
/* typed block callback for the streaming test */
static size_t g_collected_len;
static char g_collected[128];
static bool collect_block(void* user, const uint8_t* data, size_t len)
{
    (void)user;
    if (g_collected_len + len > sizeof(g_collected))
        return false; /* stop */
    memcpy(g_collected + g_collected_len, data, len);
    g_collected_len += len;
    return true;
}


static int test_gzip(void)
{
    const char* payload = "minecraft level dat payload - C test";
    size_t payload_len = strlen(payload);

    /* deflate -> valid gzip member */
    pmc_buffer* compressed = pmc_gzip_deflate((const uint8_t*)payload, payload_len);
    CHECK(compressed != NULL, "pmc_gzip_deflate failed");
    CHECK(compressed->len > 10, "gzip member too small");
    CHECK(compressed->data[0] == 0x1f && compressed->data[1] == 0x8b && compressed->data[2] == 0x08,
          "gzip magic missing");

    /* inflate round trip */
    pmc_buffer* back = pmc_gzip_inflate(compressed->data, compressed->len);
    CHECK(back != NULL, "pmc_gzip_inflate failed");
    CHECK(back->len == payload_len && memcmp(back->data, payload, payload_len) == 0,
          "gzip round trip mismatch");
    pmc_buffer_free(back);

    /* corruption must fail, not return garbage */
    pmc_buffer* bad = pmc_gzip_inflate(compressed->data, compressed->len - 4);
    CHECK(bad == NULL, "truncated gzip must be rejected");
    bad = pmc_gzip_inflate(NULL, 0);
    CHECK(bad != NULL && bad->len == 0, "empty input in C means empty member");
    if (bad)
        pmc_buffer_free(bad);
    pmc_buffer_free(compressed);

    /* streaming reader over a file: missing file -> ERRNO, valid file -> OK.
     * (The block callback is required; a NULL one is an invalid argument
     * and reported as DATA_ERROR before the file is even opened.) */
    CHECK(pmc_gzip_inflate_file_by_blocks("/nonexistent-PMC-test.gz", strlen("/nonexistent-PMC-test.gz"),
                                           NULL, collect_block) == PMC_GZIP_ERRNO,
          "missing file must be Z_ERRNO");

    const char* gz_path = "/tmp/pmc_ffi_test_payload.gz";
    const char text[] = "first line\nsecond line\n";
    pmc_buffer* member = pmc_gzip_deflate((const uint8_t*)text, sizeof(text) - 1);
    CHECK(member != NULL, "deflate for file test failed");
    write_file(gz_path, (const char*)member->data, member->len);
    pmc_buffer_free(member);

    /* the streaming behaviour itself is covered by test_gzip_stream below */
    return 0;
}

static int test_gzip_stream(void)
{
    const char* gz_path = "/tmp/pmc_ffi_test_payload.gz";
    const char text[] = "first line\nsecond line\n";
    pmc_buffer* member = pmc_gzip_deflate((const uint8_t*)text, sizeof(text) - 1);
    CHECK(member != NULL, "deflate failed");
    write_file(gz_path, (const char*)member->data, member->len);
    pmc_buffer_free(member);

    g_collected_len = 0;
    int st = pmc_gzip_inflate_file_by_blocks(gz_path, strlen(gz_path), NULL, collect_block);
    CHECK(st == PMC_GZIP_OK, "streaming must report OK");
    CHECK(g_collected_len == sizeof(text) - 1 && memcmp(g_collected, text, g_collected_len) == 0,
          "streamed data mismatch");
    return 0;
}

static int test_zip_write_read(void)
{
    const char* zip_path = "/tmp/pmc_ffi_test.zip";

    /* writer: bytes entry + a file from disk */
    write_file("/tmp/pmc_ffi_test_disk.txt", "from disk", 9);

    pmc_zip_writer* w = pmc_zip_writer_open(zip_path, strlen(zip_path));
    CHECK(w != NULL, "pmc_zip_writer_open failed");

    CHECK(pmc_zip_writer_add_bytes(w, "bytes.txt", strlen("bytes.txt"),
                                   (const uint8_t*)"from bytes", 10) == 0,
          "add_bytes failed");
    CHECK(pmc_zip_writer_add_file(w, "/tmp/pmc_ffi_test_disk.txt", strlen("/tmp/pmc_ffi_test_disk.txt"),
                                  "disk.txt", strlen("disk.txt")) == 0,
          "add_file failed");
    /* duplicate entry names are allowed in zip (the old code did not
     * check either); not tested here */

    /* An archive whose central directory has not been written yet is
     * not a readable zip. (The old libarchive reader streamed local
     * headers and could partially read such a file; the central-directory
     * based port cannot. No launcher code path ever does this - readers
     * and writers in the launcher always work on different files.) */
    pmc_zip_reader* premature = pmc_zip_reader_open(zip_path, strlen(zip_path));
    CHECK(premature == NULL, "incomplete archive must not open");
    pmc_zip_reader_free(premature);

    CHECK(pmc_zip_writer_close(w) == 0, "close failed");
    CHECK(pmc_zip_writer_close(w) == 0, "close must be idempotent");
    pmc_zip_writer_free(w);

    /* full reader cycle */
    pmc_zip_reader* rd = pmc_zip_reader_open(zip_path, strlen(zip_path));
    CHECK(rd != NULL, "pmc_zip_reader_open failed");

    pmc_zip_entry entry;
    int seen = 0;
    int found_bytes = 0, found_disk = 0;
    while (pmc_zip_reader_next(rd, &entry) == 1) {
        seen++;
        if (strcmp(entry.name, "bytes.txt") == 0) {
            found_bytes = 1;
            CHECK(entry.is_file, "bytes.txt must be a file");
            CHECK(!entry.is_dir && !entry.is_symlink && !entry.is_hardlink, "wrong entry type flags");
            CHECK(entry.size == 10, "wrong size");
            CHECK(entry.mode != 0, "mode must be synthesized for bytes entries");
        } else if (strcmp(entry.name, "disk.txt") == 0) {
            found_disk = 1;
            CHECK(entry.is_file, "disk.txt must be a file");
            CHECK(entry.size == 9, "wrong size");
        }
    }
    CHECK(seen == 2, "expected exactly two entries");
    CHECK(found_bytes && found_disk, "entry names wrong");

    /* seek + readAll */
    CHECK(pmc_zip_reader_seek(rd, "bytes.txt", strlen("bytes.txt")) == 1, "seek failed");
    int status = -1;
    pmc_buffer* data = NULL;
    pmc_zip_reader_read_current(rd, &data, &status);
    CHECK(data != NULL && status == 0, "read_current failed");
    CHECK(data->len == 10 && memcmp(data->data, "from bytes", 10) == 0, "readAll content wrong");
    pmc_buffer_free(data);

    /* seek is byte-exact */
    CHECK(pmc_zip_reader_seek(rd, "BYTES.TXT", strlen("BYTES.TXT")) == 0, "seek must be case sensitive");
    CHECK(pmc_zip_reader_seek(rd, "bytes.txt", strlen("bytes.txt")) == 1, "re-seek failed");

    /* extraction with a root */
    const char* root = "/tmp/pmc_ffi_test_extract";
    (void)system("rm -rf /tmp/pmc_ffi_test_extract && mkdir -p /tmp/pmc_ffi_test_extract");
    const char* dest = "/tmp/pmc_ffi_test_extract/renamed.txt";
    CHECK(pmc_zip_extract_current(rd, dest, strlen(dest), root, strlen(root)) == 0,
          "extraction failed");
    CHECK(pmc_zip_reader_last_error(rd)[0] == '\0', "no error expected after success");

    /* read the extracted file back through plain stdio */
    FILE* f = fopen(dest, "rb");
    CHECK(f != NULL, "extracted file missing");
    char buf[32] = {0};
    size_t got = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    CHECK(got == 10 && strcmp(buf, "from bytes") == 0, "extracted content wrong");

    /* zip-slip: a hostile destination must be rejected */
    const char* evil = "/tmp/pmc_ffi_test_extract/../escaped.txt";
    CHECK(pmc_zip_extract_current(rd, evil, strlen(evil), root, strlen(root)) == -1,
          "dotdot destination must be rejected");
    CHECK(strcmp(pmc_zip_reader_last_error(rd), "file outside the target folder") == 0,
          "wrong rejection reason");
    FILE* esc = fopen("/tmp/pmc_ffi_test_escaped.txt", "rb");
    CHECK(esc == NULL, "nothing may escape the root");
    if (esc)
        fclose(esc);

    pmc_zip_reader_free(rd);

    /* not a zip: open must fail, not crash */
    write_file("/tmp/pmc_ffi_test_notzip.bin", "definitely not a zip file", 24);
    pmc_zip_reader* bad = pmc_zip_reader_open("/tmp/pmc_ffi_test_notzip.bin", strlen("/tmp/pmc_ffi_test_notzip.bin"));
    CHECK(bad == NULL, "non-zip must not open");
    pmc_zip_reader_free(NULL); /* NULL handles are allowed everywhere */
    pmc_zip_writer_free(NULL);
    return 0;
}

static int test_zip_merge(void)
{
    /* mergeZipFiles pattern: copy entries from one archive into a new one */
    const char* src = "/tmp/pmc_ffi_test.zip";
    const char* dst = "/tmp/pmc_ffi_test_merged.zip";
    (void)system("rm -f /tmp/pmc_ffi_test_merged.zip");

    pmc_zip_writer* w = pmc_zip_writer_open(dst, strlen(dst));
    CHECK(w != NULL, "merge writer open failed");
    pmc_zip_reader* r = pmc_zip_reader_open(src, strlen(src));
    CHECK(r != NULL, "merge reader open failed");

    pmc_zip_entry entry;
    while (pmc_zip_reader_next(r, &entry) == 1) {
        CHECK(pmc_zip_writer_add_from_reader(w, r, NULL, 0) == 0, "copy entry failed");
    }
    CHECK(pmc_zip_writer_close(w) == 0, "merge close failed");

    /* verify the copy */
    pmc_zip_reader* check = pmc_zip_reader_open(dst, strlen(dst));
    CHECK(check != NULL, "merged archive not readable");
    int count = 0;
    while (pmc_zip_reader_next(check, &entry) == 1)
        count++;
    CHECK(count == 2, "merged archive must contain both entries");
    CHECK(pmc_zip_reader_seek(check, "disk.txt", strlen("disk.txt")) == 1, "seek in merged");
    int status = 0;
    pmc_buffer* data = NULL;
    pmc_zip_reader_read_current(check, &data, &status);
    CHECK(status == 0 && data && data->len == 9 && memcmp(data->data, "from disk", 9) == 0,
          "merged content wrong");
    pmc_buffer_free(data);

    pmc_zip_reader_free(check);
    pmc_zip_reader_free(r);
    pmc_zip_writer_free(w);
    return 0;
}

/* Build a minimal plain tar by hand (one 512-byte header per entry,
 * data padded to 512) - a file entry and a trailing directory entry,
 * followed by the two zero end blocks. Plain tar in C because gzip
 * compression is not available without a library; the gzip layer is
 * covered by the Rust test suite. */
static void tar_header(unsigned char* block, const char* name, char type, unsigned int mode,
                       unsigned int size)
{
    unsigned int i, sum = 0;
    memset(block, 0, 512);
    snprintf((char*)block, 100, "%s", name);          /* name */
    snprintf((char*)block + 100, 8, "%07o", mode);     /* mode */
    snprintf((char*)block + 108, 8, "%07o", 0u);     /* uid */
    snprintf((char*)block + 116, 8, "%07o", 0u);     /* gid */
    snprintf((char*)block + 124, 12, "%011o", size);  /* size */
    snprintf((char*)block + 136, 12, "%011o", 1600000000u); /* mtime */
    memcpy(block + 148, "        ", 8);               /* chksum, spaces first */
    block[156] = (unsigned char)type;                  /* typeflag */
    memcpy(block + 257, "ustar", 5);                  /* magic */
    block[262] = '0';                                 /* version */
    for (i = 0; i < 512; i++)
        sum += (i >= 148 && i < 156) ? (unsigned int)' ' : (unsigned int)block[i];
    snprintf((char*)block + 148, 8, "%06o", sum);
    block[154] = '\0';
    block[155] = ' ';
}

static int test_tar_read(void)
{
    /* hand-crafted plain tar: jre/bin/java (mode 0755) + jre/ dir */
    const char* path = "/tmp/pmc_ffi_test.tar";
    const char payload[] = "tar payload";
    unsigned char block[512];
    unsigned char zeros[512];
    memset(zeros, 0, sizeof(zeros));

    FILE* f = fopen(path, "wb");
    CHECK(f != NULL, "cannot create tar");
    if (!f)
        return 1;
    tar_header(block, "jre/bin/java", '0', 0755, (unsigned int)sizeof(payload) - 1);
    fwrite(block, 1, 512, f);
    fwrite(payload, 1, sizeof(payload) - 1, f);
    fwrite(zeros, 1, 512 - (sizeof(payload) - 1) % 512, f);
    tar_header(block, "jre/", '5', 0755, 0);
    fwrite(block, 1, 512, f);
    fwrite(zeros, 1, 1024, f); /* two end-of-archive blocks */
    fclose(f);

    pmc_zip_reader* r = pmc_zip_reader_open(path, strlen(path));
    CHECK(r != NULL, "plain tar must open through the same reader ABI");

    pmc_zip_entry entry;
    int status = 0;
    int files = 0;
    while (pmc_zip_reader_next(r, &entry) == 1) {
        if (entry.is_file)
            files++;
    }
    CHECK(files == 1, "one regular file expected");
    CHECK(pmc_zip_reader_seek(r, "jre/bin/java", strlen("jre/bin/java")) == 1, "tar seek");
    pmc_buffer* data = NULL;
    pmc_zip_reader_read_current(r, &data, &status);
    CHECK(status == 0 && data && data->len == strlen("tar payload") &&
              memcmp(data->data, "tar payload", strlen("tar payload")) == 0,
          "tar readAll content");
    pmc_buffer_free(data);

    /* extract the entry, the ExtractZipTask flow: a fresh reader (the
     * data of the current entry was consumed by readAll above, and the
     * target directory is created by the caller, like every real flow) */
    pmc_zip_reader_free(r);
    (void)system("rm -rf /tmp/pmc_ffi_tar_out && mkdir -p /tmp/pmc_ffi_tar_out");
    const char* root = "/tmp/pmc_ffi_tar_out";
    char target[256];
    snprintf(target, sizeof(target), "%s/jre/bin/java", root);
    r = pmc_zip_reader_open(path, strlen(path));
    CHECK(r != NULL, "reopen tar");
    CHECK(pmc_zip_reader_seek(r, "jre/bin/java", strlen("jre/bin/java")) == 1, "tar seek");
    CHECK(pmc_zip_extract_current(r, target, strlen(target), root, strlen(root)) == 0,
          "tar extract through the FFI");
    CHECK(access(target, R_OK) == 0, "extracted file missing");
    CHECK(access(target, X_OK) == 0, "exec bit not restored");

    pmc_zip_reader_free(r);
    return 0;
}

static int test_nbt(void)
{
    /* a small tree, hand-built on the wire:
     * root "" { Data { LevelName: "World", LastPlayed: 42L, EmptyList: [] },
     *          servers: [ { ip: "mc.example.com" } ] }
     * keys are emitted in sorted order: Data, servers
     * (D=0x44 < s=0x73) */
    unsigned char nbt[] = {
        0x0a, 0x00, 0x00,                              /* root compound, name "" */
        0x0a, 0x00, 0x04, 'D', 'a', 't', 'a',          /* Data compound */
        0x09, 0x00, 0x09, 'E', 'm', 'p', 't', 'y', 'L', 'i', 's', 't', 0x00, 0x00, 0x00, 0x00, 0x00,
        0x04, 0x00, 0x0a, 'L', 'a', 's', 't', 'P', 'l', 'a', 'y', 'e', 'd',
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2a,
        0x08, 0x00, 0x09, 'L', 'e', 'v', 'e', 'l', 'N', 'a', 'm', 'e', 0x00, 0x05, 'W', 'o', 'r', 'l', 'd',
        0x00,                                          /* end of Data */
        0x09, 0x00, 0x07, 's', 'e', 'r', 'v', 'e', 'r', 's',   /* servers list */
            0x0a,                                     /* element type: Compound */
            0x00, 0x00, 0x00, 0x01,                    /* one element */
            0x08, 0x00, 0x02, 'i', 'p', 0x00, 0x0e, 'm', 'c', '.', 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 'c', 'o', 'm',
            0x00,                                      /* end of the entry compound */
        0x00                                           /* end of root */
    };

    /* parse + read back */
    pmc_buffer* err = NULL;
    pmc_nbt* tree = pmc_nbt_parse((const char*)nbt, sizeof(nbt), &err);
    CHECK(tree != NULL, "nbt parse failed");
    if (err)
        pmc_buffer_free(err);
    if (!tree)
        return 1;

    uint32_t root = pmc_nbt_root(tree);
    uint32_t data = pmc_nbt_compound_get(tree, root, "Data", 4);
    CHECK(data != 0, "Data compound missing");
    CHECK(pmc_nbt_node_type(tree, data) == PMC_NBT_COMPOUND, "Data type");

    pmc_buffer* name = NULL;
    CHECK(pmc_nbt_compound_get_string(tree, data, "LevelName", 9, &name) == 1, "LevelName get");
    CHECK(name && name->len == 5 && memcmp(name->data, "World", 5) == 0, "LevelName value");
    pmc_buffer_free(name);

    int64_t last = 0;
    CHECK(pmc_nbt_compound_get_long(tree, data, "LastPlayed", 10, &last) == 1, "LastPlayed get");
    CHECK(last == 42, "LastPlayed value");

    uint32_t servers = pmc_nbt_compound_get(tree, root, "servers", 7);
    CHECK(servers != 0 && pmc_nbt_node_type(tree, servers) == PMC_NBT_LIST, "servers list");
    CHECK(pmc_nbt_list_len(tree, servers) == 1, "servers length");
    uint32_t entry = pmc_nbt_list_at(tree, servers, 0);
    CHECK(entry != 0, "servers entry");
    pmc_buffer* ip = NULL;
    CHECK(pmc_nbt_compound_get_string(tree, entry, "ip", 2, &ip) == 1, "entry ip");
    CHECK(ip && ip->len == 14 && memcmp(ip->data, "mc.example.com", 14) == 0, "entry ip value");
    pmc_buffer_free(ip);

    /* write round trip: must be byte-for-byte (the fixture keys are
     * already sorted: Data < EmptyList < LastPlayed < LevelName inside
     * Data, and Data < servers in the root) */
    pmc_buffer* out = NULL;
    CHECK(pmc_nbt_write(tree, &out) == 0, "nbt write");
    CHECK(out && out->len == sizeof(nbt) && memcmp(out->data, nbt, sizeof(nbt)) == 0,
          "nbt round trip must be byte-for-byte");
    pmc_buffer_free(out);

    /* put + remove: rename the world */
    CHECK(pmc_nbt_compound_put_string(tree, data, "LevelName", 9, "Renamed", 7) == 0, "putString");
    CHECK(pmc_nbt_compound_remove(tree, data, "LastPlayed", 10) == 0, "remove");
    out = NULL;
    CHECK(pmc_nbt_write(tree, &out) == 0, "write after edit");
    pmc_buffer_free(out);

    /* empty-list element type must stay End on write (0x09 0x00 ... 0x00 0x00 ...) */
    uint32_t elist = pmc_nbt_compound_get(tree, data, "EmptyList", 9);
    CHECK(elist != 0 && pmc_nbt_list_len(tree, elist) == 0, "EmptyList round trip");

    /* build a fresh tree, copy the entry over (unknown-key preservation) */
    pmc_nbt* fresh = pmc_nbt_new();
    CHECK(fresh != NULL, "nbt_new");
    uint32_t fresh_list = pmc_nbt_list_new(fresh, pmc_nbt_root(fresh), "servers", 7);
    uint32_t copy = pmc_nbt_list_append_compound_copy(fresh, fresh_list, tree, entry);
    CHECK(copy != 0, "cross-tree copy");
    pmc_buffer* ip2 = NULL;
    CHECK(pmc_nbt_compound_get_string(fresh, copy, "ip", 2, &ip2) == 1, "copied ip");
    CHECK(ip2 && ip2->len == 14, "copied ip value");
    pmc_buffer_free(ip2);

    pmc_nbt_free(fresh);

    /* hostile input: invalid tag id */
    unsigned char bad[] = { 0x0a, 0x00, 0x00, 0x63, 0x00, 0x01, 'x', 0x00 };
    pmc_buffer* err2 = NULL;
    CHECK(pmc_nbt_parse((const char*)bad, sizeof(bad), &err2) == NULL, "invalid tag id must fail");
    CHECK(err2 != NULL, "parse error must be reported");
    if (err2)
        pmc_buffer_free(err2);
    /* negative array length */
    unsigned char bad2[] = { 0x0a, 0x00, 0x00, 0x07, 0x00, 0x01, 'B', 0xff, 0xff, 0xff, 0xff };
    CHECK(pmc_nbt_parse((const char*)bad2, sizeof(bad2), NULL) == NULL, "negative length must fail");
    /* depth bomb (600) */
    unsigned char bomb[3 * 601 + 2 + 601];
    memset(bomb, 0, sizeof(bomb));
    bomb[0] = 0x0a;
    for (int i = 0; i < 600; i++) {
        bomb[3 + 3 * i + 0] = 0x0a;
    }
    CHECK(pmc_nbt_parse((const char*)bomb, sizeof(bomb), NULL) == NULL, "depth bomb must fail");

    /* NULL safety */
    CHECK(pmc_nbt_parse(NULL, 10, NULL) == NULL, "null data");
    CHECK(pmc_nbt_write(NULL, NULL) == -1, "null write");
    CHECK(pmc_nbt_node_type(NULL, 0) == -1, "null node type");
    pmc_nbt_free(NULL);

    pmc_nbt_free(tree);
    return 0;
}

int main(void)
{
    /* the first gzip test's tail is covered by test_gzip_stream */
    if (test_gzip() != 0 || test_gzip_stream() != 0 || test_zip_write_read() != 0 ||
        test_zip_merge() != 0 || test_tar_read() != 0 || test_nbt() != 0) {
        fprintf(stderr, "C FFI TESTS FAILED\n");
        return 1;
    }
    if (failures) {
        fprintf(stderr, "C FFI TESTS FAILED (%d)\n", failures);
        return 1;
    }
    printf("ALL C FFI TESTS PASSED\n");
    return 0;
}
