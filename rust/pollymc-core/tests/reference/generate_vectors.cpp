// Differential vector generator: compiles against the ORIGINAL (pre-Rust)
// MurmurHash2.cpp and prints a table of (pattern, length, filter, buffer_size)
// -> hash results, formatted as Rust source for the test suite.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

#include "MurmurHash2.h"

// Deterministic byte source: byte(pos) depends only on the position, so
// goToBeginning() can rewind without buffering the whole stream.
// Must stay in sync with the Rust test's `byte_at` (see tests/*.rs).
enum class Pattern { Rand, WhitespaceMix };

static uint8_t byte_at(Pattern p, uint64_t pos)
{
    switch (p) {
        case Pattern::Rand: {
            // xorshift-ish mixing of the position; cheap and identical in Rust.
            uint64_t x = pos * 0x9E3779B97F4A7C15ULL;
            x ^= x >> 29;
            return (uint8_t)(x >> 32);
        }
        case Pattern::WhitespaceMix: {
            // Cycle that definitely contains the CurseForge-filtered bytes
            // 9 (tab), 10 (lf), 13 (cr), 32 (space) plus normal bytes.
            static const uint8_t cycle[] = { 65, 9, 66, 10, 67, 13, 68, 32, 69, 70, 71, 72 };
            return cycle[pos % (sizeof(cycle) / sizeof(cycle[0]))];
        }
    }
    return 0;
}

class LcgReader : public Murmur2::Reader {
   public:
    LcgReader(Pattern p, uint64_t len) : m_pattern(p), m_len(len) {}

    int read(char* s, int n) override
    {
        if (n < 0)
            n = 0;
        uint64_t avail = (m_pos < m_len) ? (m_len - m_pos) : 0;
        uint64_t take = avail < (uint64_t)n ? avail : (uint64_t)n;
        for (uint64_t i = 0; i < take; i++) s[i] = (char)byte_at(m_pattern, m_pos + i);
        m_pos += take;
        return (int)take;
    }
    bool eof() override { return m_pos >= m_len; }
    void goToBeginning() override { m_pos = 0; }

   private:
    Pattern m_pattern;
    uint64_t m_len;
    uint64_t m_pos = 0;
};

static const char* pattern_name(Pattern p) { return p == Pattern::Rand ? "Rand" : "WhitespaceMix"; }

int main()
{
    struct Case {
        Pattern pattern;
        uint64_t len;
        bool cf_filter;  // true: filter bytes 9, 10, 13, 32 (CurseForge rule)
    };
    // clang-format off
    std::vector<Case> cases = {
        // empty + single digits, both patterns, filter on and off
        {Pattern::Rand, 0, false}, {Pattern::Rand, 0, true},
        {Pattern::Rand, 1, false}, {Pattern::Rand, 2, false}, {Pattern::Rand, 3, false},
        {Pattern::Rand, 4, false}, {Pattern::Rand, 5, false}, {Pattern::Rand, 6, false},
        {Pattern::Rand, 7, false}, {Pattern::Rand, 8, false}, {Pattern::Rand, 9, false},
        {Pattern::Rand, 1, true},  {Pattern::Rand, 4, true},  {Pattern::Rand, 9, true},
        {Pattern::WhitespaceMix, 0, false}, {Pattern::WhitespaceMix, 1, false},
        {Pattern::WhitespaceMix, 2, false}, {Pattern::WhitespaceMix, 3, false},
        {Pattern::WhitespaceMix, 4, false}, {Pattern::WhitespaceMix, 5, false},
        {Pattern::WhitespaceMix, 6, false}, {Pattern::WhitespaceMix, 7, false},
        {Pattern::WhitespaceMix, 8, false}, {Pattern::WhitespaceMix, 9, false},
        {Pattern::WhitespaceMix, 1, true},  {Pattern::WhitespaceMix, 2, true},
        {Pattern::WhitespaceMix, 3, true},  {Pattern::WhitespaceMix, 4, true},
        {Pattern::WhitespaceMix, 5, true},  {Pattern::WhitespaceMix, 6, true},
        {Pattern::WhitespaceMix, 7, true},  {Pattern::WhitespaceMix, 8, true},
        {Pattern::WhitespaceMix, 9, true},
        // tail lengths around block boundaries
        {Pattern::WhitespaceMix, 10, true}, {Pattern::WhitespaceMix, 11, true},
        {Pattern::WhitespaceMix, 12, true}, {Pattern::WhitespaceMix, 13, true},
        {Pattern::WhitespaceMix, 15, true}, {Pattern::WhitespaceMix, 16, true},
        {Pattern::WhitespaceMix, 17, true}, {Pattern::Rand, 15, false},
        {Pattern::Rand, 16, false}, {Pattern::Rand, 17, false},
        {Pattern::WhitespaceMix, 100, true}, {Pattern::Rand, 100, false},
        {Pattern::WhitespaceMix, 255, true}, {Pattern::WhitespaceMix, 256, true},
        {Pattern::WhitespaceMix, 257, true}, {Pattern::WhitespaceMix, 4096, true},
        // bigger than the default 4 MiB buffer, all tail residues
        {Pattern::WhitespaceMix, 4ULL * 1024 * 1024 - 1, true},
        {Pattern::WhitespaceMix, 4ULL * 1024 * 1024, true},
        {Pattern::WhitespaceMix, 4ULL * 1024 * 1024 + 1, true},
        {Pattern::WhitespaceMix, 4ULL * 1024 * 1024 + 7, true},
        {Pattern::Rand, 4ULL * 1024 * 1024 - 1, false},
        {Pattern::Rand, 4ULL * 1024 * 1024, false},
        {Pattern::Rand, 4ULL * 1024 * 1024 + 3, false},
        {Pattern::Rand, 5ULL * 1024 * 1024 + 3, false},
        {Pattern::Rand, 5ULL * 1024 * 1024 + 3, true},
    };
    // clang-format on

    printf("const VECTORS: &[Vector] = &[\n");
    for (auto c : cases) {
        for (size_t buffer_size : { (size_t)4 * 1024 * 1024, (size_t)4096, (size_t)7, (size_t)1 }) {
            // Tiny buffers are only exercised on small inputs (speed); the
            // default buffer is exercised on everything.
            if (buffer_size < 4096 && c.len > 4096)
                continue;
            LcgReader reader(c.pattern, c.len);
            std::function<bool(char)> filter;
            if (c.cf_filter) {
                filter = [](char ch) { return ch == 9 || ch == 10 || ch == 13 || ch == 32; };
            } else {
                filter = [](char) { return false; };
            }
            uint32_t h = Murmur2::hash(&reader, buffer_size, filter);
            printf("    Vector { pattern: Pattern::%s, len: %llu, filtered: %s, buffer_size: %zu, expected: 0x%08x },\n",
                   pattern_name(c.pattern), (unsigned long long)c.len, c.cf_filter ? "true" : "false", buffer_size, h);
        }
    }
    printf("];\n");
    return 0;
}
