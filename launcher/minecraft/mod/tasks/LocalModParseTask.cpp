#include "LocalModParseTask.h"

#include <QtConcurrent>
#include <QMutex>
#include <QPair>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryFile>
#include <QDir>
#include <cstring>

#include "FileSystem.h"
#include "archive/ArchiveReader.h"  // also brings in pollymc_core.h
#include "minecraft/mod/ModDetails.h"

static const QRegularExpression s_newlineRegex("\r\n|\n|\r");

namespace ModUtils {

// NEW format
// https://github.com/MinecraftForge/FML/wiki/FML-mod-information-file/c8d8f1929aff9979e322af79a59ce81f3e02db6a

// OLD format:
// https://github.com/MinecraftForge/FML/wiki/FML-mod-information-file/5bf6a2d05145ec79387acc0d45c958642fb049fc
namespace {
// The metadata parsers live in the Rust core (rust/pollymc-core/src/
// modmeta.rs, C ABI in pollymc_core.h); this fills a ModDetails from
// an opaque result handle.
void copyDetails(ModDetails& details, pmc_modmeta* meta)
{
    auto qstr = [](const char* s) { return QString::fromUtf8(s); };
    details.mod_id = qstr(pmc_modmeta_mod_id(meta));
    details.name = qstr(pmc_modmeta_name(meta));
    details.version = qstr(pmc_modmeta_version(meta));
    details.mcversion = qstr(pmc_modmeta_mcversion(meta));
    details.homeurl = qstr(pmc_modmeta_homeurl(meta));
    details.description = qstr(pmc_modmeta_description(meta));
    details.issue_tracker = qstr(pmc_modmeta_issue_tracker(meta));
    details.icon_file = qstr(pmc_modmeta_icon_file(meta));
    for (int i = 0, n = pmc_modmeta_authors_count(meta); i < n; i++)
        details.authors.append(qstr(pmc_modmeta_author_at(meta, i)));
    for (int i = 0, n = pmc_modmeta_dependencies_count(meta); i < n; i++)
        details.dependencies.append(qstr(pmc_modmeta_dependency_at(meta, i)));
    for (int i = 0, n = pmc_modmeta_breaks_count(meta); i < n; i++)
        details.breaks.append(qstr(pmc_modmeta_break_at(meta, i)));
    for (int i = 0, n = pmc_modmeta_dependency_ranges_count(meta); i < n; i++)
        details.dependencyRanges.insert(qstr(pmc_modmeta_dependency_range_id_at(meta, i)),
                                        qstr(pmc_modmeta_dependency_range_at(meta, i)));
    for (int i = 0, n = pmc_modmeta_licenses_count(meta); i < n; i++) {
        if (pmc_modmeta_license_is_raw(meta, i) == 1) {
            details.licenses.append(ModLicense(qstr(pmc_modmeta_license_raw_at(meta, i))));
        } else {
            details.licenses.append(ModLicense(qstr(pmc_modmeta_license_name_at(meta, i)), qstr(pmc_modmeta_license_id_at(meta, i)),
                                               qstr(pmc_modmeta_license_url_at(meta, i)),
                                               qstr(pmc_modmeta_license_description_at(meta, i))));
        }
    }
}
}  // namespace

ModDetails ReadMCModInfo(QByteArray contents)
{
    pmc_modmeta* meta = pmc_modmeta_parse_mcmod_info(contents.constData(), size_t(contents.size()));
    if (meta == nullptr) {
        return {};
    }
    ModDetails details;
    copyDetails(details, meta);
    if (pmc_modmeta_status(meta) == PMC_MODMETA_MCMODINFO_VERSION) {
        const int version = pmc_modmeta_reported_version(meta);
        qWarning() << QString(R"(The value of 'modListVersion' is "%1" (expected "2")! The file may be corrupted.)").arg(version);
        qWarning() << "The contents of 'mcmod.info' are as follows:";
        qWarning() << contents;
    }
    pmc_modmeta_free(meta);
    return details;
}

// https://github.com/MinecraftForge/Documentation/blob/5ab4ba6cf9abc0ac4c0abd96ad187461aefd72af/docs/gettingstarted/structuring.md
ModDetails ReadMCModTOML(QByteArray contents)
{
    pmc_modmeta* meta = pmc_modmeta_parse_mcmod_toml(contents.constData(), size_t(contents.size()));
    if (meta == nullptr) {
        return {};
    }
    switch (pmc_modmeta_status(meta)) {
        case PMC_MODMETA_TOML_NO_MODS_ARRAY:
            qWarning() << "Corrupted mods.toml? Couldn't find [[mods]] array!";
            pmc_modmeta_free(meta);
            return {};
        case PMC_MODMETA_TOML_NO_MODS_ENTRY:
            qWarning() << "Corrupted mods.toml? [[mods]] didn't have an element at index 0!";
            pmc_modmeta_free(meta);
            return {};
        case PMC_MODMETA_TOML_MODS_NOT_A_TABLE:
            qWarning() << "Corrupted mods.toml? [[mods]] was not a table!";
            pmc_modmeta_free(meta);
            return {};
        default:
            break;
    }
    ModDetails details;
    copyDetails(details, meta);
    pmc_modmeta_free(meta);
    return details;
}

// https://fabricmc.net/wiki/documentation:fabric_mod_json
ModDetails ReadFabricModInfo(QByteArray contents)
{
    pmc_modmeta* meta = pmc_modmeta_parse_fabric(contents.constData(), size_t(contents.size()));
    if (meta == nullptr) {
        return {};
    }
    ModDetails details;
    copyDetails(details, meta);
    pmc_modmeta_free(meta);
    return details;
}

// https://github.com/QuiltMC/rfcs/blob/master/specification/0002-quilt.mod.json.md
ModDetails ReadQuiltModInfo(QByteArray contents)
{
    pmc_modmeta* meta = pmc_modmeta_parse_quilt(contents.constData(), size_t(contents.size()));
    if (meta == nullptr) {
        return {};
    }
    const char* error = pmc_modmeta_quilt_error(meta);
    if (*error != '\0') {
        // the old catch block: fields collected before the throw stay,
        // the failure is only logged
        qWarning() << "Unable to parse mod info:" << QString::fromUtf8(error);
    }
    ModDetails details;
    copyDetails(details, meta);
    pmc_modmeta_free(meta);
    return details;
}

ModDetails ReadForgeInfo(QByteArray contents)
{
    pmc_modmeta* meta = pmc_modmeta_parse_forge_ini(contents.constData(), size_t(contents.size()));
    if (meta == nullptr) {
        // the old code returned the Forge defaults even when the INI
        // failed to load, and so does the Rust side
        ModDetails details;
        details.name = "Minecraft Forge";
        details.mod_id = "Forge";
        details.homeurl = "http://www.minecraftforge.net/forum/";
        return details;
    }
    ModDetails details;
    copyDetails(details, meta);
    pmc_modmeta_free(meta);
    return details;
}

ModDetails ReadLiteModInfo(QByteArray contents)
{
    pmc_modmeta* meta = pmc_modmeta_parse_litemod(contents.constData(), size_t(contents.size()));
    if (meta == nullptr) {
        return {};
    }
    ModDetails details;
    copyDetails(details, meta);
    pmc_modmeta_free(meta);
    return details;
}

// https://git.sleeping.town/unascribed/NilLoader/src/commit/d7fc87b255fc31019ff90f80d45894927fac6efc/src/main/java/nilloader/api/NilMetadata.java#L64
ModDetails ReadNilModInfo(QByteArray contents, QString fname)
{
    const auto fnameUtf8 = fname.toUtf8();
    pmc_modmeta* meta = pmc_modmeta_parse_nilmod(contents.constData(), size_t(contents.size()), fnameUtf8.constData(),
                                                 size_t(fnameUtf8.size()));
    if (meta == nullptr) {
        return {};
    }
    ModDetails details;
    copyDetails(details, meta);
    pmc_modmeta_free(meta);
    return details;
}

namespace {
// Every modId declared in a (neoforge.)mods.toml, in file order. A jar can declare several [[mods]].
QStringList ReadAllTOMLModIds(const QByteArray& contents)
{
    QStringList ids;
    pmc_buffer* buf = nullptr;
    if (pmc_modmeta_all_toml_mod_ids(contents.constData(), size_t(contents.size()), &buf) != 0 || !buf) {
        return ids;
    }
    const char* p = reinterpret_cast<const char*>(buf->data);
    const char* end = p + buf->len;
    while (p < end) {
        const char* nul = static_cast<const char*>(memchr(p, '\0', size_t(end - p)));
        const char* stop = nul ? nul : end;
        ids.append(QString::fromUtf8(p, int(stop - p)));
        p = nul ? nul + 1 : end;
    }
    pmc_buffer_free(buf);
    return ids;
}

constexpr int kMaxJarJarDepth = 4;

// The mod id and version of a nested jar's metadata, when its format is one we can read.
// The id is empty for formats we don't parse (mcmod.info, nilmod, ...) or unparsable input; the
// version may be empty even then, as not every metadata declares one.
QPair<QString, QString> ReadNestedModInfo(const QByteArray& contents, const QString& metadataFileName)
{
    const auto fnameUtf8 = metadataFileName.toUtf8();
    pmc_buffer* idBuf = nullptr;
    pmc_buffer* versionBuf = nullptr;
    if (pmc_modmeta_nested_mod_info(contents.constData(), size_t(contents.size()), fnameUtf8.constData(), size_t(fnameUtf8.size()),
                                    &idBuf, &versionBuf) != 1) {
        if (idBuf)
            pmc_buffer_free(idBuf);
        if (versionBuf)
            pmc_buffer_free(versionBuf);
        return {};
    }
    auto qstr = [](pmc_buffer* b) {
        const QString s = QString::fromUtf8(reinterpret_cast<const char*>(b->data), int(b->len));
        pmc_buffer_free(b);
        return s;
    };
    return { qstr(idBuf), qstr(versionBuf) };
}



// The mod id and version of a nested jar's metadata, when its format is one we can read.
// The id is empty for formats we don't parse (mcmod.info, nilmod, ...) or unparsable input; the
// version may be empty even then, as not every metadata declares one.
// Collects the mod ids of everything shipped through Jar-in-Jar inside the jar at jarPath.
// NeoForge/Forge nest their jars under META-INF/jarjar/, Fabric/Quilt under META-INF/jars/. The
// nested entries are real jars with their own metadata (and possibly their own nested jars), so
// each one is copied to a temporary file and read the same way. Maven coordinates in
// META-INF/jarjar/metadata.json are not mod ids, which is why that file is not used.
void CollectJarJarModIds(const QString& jarPath, int depth, QStringList& out, QHash<QString, QString>* versionsOut = nullptr)
{
    if (depth > kMaxJarJarDepth) {
        return;
    }
    MMCZip::ArchiveReader zip(jarPath);
    zip.parse([&out, versionsOut, depth](MMCZip::ArchiveReader::File* file, bool& stop) {
        Q_UNUSED(stop);
        const auto filePath = file->filename();
        const bool isMetadata = filePath == "META-INF/mods.toml" || filePath == "META-INF/neoforge.mods.toml" ||
                                filePath == "fabric.mod.json" || filePath == "quilt.mod.json";
        const bool isNestedJar = (filePath.startsWith("META-INF/jarjar/") || filePath.startsWith("META-INF/jars/")) &&
                                 filePath.endsWith(".jar", Qt::CaseInsensitive);
        if (isMetadata) {
            if (depth > 0) {  // depth 0 is the jar being parsed, its own ids are handled by the caller
                const auto [id, version] = ReadNestedModInfo(file->readAll(), filePath);
                out.append(id);
                if (versionsOut && !id.isEmpty() && !version.isEmpty())
                    versionsOut->insert(id, version);
                return true;
            }
        } else if (isNestedJar) {
            const auto data = file->readAll();
            if (!data.isEmpty()) {
                QTemporaryFile tmp(QDir::temp().filePath("pollymc-jarjar-XXXXXX.jar"));
                if (tmp.open()) {
                    tmp.write(data);
                    tmp.flush();
                    CollectJarJarModIds(tmp.fileName(), depth + 1, out, versionsOut);
                }
            }
            return true;
        }
        file->skip();
        return true;
    });
    out.removeAll(QString());
}

// Results of the nested-jar scan, keyed by "path|mtime|size". Re-parsing a mod folder (which
// happens whenever an instance page is reopened) should not re-open every jar and re-extract all
// of its nested jars when nothing on disk changed. Bounded, and cleared wholesale when full.
struct BundledScanResult {
    QStringList ids;
    QHash<QString, QString> versions;
};
QMutex s_bundled_cache_mutex;
QHash<QString, BundledScanResult> s_bundled_cache;
constexpr int kMaxBundledCacheEntries = 4096;

void CollectBundledMods(const QFileInfo& file, QStringList& idsOut, QHash<QString, QString>& versionsOut)
{
    const QString key = file.absoluteFilePath() + QChar(u'|') + QString::number(file.lastModified().toSecsSinceEpoch()) + QChar(u'|') +
                        QString::number(file.size());
    {
        QMutexLocker lock(&s_bundled_cache_mutex);
        auto it = s_bundled_cache.constFind(key);
        if (it != s_bundled_cache.constEnd()) {
            idsOut = it->ids;
            versionsOut = it->versions;
            return;
        }
    }

    QStringList ids;
    QHash<QString, QString> versions;
    CollectJarJarModIds(file.absoluteFilePath(), 0, ids, &versions);
    idsOut = ids;
    versionsOut = versions;

    QMutexLocker lock(&s_bundled_cache_mutex);
    if (s_bundled_cache.size() >= kMaxBundledCacheEntries)
        s_bundled_cache.clear();
    s_bundled_cache.insert(key, { ids, versions });
}
}  // namespace

bool process(Mod& mod, ProcessingLevel level)
{
    switch (mod.type()) {
        case ResourceType::FOLDER:
            return processFolder(mod, level);
        case ResourceType::ZIPFILE:
            return processZIP(mod, level);
        case ResourceType::LITEMOD:
            return processLitemod(mod);
        default:
            qWarning() << "Invalid type" << mod.type() << "for mod parse task!";
            return false;
    }
}

bool processZIP(Mod& mod, ProcessingLevel level)
{
    ModDetails details;

    MMCZip::ArchiveReader zip(mod.fileinfo().filePath());

    bool baseForgePopulated = false;
    bool hasModsToml = false;
    bool hasFabricOrQuiltMeta = false;
    QStringList extraModIds = {};
    bool isNilMod = false;
    bool isValid = false;
    QString manifestVersion = {};
    QByteArray nilData = {};
    QString nilFilePath = {};

    if (!zip.parse([&details, &baseForgePopulated, &hasModsToml, &hasFabricOrQuiltMeta, &extraModIds, &manifestVersion, &isValid, &nilData,
                    &isNilMod, &nilFilePath](MMCZip::ArchiveReader::File* file, bool& stop) {
            auto filePath = file->filename();

            if (filePath == "META-INF/mods.toml" || filePath == "META-INF/neoforge.mods.toml") {
                const auto tomlContents = file->readAll();
                details = ReadMCModTOML(tomlContents);
                hasModsToml = true;
                extraModIds = ReadAllTOMLModIds(tomlContents);
                if (!extraModIds.isEmpty()) {
                    extraModIds.removeFirst();  // the first one is mod_id itself
                }
                isValid = true;
                if (details.version == "${file.jarVersion}" && !manifestVersion.isEmpty()) {
                    details.version = manifestVersion;
                }
                stop = details.version != "${file.jarVersion}";
                baseForgePopulated = true;
                return true;
            }
            if (filePath == "META-INF/MANIFEST.MF") {
                // quick and dirty line-by-line parser
                auto manifestLines = QString(file->readAll()).split(s_newlineRegex);
                manifestVersion = "";
                for (auto& line : manifestLines) {
                    if (line.startsWith("Implementation-Version: ", Qt::CaseInsensitive)) {
                        manifestVersion = line.remove("Implementation-Version: ", Qt::CaseInsensitive);
                        break;
                    }
                }

                // some mods use ${projectversion} in their build.gradle, causing this mess to show up in MANIFEST.MF
                // also keep with forge's behavior of setting the version to "NONE" if none is found
                if (manifestVersion.contains("task ':jar' property 'archiveVersion'") || manifestVersion == "") {
                    manifestVersion = "NONE";
                }
                if (baseForgePopulated) {
                    details.version = manifestVersion;
                    stop = true;
                }
                return true;
            }
            if (filePath == "mcmod.info") {
                details = ReadMCModInfo(file->readAll());
                isValid = true;
                stop = true;
                return true;
            }
            if (filePath == "quilt.mod.json") {
                details = ReadQuiltModInfo(file->readAll());
                isValid = true;
                hasFabricOrQuiltMeta = true;
                stop = true;
                return true;
            }
            if (filePath == "fabric.mod.json") {
                details = ReadFabricModInfo(file->readAll());
                isValid = true;
                hasFabricOrQuiltMeta = true;
                stop = true;
                return true;
            }
            if (filePath == "forgeversion.properties") {
                details = ReadForgeInfo(file->readAll());
                isValid = true;
                stop = true;
                return true;
            }
            if (filePath == "META-INF/nil/mappings.json") {
                // nilloader uses the filename of the metadata file for the modid, so we can't know the exact filename
                // thankfully, there is a good file to use as a canary so we don't look for nil meta all the time
                isNilMod = true;
                stop = !nilFilePath.isEmpty();
                file->skip();
                return true;
            }
            // nilmods can shade nilloader to be able to run as a standalone agent - which includes nilloader's own meta file
            if (filePath.endsWith(".nilmod.css") && filePath != "nilloader.nilmod.css") {
                nilData = file->readAll();
                nilFilePath = filePath;
                stop = isNilMod;
                return true;
            }
            file->skip();
            return true;
        })) {
        return false;
    }
    if (isNilMod) {
        details = ReadNilModInfo(nilData, nilFilePath);
        isValid = true;
    }
    if (isValid && (hasModsToml || hasFabricOrQuiltMeta)) {
        details.bundledModIds = extraModIds;
        // The first pass stops as soon as it has the metadata, so the Jar-in-Jar entries are read in a second
        // pass. Skipped for the quick validity check, which only needs to know that this is a mod.
        if (level == ProcessingLevel::Full) {
            CollectBundledMods(mod.fileinfo(), details.bundledModIds, details.bundledModVersions);
        }
        details.bundledModIds.removeDuplicates();
        details.bundledModIds.removeAll(details.mod_id);
    }
    if (!isValid && !isNilMod && level == ProcessingLevel::Full) {
        // A library-style jar can have no mods.toml of its own and only carry mods through Jar-in-Jar
        // (Kotlin for Forge is built like this). Use the first nested mod id so that jar is not dropped
        // and the ids it ships still count as installed.
        QStringList nested;
        QHash<QString, QString> nestedVersions;
        CollectBundledMods(mod.fileinfo(), nested, nestedVersions);
        nested.removeDuplicates();
        if (!nested.isEmpty()) {
            details.mod_id = nested.first();
            details.name = mod.fileinfo().completeBaseName();
            details.bundledModIds = nested;
            details.bundledModIds.removeAll(details.mod_id);
            details.bundledModVersions = nestedVersions;
            mod.setDetails(details);
            return true;
        }
    }
    if (isValid) {
        mod.setDetails(details);
        return true;
    }
    return false;  // no valid mod found in archive
}

bool processFolder(Mod& mod, [[maybe_unused]] ProcessingLevel level)
{
    ModDetails details;

    QFileInfo mcmod_info(FS::PathCombine(mod.fileinfo().filePath(), "mcmod.info"));
    if (mcmod_info.exists() && mcmod_info.isFile()) {
        QFile mcmod(mcmod_info.filePath());
        if (!mcmod.open(QIODevice::ReadOnly))
            return false;
        auto data = mcmod.readAll();
        if (data.isEmpty() || data.isNull())
            return false;
        details = ReadMCModInfo(data);

        mod.setDetails(details);
        return true;
    }

    return false;  // no valid mcmod.info file found
}

bool processLitemod(Mod& mod, [[maybe_unused]] ProcessingLevel level)
{
    ModDetails details;

    MMCZip::ArchiveReader zip(mod.fileinfo().filePath());

    if (auto file = zip.goToFile("litemod.json"); file) {
        details = ReadLiteModInfo(file->readAll());

        mod.setDetails(details);
        return true;
    }

    return false;  // no valid litemod.json found in archive
}

/** Checks whether a file is valid as a mod or not. */
bool validate(QFileInfo file)
{
    Mod mod{ file };
    return ModUtils::process(mod, ProcessingLevel::BasicInfoOnly) && mod.valid();
}

bool processIconPNG(const Mod& mod, QByteArray&& raw_data, QPixmap* pixmap)
{
    auto img = QImage::fromData(raw_data);
    if (!img.isNull()) {
        *pixmap = mod.setIcon(img);
    } else {
        qWarning() << "Failed to parse mod logo:" << mod.iconPath() << "from" << mod.name();
        return false;
    }
    return true;
}

bool loadIconFile(const Mod& mod, QPixmap* pixmap)
{
    if (mod.iconPath().isEmpty()) {
        qWarning() << "No Iconfile set, be sure to parse the mod first";
        return false;
    }

    auto png_invalid = [&mod](const QString& reason) {
        qWarning() << "Mod at" << mod.fileinfo().filePath() << "does not have a valid icon:" << reason;
        return false;
    };

    switch (mod.type()) {
        case ResourceType::FOLDER: {
            QFileInfo icon_info(FS::PathCombine(mod.fileinfo().filePath(), mod.iconPath()));
            if (icon_info.exists() && icon_info.isFile()) {
                QFile icon(icon_info.filePath());
                if (!icon.open(QIODevice::ReadOnly)) {
                    return png_invalid("failed to open file " + icon_info.filePath() + " " + icon.errorString());
                }
                auto data = icon.readAll();

                bool icon_result = ModUtils::processIconPNG(mod, std::move(data), pixmap);

                icon.close();

                if (!icon_result) {
                    return png_invalid("invalid png image");  // icon invalid
                }
                return true;
            }
            return png_invalid("file '" + icon_info.filePath() + "' does not exists or is not a file");
        }
        case ResourceType::ZIPFILE: {
            MMCZip::ArchiveReader zip(mod.fileinfo().filePath());
            auto file = zip.goToFile(mod.iconPath());
            if (file) {
                auto data = file->readAll();

                bool icon_result = ModUtils::processIconPNG(mod, std::move(data), pixmap);

                if (!icon_result) {
                    return png_invalid("invalid png image");  // icon png invalid
                }
                return true;
            }
            return png_invalid("Failed to set '" + mod.iconPath() +
                               "' as current file in zip archive");  // could not set icon as current file.
        }
        case ResourceType::LITEMOD: {
            return png_invalid("litemods do not have icons");  // can lightmods even have icons?
        }
        default:
            return png_invalid("Invalid type for mod, can not load icon.");
    }
}

}  // namespace ModUtils

LocalModParseTask::LocalModParseTask(int token, ResourceType type, const QFileInfo& modFile)
    : Task(false), m_token(token), m_type(type), m_modFile(modFile), m_result(new Result())
{}

bool LocalModParseTask::abort()
{
    m_aborted.store(true);
    if (m_future.isRunning())
        m_future.cancel();
    return true;
}

void LocalModParseTask::executeTask()
{
    // The parsing (zip handling, TOML/JSON and icon decoding) is pure CPU
    // work. Run it off the UI thread so large mod folders don't freeze the
    // interface, then report the result back through the watcher.
    auto modFile = m_modFile;
    auto result = m_result;
    m_future = QtConcurrent::run(QThreadPool::globalInstance(), [modFile, result] {
        Mod mod{ modFile };
        ModUtils::process(mod, ModUtils::ProcessingLevel::Full);
        result->details = mod.details();
    });
    connect(&m_watcher, &QFutureWatcher<void>::finished, this, [this] {
        if (m_aborted)
            emitAborted();
        else
            emitSucceeded();
    });
    m_watcher.setFuture(m_future);
}
