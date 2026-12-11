namespace Old {

// A version predicate that matches every version of the other mod. Only those are turned into "breaks" entries,
// because we don't evaluate version ranges here.
bool matchesAnyVersion(const QString& predicate)
{
    const QString p = predicate.trimmed();
    return p.isEmpty() || p == "*" || p == "x" || p == "[0,)" || p == "[1,)" || p == "(,)";
}

// Fabric/Quilt let a predicate be a string or an array of strings (any of them matching is enough).
bool jsonMatchesAnyVersion(const QJsonValue& value)
{
    if (value.isUndefined() || value.isNull())
        return true;
    if (value.isString())
        return matchesAnyVersion(value.toString());
    if (value.isArray()) {
        for (const auto& entry : value.toArray()) {
            if (entry.isString() && matchesAnyVersion(entry.toString()))
                return true;
        }
    }
    return false;
}
// (anonymous namespace closed; helpers stay in Old)

ModDetails ReadMCModInfo(QByteArray contents)
{
    auto getInfoFromArray = [](QJsonArray arr) -> ModDetails {
        if (!arr.at(0).isObject()) {
            return {};
        }
        ModDetails details;
        auto firstObj = arr.at(0).toObject();
        details.mod_id = firstObj.value("modid").toString();
        auto name = firstObj.value("name").toString();
        // NOTE: ignore stupid example mods copies where the author didn't even bother to change the name
        if (name != "Example Mod") {
            details.name = name;
        }
        details.version = firstObj.value("version").toString();
        auto homeurl = firstObj.value("url").toString().trimmed();
        if (!homeurl.isEmpty()) {
            // fix up url.
            if (!homeurl.startsWith("http://") && !homeurl.startsWith("https://") && !homeurl.startsWith("ftp://")) {
                homeurl.prepend("http://");
            }
        }
        details.homeurl = homeurl;
        details.description = firstObj.value("description").toString();
        QJsonArray authors = firstObj.value("authorList").toArray();
        if (authors.size() == 0) {
            // FIXME: what is the format of this? is there any?
            authors = firstObj.value("authors").toArray();
        }

        if (firstObj.contains("logoFile")) {
            details.icon_file = firstObj.value("logoFile").toString();
        }

        for (auto author : authors) {
            details.authors.append(author.toString());
        }

        if (details.mod_id.startsWith("mod_")) {
            details.mod_id = details.mod_id.mid(4);
        }

        auto addDep = [&details](QString dep) {
            if (dep == "mod_MinecraftForge" || dep == "Forge")
                return;
            if (dep.contains(":")) {
                dep = dep.section(":", 1);
            }
            if (dep.contains("@")) {
                dep = dep.section("@", 0, 0);
            }
            if (dep.startsWith("mod_")) {
                dep = dep.mid(4);
            }
            details.dependencies.append(dep);
        };

        if (firstObj.contains("requiredMods")) {
            for (auto dep : firstObj.value("requiredMods").toArray()) {
                addDep(dep.toString());
            }
        } else if (firstObj.contains("dependencies")) {
            for (auto dep : firstObj.value("dependencies").toArray()) {
                addDep(dep.toString());
            }
        }

        return details;
    };
    QJsonParseError jsonError;
    QJsonDocument jsonDoc = QJsonDocument::fromJson(contents, &jsonError);
    // this is the very old format that had just the array
    if (jsonDoc.isArray()) {
        return getInfoFromArray(jsonDoc.array());
    } else if (jsonDoc.isObject()) {
        auto val = jsonDoc.object().value("modinfoversion");
        if (val.isUndefined()) {
            val = jsonDoc.object().value("modListVersion");
        }

        int version = val.toInt(-1);

        // Some mods set the number with "", so it's a String instead
        if (version < 0)
            version = val.toString("").toInt();

        if (version != 2) {
            qWarning() << QString(R"(The value of 'modListVersion' is "%1" (expected "2")! The file may be corrupted.)").arg(version);
            qWarning() << "The contents of 'mcmod.info' are as follows:";
            qWarning() << contents;
        }

        auto arrVal = jsonDoc.object().value("modlist");
        if (arrVal.isUndefined()) {
            arrVal = jsonDoc.object().value("modList");
        }
        if (arrVal.isArray()) {
            return getInfoFromArray(arrVal.toArray());
        }
    }
    return {};
}

// https://github.com/MinecraftForge/Documentation/blob/5ab4ba6cf9abc0ac4c0abd96ad187461aefd72af/docs/gettingstarted/structuring.md
ModDetails ReadMCModTOML(QByteArray contents)
{
    ModDetails details;

    toml::table tomlData;
#if TOML_EXCEPTIONS
    try {
        tomlData = toml::parse(contents.toStdString());
    } catch ([[maybe_unused]] const toml::parse_error& err) {
        return {};
    }
#else
    toml::parse_result result = toml::parse(contents.toStdString());
    if (!result) {
        return {};
    }
    tomlData = result.table();
#endif

    // array defined by [[mods]]
    auto tomlModsArr = tomlData["mods"].as_array();
    if (!tomlModsArr) {
        qWarning() << "Corrupted mods.toml? Couldn't find [[mods]] array!";
        return {};
    }

    // we only really care about the first element, since multiple mods in one file is not supported by us at the moment
    auto tomlModsTable0 = tomlModsArr->get(0);
    if (!tomlModsTable0) {
        qWarning() << "Corrupted mods.toml? [[mods]] didn't have an element at index 0!";
        return {};
    }
    auto modsTable = tomlModsTable0->as_table();
    if (!modsTable) {
        qWarning() << "Corrupted mods.toml? [[mods]] was not a table!";
        return {};
    }

    // mandatory properties - always in [[mods]]
    if (auto modIdDatum = (*modsTable)["modId"].as_string()) {
        details.mod_id = QString::fromStdString(modIdDatum->get());
    }
    if (auto versionDatum = (*modsTable)["version"].as_string()) {
        details.version = QString::fromStdString(versionDatum->get());
    }
    if (auto displayNameDatum = (*modsTable)["displayName"].as_string()) {
        details.name = QString::fromStdString(displayNameDatum->get());
    }
    if (auto descriptionDatum = (*modsTable)["description"].as_string()) {
        details.description = QString::fromStdString(descriptionDatum->get());
    }

    // optional properties - can be in the root table or [[mods]]
    QString authors = "";
    if (auto authorsDatum = tomlData["authors"].as_string()) {
        authors = QString::fromStdString(authorsDatum->get());
    } else if (auto authorsDatumMods = (*modsTable)["authors"].as_string()) {
        authors = QString::fromStdString(authorsDatumMods->get());
    }
    if (!authors.isEmpty()) {
        details.authors.append(authors);
    }

    QString homeurl = "";
    if (auto homeurlDatum = tomlData["displayURL"].as_string()) {
        homeurl = QString::fromStdString(homeurlDatum->get());
    } else if (auto homeurlDatumMods = (*modsTable)["displayURL"].as_string()) {
        homeurl = QString::fromStdString(homeurlDatumMods->get());
    }
    // fix up url.
    if (!homeurl.isEmpty() && !homeurl.startsWith("http://") && !homeurl.startsWith("https://") && !homeurl.startsWith("ftp://")) {
        homeurl.prepend("http://");
    }
    details.homeurl = homeurl;

    QString issueTrackerURL = "";
    if (auto issueTrackerURLDatum = tomlData["issueTrackerURL"].as_string()) {
        issueTrackerURL = QString::fromStdString(issueTrackerURLDatum->get());
    } else if (auto issueTrackerURLDatumMods = (*modsTable)["issueTrackerURL"].as_string()) {
        issueTrackerURL = QString::fromStdString(issueTrackerURLDatumMods->get());
    }
    details.issue_tracker = issueTrackerURL;

    QString license = "";
    if (auto licenseDatum = tomlData["license"].as_string()) {
        license = QString::fromStdString(licenseDatum->get());
    } else if (auto licenseDatumMods = (*modsTable)["license"].as_string()) {
        license = QString::fromStdString(licenseDatumMods->get());
    }
    if (!license.isEmpty())
        details.licenses.append(ModLicense(license));

    QString logoFile = "";
    if (auto logoFileDatum = tomlData["logoFile"].as_string()) {
        logoFile = QString::fromStdString(logoFileDatum->get());
    } else if (auto logoFileDatumMods = (*modsTable)["logoFile"].as_string()) {
        logoFile = QString::fromStdString(logoFileDatumMods->get());
    }
    details.icon_file = logoFile;

    auto parseDep = [&details](toml::array* dependencies) {
        static const QStringList ignoreModIds = { "", "forge", "neoforge", "minecraft" };
        if (!dependencies) {
            return;
        }
        auto isNeoForgeDep = [](toml::table* t) {
            auto type = (*t)["type"].as_string();
            return type && type->get() == "required";
        };
        auto isForgeDep = [](toml::table* t) {
            auto mandatory = (*t)["mandatory"].as_boolean();
            return mandatory && mandatory->get();
        };
        for (auto& dep : *dependencies) {
            auto dep_table = dep.as_table();
            if (!dep_table) {
                continue;
            }
            auto modId = (*dep_table)["modId"].as_string();
            if (!modId || ignoreModIds.contains(QString::fromStdString(modId->get()))) {
                continue;
            }
            if (isNeoForgeDep(dep_table) || isForgeDep(dep_table)) {
                const QString id = QString::fromStdString(modId->get());
                details.dependencies.append(id);
                // remember the version range too: "requires foo" and "requires foo [1.3.8,1.4)"
                // are very different things, and the game enforces the latter
                if (auto rangeDatum = (*dep_table)["versionRange"].as_string()) {
                    const QString range = QString::fromStdString(rangeDatum->get()).trimmed();
                    if (!range.isEmpty())
                        details.dependencyRanges.insert(id, range);
                }
            } else if (auto type = (*dep_table)["type"].as_string(); type && type->get() == "incompatible") {
                QString range;
                if (auto rangeDatum = (*dep_table)["versionRange"].as_string()) {
                    range = QString::fromStdString(rangeDatum->get());
                }
                if (matchesAnyVersion(range)) {
                    details.breaks.append(QString::fromStdString(modId->get()));
                }
            }
        }
    };

    if (tomlData.contains("dependencies")) {
        auto depValue = tomlData["dependencies"];
        if (auto array = depValue.as_array()) {
            parseDep(array);
        } else if (auto depTable = depValue.as_table()) {
            auto expectedKey = details.mod_id.toStdString();
            if (!depTable->contains(expectedKey)) {
                if (auto it = depTable->begin(); it != depTable->end()) {
                    expectedKey = it->first;
                }
            }
            if ((array = (*depTable)[expectedKey].as_array())) {
                parseDep(array);
            }
        }
    }

    return details;
}

// https://fabricmc.net/wiki/documentation:fabric_mod_json
ModDetails ReadFabricModInfo(QByteArray contents)
{
    QJsonParseError jsonError;
    QJsonDocument jsonDoc = QJsonDocument::fromJson(contents, &jsonError);
    auto object = jsonDoc.object();
    auto schemaVersion = object.contains("schemaVersion") ? object.value("schemaVersion").toInt(0) : 0;

    ModDetails details;

    details.mod_id = object.value("id").toString();
    details.version = object.value("version").toString();

    details.name = object.contains("name") ? object.value("name").toString() : details.mod_id;
    details.description = object.value("description").toString();

    if (schemaVersion >= 1) {
        QJsonArray authors = object.value("authors").toArray();
        for (auto author : authors) {
            if (author.isObject()) {
                details.authors.append(author.toObject().value("name").toString());
            } else {
                details.authors.append(author.toString());
            }
        }

        if (object.contains("contact")) {
            QJsonObject contact = object.value("contact").toObject();

            if (contact.contains("homepage")) {
                details.homeurl = contact.value("homepage").toString();
            }
            if (contact.contains("issues")) {
                details.issue_tracker = contact.value("issues").toString();
            }
        }

        if (object.contains("license")) {
            auto license = object.value("license");
            if (license.isArray()) {
                for (auto l : license.toArray()) {
                    if (l.isString()) {
                        details.licenses.append(ModLicense(l.toString()));
                    } else if (l.isObject()) {
                        auto obj = l.toObject();
                        details.licenses.append(ModLicense(obj.value("name").toString(), obj.value("id").toString(),
                                                           obj.value("url").toString(), obj.value("description").toString()));
                    }
                }
            } else if (license.isString()) {
                details.licenses.append(ModLicense(license.toString()));
            } else if (license.isObject()) {
                auto obj = license.toObject();
                details.licenses.append(ModLicense(obj.value("name").toString(), obj.value("id").toString(), obj.value("url").toString(),
                                                   obj.value("description").toString()));
            }
        }

        if (object.contains("icon")) {
            auto icon = object.value("icon");
            if (icon.isObject()) {
                auto obj = icon.toObject();
                // take the largest icon
                int largest = 0;
                for (auto key : obj.keys()) {
                    auto size = key.split('x').first().toInt();
                    if (size > largest) {
                        largest = size;
                    }
                }
                if (largest > 0) {
                    auto key = QString::number(largest) + "x" + QString::number(largest);
                    details.icon_file = obj.value(key).toString();
                } else {  // parsing the sizes failed
                    // take the first
                    if (auto it = obj.begin(); it != obj.end()) {
                        details.icon_file = it->toString();
                    }
                }
            } else if (icon.isString()) {
                details.icon_file = icon.toString();
            }
        }

        if (object.contains("depends")) {
            auto depends = object.value("depends");
            if (depends.isObject()) {
                auto obj = depends.toObject();
                for (auto key : obj.keys()) {
                    if (key != "fabricloader" && key != "minecraft" && key != "java" && !key.startsWith("fabric-")) {
                        details.dependencies.append(key);
                        // a single string is a version predicate like ">=1.3 <1.4"; arrays are
                        // alternatives, which we leave alone (any of them may hold)
                        if (obj.value(key).isString()) {
                            const QString predicate = obj.value(key).toString().trimmed();
                            if (!predicate.isEmpty())
                                details.dependencyRanges.insert(key, predicate);
                        }
                    }
                }
            }
        }
        // "breaks": the game refuses to start when one of these is present (in a matching version)
        if (object.value("breaks").isObject()) {
            const auto obj = object.value("breaks").toObject();
            for (const auto& key : obj.keys()) {
                if (key != "fabricloader" && key != "minecraft" && jsonMatchesAnyVersion(obj.value(key))) {
                    details.breaks.append(key);
                }
            }
        }
    }
    return details;
}

// https://github.com/QuiltMC/rfcs/blob/master/specification/0002-quilt.mod.json.md
ModDetails ReadQuiltModInfo(QByteArray contents)
{
    ModDetails details;
    try {
        QJsonParseError jsonError;
        QJsonDocument jsonDoc = QJsonDocument::fromJson(contents, &jsonError);
        auto object = Json::requireObject(jsonDoc, "quilt.mod.json");
        auto schemaVersion = object.value("schema_version").toInt();

        // https://github.com/QuiltMC/rfcs/blob/be6ba280d785395fefa90a43db48e5bfc1d15eb4/specification/0002-quilt.mod.json.md
        if (schemaVersion == 1) {
            auto modInfo = Json::requireObject(object.value("quilt_loader"), "Quilt mod info");

            details.mod_id = Json::requireString(modInfo.value("id"), "Mod ID");
            details.version = Json::requireString(modInfo.value("version"), "Mod version");

            auto modMetadata = modInfo.value("metadata").toObject();

            details.name = modMetadata.value("name").toString(details.mod_id);
            details.description = modMetadata.value("description").toString();

            auto modContributors = modMetadata.value("contributors").toObject();

            // We don't really care about the role of a contributor here
            details.authors += modContributors.keys();

            auto modContact = modMetadata.value("contact").toObject();

            if (modContact.contains("homepage")) {
                details.homeurl = Json::requireString(modContact.value("homepage"));
            }
            if (modContact.contains("issues")) {
                details.issue_tracker = Json::requireString(modContact.value("issues"));
            }

            if (modMetadata.contains("license")) {
                auto license = modMetadata.value("license");
                if (license.isArray()) {
                    for (auto l : license.toArray()) {
                        if (l.isString()) {
                            details.licenses.append(ModLicense(l.toString()));
                        } else if (l.isObject()) {
                            auto obj = l.toObject();
                            details.licenses.append(ModLicense(obj.value("name").toString(), obj.value("id").toString(),
                                                               obj.value("url").toString(), obj.value("description").toString()));
                        }
                    }
                } else if (license.isString()) {
                    details.licenses.append(ModLicense(license.toString()));
                } else if (license.isObject()) {
                    auto obj = license.toObject();
                    details.licenses.append(ModLicense(obj.value("name").toString(), obj.value("id").toString(),
                                                       obj.value("url").toString(), obj.value("description").toString()));
                }
            }

            if (modMetadata.contains("icon")) {
                auto icon = modMetadata.value("icon");
                if (icon.isObject()) {
                    auto obj = icon.toObject();
                    // take the largest icon
                    int largest = 0;
                    for (auto key : obj.keys()) {
                        auto size = key.split('x').first().toInt();
                        if (size > largest) {
                            largest = size;
                        }
                    }
                    if (largest > 0) {
                        auto key = QString::number(largest) + "x" + QString::number(largest);
                        details.icon_file = obj.value(key).toString();
                    } else {  // parsing the sizes failed
                        // take the first
                        if (auto it = obj.begin(); it != obj.end()) {
                            details.icon_file = it->toString();
                        }
                    }
                } else if (icon.isString()) {
                    details.icon_file = icon.toString();
                }
            }
            // note: "depends" and "breaks" live inside "quilt_loader", not at the top level of quilt.mod.json
            if (modInfo.value("breaks").isArray()) {
                for (const auto& entry : modInfo.value("breaks").toArray()) {
                    if (entry.isString()) {
                        details.breaks.append(entry.toString());
                    } else if (entry.isObject()) {
                        const auto obj = entry.toObject();
                        const auto id = obj.value("id").toString();
                        if (!id.isEmpty() && id != "minecraft" && jsonMatchesAnyVersion(obj.value("versions")))
                            details.breaks.append(id);
                    }
                }
            }
            if (modInfo.contains("depends")) {
                auto depends = modInfo.value("depends");
                if (depends.isArray()) {
                    auto array = depends.toArray();
                    for (auto obj : array) {
                        QString modId;
                        if (obj.isString()) {
                            modId = obj.toString();
                        } else if (obj.isObject()) {
                            auto objValue = obj.toObject();
                            modId = objValue.value("id").toString();
                            if (objValue.contains("optional") && objValue.value("optional").toBool()) {
                                continue;
                            }
                        } else {
                            continue;
                        }
                        if (modId != "minecraft" && !modId.startsWith("quilt_")) {
                            details.dependencies.append(modId);
                        }
                    }
                }
            }
        }

    } catch (const Exception& e) {
        qWarning() << "Unable to parse mod info:" << e.cause();
    }
    return details;
}

ModDetails ReadForgeInfo(QByteArray contents)
{
    ModDetails details;
    // Read the data
    details.name = "Minecraft Forge";
    details.mod_id = "Forge";
    details.homeurl = "http://www.minecraftforge.net/forum/";
    INIFile ini;
    if (!ini.loadFile(contents))
        return details;

    QString major = ini.get("forge.major.number", "0").toString();
    QString minor = ini.get("forge.minor.number", "0").toString();
    QString revision = ini.get("forge.revision.number", "0").toString();
    QString build = ini.get("forge.build.number", "0").toString();

    details.version = major + "." + minor + "." + revision + "." + build;
    return details;
}

ModDetails ReadLiteModInfo(QByteArray contents)
{
    ModDetails details;
    QJsonParseError jsonError;
    QJsonDocument jsonDoc = QJsonDocument::fromJson(contents, &jsonError);
    auto object = jsonDoc.object();
    if (object.contains("name")) {
        details.mod_id = details.name = object.value("name").toString();
    }
    if (object.contains("version")) {
        details.version = object.value("version").toString("");
    } else {
        details.version = object.value("revision").toString("");
    }
    details.mcversion = object.value("mcversion").toString();
    auto author = object.value("author").toString();
    if (!author.isEmpty()) {
        details.authors.append(author);
    }
    details.description = object.value("description").toString();
    details.homeurl = object.value("url").toString();
    return details;
}

// https://git.sleeping.town/unascribed/NilLoader/src/commit/d7fc87b255fc31019ff90f80d45894927fac6efc/src/main/java/nilloader/api/NilMetadata.java#L64
ModDetails ReadNilModInfo(QByteArray contents, QString fname)
{
    ModDetails details;

    QDCSS cssData = QDCSS(contents);
    auto name = cssData.get("@nilmod.name");
    auto desc = cssData.get("@nilmod.description");
    auto authors = cssData.get("@nilmod.authors");

    if (name->has_value()) {
        details.name = name->value();
    }
    if (desc->has_value()) {
        details.description = desc->value();
    }
    if (authors->has_value()) {
        details.authors.append(authors->value());
    }
    details.version = cssData.get("@nilmod.version")->value_or("?");

    details.mod_id = fname.remove(".nilmod.css");

    return details;
}

namespace {
// Every modId declared in a (neoforge.)mods.toml, in file order. A jar can declare several [[mods]].
QStringList ReadAllTOMLModIds(const QByteArray& contents)
{
    QStringList ids;
    toml::table tomlData;
#if TOML_EXCEPTIONS
    try {
        tomlData = toml::parse(contents.toStdString());
    } catch ([[maybe_unused]] const toml::parse_error& err) {
        return ids;
    }
#else
    toml::parse_result result = toml::parse(contents.toStdString());
    if (!result) {
        return ids;
    }
    tomlData = result.table();
#endif
    if (auto modsArr = tomlData["mods"].as_array()) {
        for (auto& entry : *modsArr) {
            if (auto table = entry.as_table()) {
                if (auto modId = (*table)["modId"].as_string()) {
                    ids.append(QString::fromStdString(modId->get()));
                }
            }
        }
    }
    return ids;
}

constexpr int kMaxJarJarDepth = 4;

// The mod id and version of a nested jar's metadata, when its format is one we can read.
// The id is empty for formats we don't parse (mcmod.info, nilmod, ...) or unparsable input; the
// version may be empty even then, as not every metadata declares one.
QPair<QString, QString> ReadNestedModInfo(const QByteArray& contents, const QString& metadataFileName)
{
    if (metadataFileName == "fabric.mod.json" || metadataFileName == "quilt.mod.json") {
        QJsonParseError jsonError;
        const QJsonDocument doc = QJsonDocument::fromJson(contents, &jsonError);
        if (jsonError.error != QJsonParseError::NoError)
            return {};
        const QJsonObject object = doc.object();
        if (metadataFileName == "fabric.mod.json")
            return { object.value("id").toString(), object.value("version").toString() };
        const QJsonObject loader = object.value("quilt_loader").toObject();
        return { loader.value("id").toString(), loader.value("version").toString() };
    }
    // mods.toml / neoforge.mods.toml: the first [[mods]] entry's modId and version
    toml::table tomlData;
#if TOML_EXCEPTIONS
    try {
        tomlData = toml::parse(contents.toStdString());
    } catch ([[maybe_unused]] const toml::parse_error& err) {
        return {};
    }
#else
    toml::parse_result result = toml::parse(contents.toStdString());
    if (!result) {
        return {};
    }
    tomlData = result.table();
#endif
    if (auto modsArr = tomlData["mods"].as_array()) {
        for (auto& entry : *modsArr) {
            if (auto table = entry.as_table()) {
                auto modId = (*table)["modId"].as_string();
                if (!modId)
                    continue;
                QString version;
                if (auto v = (*table)["version"].as_string())
                    version = QString::fromStdString(v->get());
                return { QString::fromStdString(modId->get()), version };
            }
        }
    }
    return {};
}

// Collects the mod ids of everything shipped through Jar-in-Jar inside the jar at jarPath.
// NeoForge/Forge nest their jars under META-INF/jarjar/, Fabric/Quilt under META-INF/jars/. The
// nested entries are real jars with their own metadata (and possibly their own nested jars), so
// each one is copied to a temporary file and read the same way. Maven coordinates in
// META-INF/jarjar/metadata.json are not mod ids, which is why that file is not used.

}}  // namespace Old
