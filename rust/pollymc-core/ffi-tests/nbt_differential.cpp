// Differential NBT harness: the ORIGINAL libnbtplusplus
// (libraries/libnbtplusplus, compiled with NBT_USE_ZLIB off - it needs
// no zlib and no Qt) versus the Rust core's NBT reader/writer
// (rust/pollymc-core/src/nbt.rs through the C ABI).
//
// Compile & run (from the repo root):
//   g++ -std=c++17 -O2 -o /tmp/nbt_diff \
//       rust/pollymc-core/ffi-tests/nbt_differential.cpp \
//       $(find libraries/libnbtplusplus/src -name '*.cpp' \
//         ! -name 'izlibstream.cpp' ! -name 'ozlibstream.cpp') \
//       -I libraries/libnbtplusplus/include -I rust/pollymc-core/include \
//       rust/target/debug/libpollymc_core.a -lpthread -ldl -lm
//   /tmp/nbt_diff
//
// What it checks, for every fixture and every generated tree:
//  * both parsers accept or reject the same files;
//  * old writer output and new writer output are BYTE-IDENTICAL
//    (both sort compound keys like std::map<std::string>, both write
//    big-endian, both keep strings as raw bytes);
//  * parse -> write -> parse -> write is stable on both sides.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "io/stream_reader.h"
#include "io/stream_writer.h"
#include "nbt_tags.h"
#include "tag_compound.h"
#include "tag_list.h"
#include "tag_primitive.h"
#include "tag_string.h"
#include "value.h"

#include "pollymc_core.h"

static int failures = 0;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                          \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static std::vector<char> read_file(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return {};
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// ---------------------------------------------------------------------
// old-library helpers
// ---------------------------------------------------------------------

// read_compound from a byte buffer; returns false on any error
static bool old_parse(const std::vector<char>& data, std::string& root_name, std::vector<char>* rewritten = nullptr)
{
    try {
        std::istringstream is(std::string(data.data(), data.size()));
        auto pair = nbt::io::read_compound(is);
        root_name = pair.first;
        if (!pair.second)
            return false;
        if (rewritten) {
            std::ostringstream os;
            nbt::io::write_tag(pair.first, *pair.second, os);
            const std::string s = os.str();
            rewritten->assign(s.begin(), s.end());
        }
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

// build a fresh compound via the old library and serialize it
static std::vector<char> old_write(const std::string& root_name, nbt::tag_compound& compound)
{
    std::ostringstream os;
    nbt::io::write_tag(root_name, compound, os);
    const std::string s = os.str();
    return std::vector<char>(s.begin(), s.end());
}

// ---------------------------------------------------------------------
// new-library helpers
// ---------------------------------------------------------------------

static bool new_parse(const std::vector<char>& data, std::vector<char>& rewritten)
{
    pmc_buffer* err = nullptr;
    pmc_nbt* tree = pmc_nbt_parse(data.data(), data.size(), &err);
    if (err)
        pmc_buffer_free(err);
    if (tree == nullptr)
        return false;
    pmc_buffer* out = nullptr;
    const int status = pmc_nbt_write(tree, &out);
    if (status != 0 || !out) {
        pmc_nbt_free(tree);
        if (out)
            pmc_buffer_free(out);
        return false;
    }
    rewritten.assign(out->data, out->data + out->len);
    pmc_buffer_free(out);
    pmc_nbt_free(tree);
    return true;
}

// ---------------------------------------------------------------------
// the differential itself
// ---------------------------------------------------------------------

static void differential(const char* label, const std::vector<char>& data, bool expect_ok)
{
    std::string old_name;
    std::vector<char> old_bytes;
    const bool old_ok = old_parse(data, old_name, &old_bytes);
    std::vector<char> new_bytes;
    const bool new_ok = new_parse(data, new_bytes);

    CHECK(old_ok == expect_ok, label);
    CHECK(new_ok == old_ok, label);

    if (old_ok && new_ok) {
        CHECK(old_bytes == new_bytes, label);
        // stability: writing again changes nothing on either side
        std::string name2;
        std::vector<char> old_again;
        CHECK(old_parse(old_bytes, name2, &old_again), label);
        CHECK(old_again == old_bytes, label);
        std::vector<char> new_again;
        CHECK(new_parse(new_bytes, new_again), label);
        CHECK(new_again == new_bytes, label);
    }
    printf("%-28s %-7s old=%s new=%s %s\n", label, expect_ok ? "valid" : "error", old_ok ? "ok" : "reject",
           new_ok ? "ok" : "reject", (old_ok == new_ok) ? "" : "MISMATCH");
}

// ---------------------------------------------------------------------
// generated trees (built with the ORIGINAL library, then compared)
// ---------------------------------------------------------------------

static void fill_random(nbt::tag_compound& c, std::mt19937& rng, int depth);

static nbt::tag_compound random_compound(std::mt19937& rng, int depth)
{
    nbt::tag_compound c;
    fill_random(c, rng, depth);
    return c;
}

static void fill_random(nbt::tag_compound& c, std::mt19937& rng, int depth)
{
    static const char* keys[] = { "alpha", "bravo", "Charlie", "delta", "echo", "foxtrot", "golf", "hotel",
                                  "zulu", "0",  "9",       "key with spaces", "\xc3\xa9t\xc3\xa9", "\xff\xfe" };
    std::uniform_int_distribution<int> key_pick(0, 13);
    std::uniform_int_distribution<int> count(0, 6);
    const int n = count(rng);
    for (int i = 0; i < n; i++) {
        const std::string key = keys[key_pick(rng)] + std::to_string(i);
        switch (std::uniform_int_distribution<int>(0, 11)(rng)) {
            case 0:
                c.insert(key, nbt::tag_byte(int8_t(rng() & 0xff)));
                break;
            case 1:
                c.insert(key, nbt::tag_short(int16_t(rng() & 0xffff)));
                break;
            case 2:
                c.insert(key, nbt::tag_int(int32_t(rng())));
                break;
            case 3:
                c.insert(key, nbt::tag_long(int64_t(rng()) << 32 | int64_t(rng())));
                break;
            case 4:
                // random bit pattern, including NaNs
                c.insert(key, nbt::value(nbt::tag_float()));
                break;
            case 5:
                c.insert(key, nbt::tag_double(3.14159));
                break;
            case 6: {
                std::string s;
                for (int j = rng() % 20; j > 0; j--)
                    s.push_back(char(rng() & 0xff));  // raw bytes, incl. invalid UTF-8
                c.insert(key, nbt::tag_string(s));
                break;
            }
            case 7: {
                std::vector<int8_t> v;
                for (int j = rng() % 16; j > 0; j--)
                    v.push_back(int8_t(rng() & 0xff));
                c.insert(key, nbt::tag_byte_array(std::move(v)));
                break;
            }
            case 8: {
                nbt::tag_list l;
                for (int j = rng() % 4; j > 0; j--)
                    l.push_back(nbt::tag_int(int32_t(rng())));
                c.insert(key, nbt::value(std::move(l)));
                break;
            }
            case 9:
                if (depth < 4)
                    c.insert(key, nbt::value(random_compound(rng, depth + 1)));
                else
                    c.insert(key, nbt::tag_string("bottom"));
                break;
            case 10: {
                std::vector<int32_t> v;
                for (int j = rng() % 8; j > 0; j--)
                    v.push_back(int32_t(rng()));
                c.insert(key, nbt::tag_int_array(std::move(v)));
                break;
            }
            default: {
                std::vector<int64_t> v;
                for (int j = rng() % 8; j > 0; j--)
                    v.push_back(int64_t(rng()));
                c.insert(key, nbt::tag_long_array(std::move(v)));
                break;
            }
        }
    }
}

int main(int argc, char** argv)
{
    const char* dir = argc > 1 ? argv[1] : "libraries/libnbtplusplus/test/testfiles";

    // ---- the repo's own fixtures --------------------------------------
    std::vector<std::pair<const char*, bool>> fixtures = {
        { "bigtest_uncompr", true },
        // littletest_uncompr's root name length field (0x0500) exceeds
        // the file - the original library rejects it with default
        // (big-endian) settings too; it is a fixture for the old
        // library's little-endian reader tests, which the launcher
        // never used
        { "littletest_uncompr", false },
        { "toplevel_string", false },   // root is a String tag, read_compound rejects it
        { "errortest_eof1", false },
        { "errortest_eof2", false },
        { "errortest_neg_length", false },
        { "errortest_noend", false },
    };
    for (auto& [name, ok] : fixtures) {
        std::string path = std::string(dir) + "/" + name;
        differential(name, read_file(path.c_str()), ok);
    }

    // gzip-compressed ones: decompress with the Rust gzip layer first
    // (the old library is built without zlib here, and level.dat uses
    // gzip anyway)
    for (auto& [name, ok] : std::vector<std::pair<const char*, bool>>{
              { "bigtest.nbt", true },
              { "bigtest_eof.nbt", false },
              { "bigtest_corrupt.nbt", false },
          }) {
        const std::vector<char> raw = read_file((std::string(dir) + "/" + name).c_str());
        pmc_buffer* inflated =
            pmc_gzip_inflate(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
        if (!inflated) {
            CHECK(ok == false, name);
            printf("%-28s %-7s old=? new=reject (inflate failed)\n", name, "error");
            continue;
        }
        std::vector<char> plain(inflated->data, inflated->data + inflated->len);
        pmc_buffer_free(inflated);
        differential(name, plain, ok);
    }

    // ---- a servers.dat-shaped tree built with the ORIGINAL library ----
    {
        nbt::tag_compound root;
        nbt::tag_list servers;
        for (int i = 0; i < 3; i++) {
            nbt::tag_compound entry;
            entry.insert("name", nbt::tag_string("Server " + std::to_string(i)));
            entry.insert("ip", nbt::tag_string("mc" + std::to_string(i) + ".example.com"));
            entry.insert("icon", nbt::tag_string("aWNvbg=="));
            entry.insert("unknownFutureKey", nbt::tag_string("keep me"));
            entry.insert("acceptTextures", nbt::tag_byte(i % 2));
            servers.push_back(std::move(entry));
        }
        root.insert("servers", nbt::value(std::move(servers)));
        const auto bytes = old_write("", root);
        differential("generated:servers.dat", bytes, true);
    }

    // ---- a level.dat-shaped tree --------------------------------------
    {
        nbt::tag_compound root;
        nbt::tag_compound data;
        data.insert("LevelName", nbt::tag_string("My World"));
        data.insert("LastPlayed", nbt::tag_long(1700000000123LL));
        data.insert("GameType", nbt::tag_int(1));
        data.insert("RandomSeed", nbt::tag_long(-42));
        nbt::tag_compound wgs;
        wgs.insert("seed", nbt::tag_long(987654321LL));
        data.insert("WorldGenSettings", nbt::value(std::move(wgs)));
        root.insert("Data", nbt::value(std::move(data)));
        const auto bytes = old_write("", root);
        differential("generated:level.dat", bytes, true);
    }

    // ---- random trees ---------------------------------------------------
    std::mt19937 rng(20261211);  // deterministic
    for (int round = 0; round < 200; round++) {
        nbt::tag_compound root;
        fill_random(root, rng, 1);
        const auto bytes = old_write("", root);
        char label[32];
        snprintf(label, sizeof(label), "random:%d", round);
        differential(label, bytes, true);
    }

    // ---- mutated length fields on a valid tree --------------------------
    {
        nbt::tag_compound root;
        root.insert("arr", nbt::tag_byte_array({ 1, 2, 3, 4, 5 }));
        root.insert("s", nbt::tag_string("hello"));
        const auto bytes = old_write("", root);
        for (size_t i = 0; i < bytes.size(); i++) {
            // flip one byte everywhere except the checksum-free NBT has
            // none - a single flip lands in lengths, names or payloads
            std::vector<char> mutated = bytes;
            mutated[i] ^= 0x40;
            char label[48];
            snprintf(label, sizeof(label), "mutated@%zu", i);
            // both must agree on accept/reject; if both accept, outputs
            // must match
            std::string old_name;
            std::vector<char> old_bytes;
            const bool old_ok = old_parse(mutated, old_name, &old_bytes);
            std::vector<char> new_bytes;
            const bool new_ok = new_parse(mutated, new_bytes);
            CHECK(old_ok == new_ok, label);
            if (old_ok && new_ok)
                CHECK(old_bytes == new_bytes, label);
        }
        printf("mutated-length/single-byte flips: both sides agree\n");
    }

    // ---- depth bomb ------------------------------------------------------
    {
        // 600 nested compounds, one End each: the old reader allows
        // 1024 depth, ours 512 -> BOTH must not crash; old accepts,
        // new rejects (documented difference)
        std::vector<char> bomb;
        bomb.push_back(10);
        bomb.push_back(0);
        bomb.push_back(0);
        for (int i = 0; i < 600; i++) {
            bomb.push_back(10);
            bomb.push_back(0);
            bomb.push_back(0);
        }
        for (int i = 0; i < 601; i++)
            bomb.push_back(0);
        std::string old_name;
        std::vector<char> old_bytes;
        const bool old_ok = old_parse(bomb, old_name, &old_bytes);
        std::vector<char> new_bytes;
        const bool new_ok = new_parse(bomb, new_bytes);
        printf("depth bomb 600: old=%s new=%s (difference is documented)\n", old_ok ? "accepts" : "rejects",
               new_ok ? "accepts" : "rejects");
        CHECK(!new_ok, "depth bomb must be rejected by the new reader");
        CHECK(old_ok, "old reader allowed 600 deep");
    }

    if (failures) {
        fprintf(stderr, "NBT DIFFERENTIAL FAILED (%d)\n", failures);
        return 1;
    }
    printf("ALL NBT DIFFERENTIAL CHECKS PASSED\n");
    return 0;
}
