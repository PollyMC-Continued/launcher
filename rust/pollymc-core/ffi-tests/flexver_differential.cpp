// Differential harness: the ORIGINAL launcher/Version.{h,cpp} (FlexVer
// with the space/dash customizations, extracted verbatim from the
// phase-4 tree via git, namespace Old) versus the Rust-backed thin
// wrapper, on:
//   1. every version id Mojang ever shipped (version_manifest_v2.json)
//      plus mod versions from the modmeta corpus and the pathological
//      strings from the Version.h header comment,
//   2. all pairwise orderings of that corpus (the only observable
//      behavior of the class),
//   3. full sorted order,
//   4. truncations and single-byte flips of every string.
//
// Build: g++ -std=c++20 -no-pie -o flexver_diff this.cpp launcher/Version.cpp \
//   <Qt include dirs> libQt6Core.so rust/target/debug/libpollymc_core.a ...
// Run:   ./flexver_diff <version-list-file>   (one version string per line)
#include <QByteArray>
#include <QDebug>
#include <QList>
#include <QString>
#include <QStringView>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "pollymc_core.h"
#include "Version.h"

namespace Old {
// ---- verbatim from launcher/Version.h (pre-Phase-5) ----
#include "old_flexver.h"
// ---- verbatim from launcher/Version.cpp (pre-Phase-5) ----
#include "old_flexver_impl.inc"
}  // namespace Old

static int failures = 0;
static long comparisons = 0;

static void check_pair(const QString& a, const QString& b, const char* label)
{
    comparisons++;
    const Old::Version va(a), vb(b);
    const Version na(a), nb(b);
    const auto o = va <=> vb;
    const int o_sign = (o < 0) ? -1 : (o > 0) ? 1 : 0;
    const int n_sign = (na <=> nb) < 0 ? -1 : (na <=> nb) > 0 ? 1 : 0;
    if (o_sign != n_sign || (va == vb) != (na == nb)) {
        failures++;
        fprintf(stderr, "FAIL %s: '%s' vs '%s' old=%d new=%d\n", label, a.toUtf8().constData(), b.toUtf8().constData(), o_sign, n_sign);
    }
}

int main(int argc, char** argv)
{
    const std::string path = argc > 1 ? argv[1] : "/home/z/my-project/work/version-corpus.txt";
    std::vector<QString> versions;
    {
        std::ifstream f(path);
        std::string line;
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty())
                versions.push_back(QString::fromStdString(line));
        }
    }
    printf("corpus: %zu version strings\n", versions.size());

    // 1. pairwise orderings
    for (size_t i = 0; i < versions.size(); i++) {
        for (size_t j = i; j < versions.size(); j++) {
            check_pair(versions[i], versions[j], "pair");
        }
    }
    printf("pairwise comparisons done: %ld\n", comparisons);

    // 2. full sorted order must be identical
    auto old_sorted = versions;
    auto new_sorted = versions;
    std::stable_sort(old_sorted.begin(), old_sorted.end(), [](const QString& a, const QString& b) {
        const Old::Version va(a), vb(b);
        return (va <=> vb) < 0;
    });
    std::stable_sort(new_sorted.begin(), new_sorted.end(), [](const QString& a, const QString& b) {
        const Version va(a), vb(b);
        return (va <=> vb) < 0;
    });
    for (size_t i = 0; i < versions.size(); i++) {
        comparisons++;
        if (old_sorted[i] != new_sorted[i]) {
            failures++;
            fprintf(stderr, "FAIL sort @%zu: old='%s' new='%s'\n", i, old_sorted[i].toUtf8().constData(),
                    new_sorted[i].toUtf8().constData());
        }
    }
    printf("sorted order checked\n");

    // 3. mutations: truncations and byte flips of every string against
    // a few references
    std::vector<QString> refs = { versions.front(), versions.back(), QString("1.0"), QString("a") };
    for (const auto& v : versions) {
        const auto bytes = v.toUtf8();
        for (int cut = 0; cut < bytes.size(); cut++) {
            const QString truncated = QString::fromUtf8(bytes.constData(), cut);
            for (const auto& r : refs)
                check_pair(truncated, r, "truncation");
        }
        for (int i = 0; i < bytes.size(); i++) {
            QByteArray flipped = bytes;
            flipped[i] = char(flipped[i] ^ 0x40);
            const QString fs = QString::fromUtf8(flipped);
            for (const auto& r : refs)
                check_pair(fs, r, "flip");
        }
    }
    printf("mutations done\n");

    // 4. copy/assign/dtor exercise (the new class owns a handle)
    {
        const Version a("1.20.1");
        const Version b(a);
        const Version c = b;
        Version d("0.0");
        d = c;
        if ((a <=> b) != std::strong_ordering::equal || (c <=> d) != std::strong_ordering::equal ||
            b.toString() != "1.20.1" || d.toString() != "1.20.1") {
            failures++;
            fprintf(stderr, "FAIL copy/assign semantics\n");
        }
        const Version empty;
        if (!empty.isEmpty() || !empty.toString().isEmpty()) {
            failures++;
            fprintf(stderr, "FAIL default-constructed version\n");
        }
    }
    printf("copy/assign checked\n");

    printf("comparisons: %ld, failures: %d\n", comparisons, failures);
    return failures == 0 ? 0 : 1;
}
