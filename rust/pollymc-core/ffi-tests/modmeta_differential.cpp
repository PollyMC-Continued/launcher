// Differential harness: ORIGINAL LocalModParseTask parsers (extracted
// verbatim from the phase3-v2 tree, namespace Old) versus the current
// C++ wrappers (which call the Rust core), field by field, on the
// real-file corpus plus mutations.
//
// Build & run (from the repo root of the patched tree):
//   g++ -std=c++20 -O1 -o /tmp/modmeta_diff rust/pollymc-core/ffi-tests/modmeta_differential.cpp \
//       launcher/minecraft/mod/tasks/LocalModParseTask.cpp \
//       launcher/settings/INIFile.cpp launcher/Json.cpp libraries/qdcss/src/qdcss.cpp \
//       -I rust/pollymc-core/include -I launcher -I libraries/qdcss/include \
//       -I <QT>/usr/include/x86_64-linux-gnu/qt6 -I <QT>/.../QtCore (etc.) \
//       <QT>/usr/lib/x86_64-linux-gnu/libQt6Core.so ... \
//       rust/target/debug/libpollymc_core.a -lpthread -ldl -lm
//   LD_LIBRARY_PATH=<QT>/usr/lib/x86_64-linux-gnu /tmp/modmeta_diff <corpus-dir>
#include <toml++/toml.h>
#include <qdcss.h>
#include <QByteArray>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QFile>
#include <QFileInfo>
#include <QtGlobal>
#include <cstdio>
#include <cstring>
#include <vector>

#include "minecraft/mod/ModDetails.h"
#include "Json.h"
#include "settings/INIFile.h"
#include "minecraft/mod/tasks/LocalModParseTask.h"
#include "pollymc_core.h"
// ReadMCModTOML has no header declaration (TU-local in the .cpp)
namespace ModUtils {
ModDetails ReadMCModTOML(QByteArray contents);
ModDetails ReadMCModInfo(QByteArray contents);
ModDetails ReadNilModInfo(QByteArray contents, QString fname);
}

#include "old_parsers.inc"

static int failures = 0;
static int comparisons = 0;
#define CHECK(a, b, ctx)                                                                           \
    do {                                                                                           \
        comparisons++;                                                                             \
        if ((a) != (b)) {                                                                          \
            failures++;                                                                            \
            fprintf(stderr, "FAIL %s: %s\n  old: %s\n  new: %s\n", label, ctx,                     \
                    qPrintable(a), qPrintable(b));                                                  \
        }                                                                                          \
    } while (0)

static void compare(const char* label, const ModDetails& oldD, const ModDetails& newD)
{
    CHECK(oldD.mod_id, newD.mod_id, "mod_id");
    CHECK(oldD.name, newD.name, "name");
    CHECK(oldD.version, newD.version, "version");
    CHECK(oldD.mcversion, newD.mcversion, "mcversion");
    CHECK(oldD.homeurl, newD.homeurl, "homeurl");
    CHECK(oldD.description, newD.description, "description");
    CHECK(oldD.issue_tracker, newD.issue_tracker, "issue_tracker");
    CHECK(oldD.icon_file, newD.icon_file, "icon_file");
    CHECK(oldD.authors.join("|"), newD.authors.join("|"), "authors(order+values)");
    CHECK(oldD.dependencies.join("|"), newD.dependencies.join("|"), "dependencies(order+values)");
    CHECK(oldD.breaks.join("|"), newD.breaks.join("|"), "breaks");
    // QHash comparison through sorted keys
    QStringList oldR, newR;
    for (auto k = oldD.dependencyRanges.constBegin(); k != oldD.dependencyRanges.constEnd(); ++k)
        oldR << k.key() + "=" + k.value();
    for (auto k = newD.dependencyRanges.constBegin(); k != newD.dependencyRanges.constEnd(); ++k)
        newR << k.key() + "=" + k.value();
    oldR.sort(); newR.sort();
    CHECK(oldR.join("|"), newR.join("|"), "dependencyRanges");
    if (oldD.licenses.size() == newD.licenses.size()) {
        for (int i = 0; i < oldD.licenses.size(); i++) {
            const auto& o = oldD.licenses[i];
            const auto& n = newD.licenses[i];
            CHECK(o.name, n.name, "license.name");
            CHECK(o.id, n.id, "license.id");
            CHECK(o.url, n.url, "license.url");
            CHECK(o.description, n.description, "license.description");
        }
    } else {
        comparisons++;
        failures++;
        fprintf(stderr, "FAIL %s: license count old=%d new=%d\n", label, oldD.licenses.size(), newD.licenses.size());
    }
}

// dispatch by file name, like processZIP does
static bool parse_one(const QByteArray& contents, const QString& fname, const char* label)
{
    ModDetails oldD, newD;
    if (fname == "fabric.mod.json") {
        oldD = Old::ReadFabricModInfo(contents);
        newD = ModUtils::ReadFabricModInfo(contents);
    } else if (fname == "quilt.mod.json") {
        oldD = Old::ReadQuiltModInfo(contents);
        newD = ModUtils::ReadQuiltModInfo(contents);
    } else if (fname.endsWith("mods.toml")) {
        oldD = Old::ReadMCModTOML(contents);
        newD = ModUtils::ReadMCModTOML(contents);
        // ReadAllTOMLModIds too
        QStringList rustIds;
        {
            pmc_buffer* buf = nullptr;
            if (pmc_modmeta_all_toml_mod_ids(contents.constData(), size_t(contents.size()), &buf) == 0 && buf) {
                const char* p = (const char*)buf->data;
                const char* end = p + buf->len;
                while (p < end) {
                    const char* nul = (const char*)memchr(p, 0, size_t(end - p));
                    const char* stop = nul ? nul : end;
                    rustIds.append(QString::fromUtf8(p, int(stop - p)));
                    p = nul ? nul + 1 : end;
                }
                pmc_buffer_free(buf);
            }
        }
        CHECK(Old::ReadAllTOMLModIds(contents).join("|"), rustIds.join("|"), "all toml ids");
    } else if (fname == "mcmod.info") {
        oldD = Old::ReadMCModInfo(contents);
        newD = ModUtils::ReadMCModInfo(contents);
    } else if (fname.endsWith(".nilmod.css")) {
        oldD = Old::ReadNilModInfo(contents, fname);
        newD = ModUtils::ReadNilModInfo(contents, fname);
    } else if (fname.endsWith(".litemod.json")) {
        oldD = Old::ReadLiteModInfo(contents);
        newD = ModUtils::ReadLiteModInfo(contents);
    } else if (fname == "forgeversion.properties") {
        oldD = Old::ReadForgeInfo(contents);
        newD = ModUtils::ReadForgeInfo(contents);
    } else if (fname == "nested-probe") {
        // ReadNestedModInfo for every format name
        static const char* names[] = {"fabric.mod.json", "quilt.mod.json", "mods.toml", "neoforge.mods.toml"};
        for (const char* n : names) {
            const auto o = Old::ReadNestedModInfo(contents, n);
            QString nid, nver;
            {
                pmc_buffer* idBuf = nullptr;
                pmc_buffer* verBuf = nullptr;
                const QByteArray nf = QByteArray(n);
                if (pmc_modmeta_nested_mod_info(contents.constData(), size_t(contents.size()), nf.constData(), size_t(nf.size()),
                                                &idBuf, &verBuf) == 1) {
                    nid = QString::fromUtf8((const char*)idBuf->data, int(idBuf->len));
                    nver = QString::fromUtf8((const char*)verBuf->data, int(verBuf->len));
                }
                if (idBuf) pmc_buffer_free(idBuf);
                if (verBuf) pmc_buffer_free(verBuf);
            }
            CHECK(o.first + "/" + o.second, nid + "/" + nver, QString("nested ") + n);
        }
        return true;
    } else {
        return false;  // MANIFEST.MF and others are not parsed by these readers
    }
    compare(label, oldD, newD);
    return true;
}

int main(int argc, char** argv)
{
    const QString dir = argc > 1 ? argv[1] : "/home/z/my-project/work/modmeta-corpus";
    // optional per-file filter (argv[2]): each corpus file can run in
    // its own process, because toml++ ABORTS the process on some
    // malformed inputs (assertion in its parser) - the crash itself is
    // a difference: the Rust port must return an error instead
    const QString filter = argc > 2 ? QString::fromUtf8(argv[2]) : QString();
    int files = 0;
    const auto entries = QDir(dir).entryInfoList(QDir::Files);
    for (const auto& fi : entries) {
        if (!filter.isEmpty() && !fi.fileName().contains(filter))
            continue;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QByteArray contents = f.readAll();
        // corpus name: <slug>__<metadata-name> (double underscore split)
        const QString fname = fi.fileName().section("__", -1).replace("nested__", "");
        const std::string label = fi.fileName().toStdString();
        if (parse_one(contents, fname, label.c_str()))
            files++;
        // every nested probe for metadata files
        if (fname == "fabric.mod.json" || fname == "quilt.mod.json" || fname.endsWith("mods.toml"))
            parse_one(contents, "nested-probe", (label + " [nested]").c_str());
        // truncation sweep: every byte offset must agree
        for (int cut = 0; cut < contents.size() && cut < 4096; cut += 17) {
            const QByteArray truncated = contents.left(cut);
            char tlabel[256];
            snprintf(tlabel, sizeof(tlabel), "%s@%d", label.c_str(), cut);
            parse_one(truncated, fname, tlabel);
            parse_one(truncated, "nested-probe", tlabel);
        }
        // single-byte flips (a bounded sample: every 13th byte)
        for (int i = 0; i < contents.size() && i < 4096; i += 13) {
            QByteArray flipped = contents;
            flipped[i] = char(flipped[i] ^ 0x40);
            char flabel[256];
            snprintf(flabel, sizeof(flabel), "%s^%d", label.c_str(), i);
            parse_one(flipped, fname, flabel);
        }
    }
    printf("files compared: %d, field comparisons: %d, failures: %d\n", files, comparisons, failures);
    return failures == 0 ? 0 : 1;
}
