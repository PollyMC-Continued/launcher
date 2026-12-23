// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (c) 2026 PollyMC-Continued Contributors
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "SkinMcSkinAPI.h"

#include <algorithm>
#include <memory>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

#include "Application.h"
#include "FileSystem.h"
#include "minecraft/skins/SkinModel.h"
#include "net/Download.h"
#include "net/NetJob.h"

namespace SkinMc {

API::API(QObject* parent) : QObject(parent) {}

QString API::pageUrl(const QString& hash)
{
    return QStringLiteral("https://skinmc.net/skins/%1").arg(hash);
}

static QString textureCachePath(const QString& hash)
{
    return FS::PathCombine(APPLICATION->dataRoot(), "cache", "skins", hash + ".png");
}

static QString encode(const QString& text)
{
    return QString::fromUtf8(QUrl::toPercentEncoding(text));
}

// GETs url as bytes and reports through callback(response, error); exactly one is set.
static NetJob::Ptr fetchBytes(QObject* context, const QUrl& url, std::function<void(const QByteArray*, const QString&)> callback)
{
    auto job = makeShared<NetJob>(QStringLiteral("Download"), APPLICATION->network());
    job->setAskRetry(false);
    auto [action, response] = Net::Download::makeByteArray(url);
    job->addNetAction(action);
    QObject::connect(job.get(), &NetJob::succeeded, context, [response, callback] { callback(response, {}); });
    QObject::connect(job.get(), &NetJob::failed, context, [callback](const QString& reason) { callback(nullptr, reason); });
    QObject::connect(job.get(), &NetJob::aborted, context, [] {});
    job->start();
    return job;
}

// 32-char uuid without dashes -> 8-4-4-4-12 dashed form
static QString dashUuid(const QString& uuid)
{
    if (uuid.size() != 32)
        return uuid;
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(uuid.left(8), uuid.mid(8, 4), uuid.mid(12, 4), uuid.mid(16, 4), uuid.mid(20));
}

// Slim detection mirroring CrestLauncher's infer_slim: slim skins leave the
// classic-only arm columns transparent (or fill them solid black/white).
static bool detectSlim(const QImage& texture)
{
    if (texture.height() < 64 || texture.width() % 64 != 0)
        return false;
    const int scale = texture.width() / 64;
    const QRect regions[] = { { 50, 16, 2, 4 }, { 54, 20, 2, 12 }, { 42, 48, 2, 4 }, { 46, 52, 2, 12 } };
    bool anyTransparent = false, allBlack = true, allWhite = true;
    for (const auto& region : regions) {
        const QRect scaled(region.x() * scale, region.y() * scale, region.width() * scale, region.height() * scale);
        for (int y = scaled.top(); y <= scaled.bottom(); ++y) {
            for (int x = scaled.left(); x <= scaled.right(); ++x) {
                const QColor pixel = texture.pixelColor(x, y);
                if (pixel.alpha() != 255)
                    anyTransparent = true;
                if (pixel.red() != 0 || pixel.green() != 0 || pixel.blue() != 0 || pixel.alpha() != 255)
                    allBlack = false;
                if (pixel.red() != 255 || pixel.green() != 255 || pixel.blue() != 255 || pixel.alpha() != 255)
                    allWhite = false;
            }
        }
    }
    return anyTransparent || allBlack || allWhite;
}

static bool fillFromPng(const SkinPtr& skin, const QByteArray& png)
{
    QImage image;
    if (!image.loadFromData(png, "PNG") || image.isNull())
        return false;
    auto texture = SkinModel::normalizeTexture(image);
    if (texture.width() != 64 || (texture.height() != 32 && texture.height() != 64)) {
        qWarning() << "SkinMc: texture for" << skin->hash << "is not a minecraft skin";
        return false;
    }
    if (!skin->slimKnown)
        skin->slim = detectSlim(texture);
    skin->texture = texture;
    skin->preview = SkinModel::previewFor(texture, skin->slim);
    if (!skin->hash.isEmpty())
        API::cacheTexture(skin);
    return true;
}

bool API::loadCached(const SkinPtr& skin)
{
    if (skin->hash.isEmpty())
        return false;
    auto path = textureCachePath(skin->hash);
    if (!QFileInfo::exists(path))
        return false;
    QImage image(path);
    if (image.isNull())
        return false;
    auto texture = SkinModel::normalizeTexture(image);
    if (texture.width() != 64 || (texture.height() != 32 && texture.height() != 64))
        return false;
    skin->texture = texture;
    skin->preview = SkinModel::previewFor(texture, skin->slim);
    skin->texturePath = path;
    return true;
}

bool API::cacheTexture(const SkinPtr& skin)
{
    if (skin->hash.isEmpty())
        return false;
    auto path = textureCachePath(skin->hash);
    FS::ensureFolderPathExists(QFileInfo(path).absolutePath());
    if (skin->texture.save(path, "PNG")) {
        skin->texturePath = path;
        return true;
    }
    return false;
}

NetJob::Ptr API::lookupPlayer(const QString& name, LookupCallback callback)
{
    auto first = fetchBytes(this, QUrl(QStringLiteral("https://api.mojang.com/users/profiles/minecraft/%1").arg(encode(name))),
                            [this, name, callback](const QByteArray* response, const QString& error) {
                                if (error.isEmpty() && response) {
                                    QJsonParseError parseError{};
                                    auto doc = QJsonDocument::fromJson(*response, &parseError);
                                    if (parseError.error == QJsonParseError::NoError) {
                                        const auto object = doc.object();
                                        const auto id = object["id"].toString();
                                        const auto canonical = object["name"].toString(name);
                                        if (!id.isEmpty()) {
                                            auto second = fetchBytes(
                                                this, QUrl(QStringLiteral("https://sessionserver.mojang.com/session/minecraft/profile/%1").arg(dashUuid(id))),
                                                [id, canonical, callback](const QByteArray* profileResponse, const QString& profileError) {
                                                    QUrl skinUrl;
                                                    bool slim = false;
                                                    if (!profileError.isEmpty() || !profileResponse) {
                                                        callback(id, canonical, skinUrl, slim, profileError);
                                                        return;
                                                    }
                                                    QJsonParseError parseError{};
                                                    auto doc = QJsonDocument::fromJson(*profileResponse, &parseError);
                                                    if (parseError.error == QJsonParseError::NoError) {
                                                        for (const auto& property : doc.object()["properties"].toArray()) {
                                                            if (property.toObject()["name"].toString() != QStringLiteral("textures"))
                                                                continue;
                                                            auto decoded = QJsonDocument::fromJson(
                                                                QByteArray::fromBase64(property.toObject()["value"].toString().toLatin1()));
                                                            auto skin = decoded.object()["textures"].toObject()["SKIN"].toObject();
                                                            skinUrl = QUrl(skin["url"].toString());
                                                            slim = skin["metadata"].toObject()["model"].toString() == QStringLiteral("slim");
                                                        }
                                                    }
                                                    callback(id, canonical, skinUrl, slim, {});
                                                });
                                            m_textureJobs << second;
                                            return;
                                        }
                                    }
                                }
                                callback({}, name, {}, false, error.isEmpty() ? QStringLiteral("Player not found") : error);
                            });
    m_textureJobs << first;
    return first;
}

// Parse SkinMC catalog HTML (the trending page) into entries, mirroring
// CrestLauncher's parse_skinmc_cards: skin uuid from each card link, wearer
// name and "x ago" caption from the markup that follows it.
static QList<SkinPtr> parseSkinMcCards(const QString& html, int& totalFound)
{
    const QRegularExpression cardRe(QStringLiteral("href=\"https://skinmc\\.net/skins/([0-9a-f-]{36})\""));
    const QRegularExpression nameRe(QStringLiteral("account-info.*?>\\s*([A-Za-z0-9_]{3,16})\\s*<"),
                                    QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpression timeRe(QStringLiteral("(\\d+\\s+(?:seconds?|minutes?|hours?|days?|weeks?|months?|years?)\\s+ago)"));

    struct Hit {
        qsizetype start;
        QString uuid;
    };
    QList<Hit> hits;
    QSet<QString> seen;
    for (auto it = cardRe.globalMatch(html); it.hasNext();) {
        auto match = it.next();
        auto uuid = match.captured(1);
        if (seen.contains(uuid))
            continue;
        seen.insert(uuid);
        hits.append({ match.capturedStart(), uuid });
    }
    totalFound = hits.size();

    QList<SkinPtr> result;
    for (int i = 0; i < hits.size() && result.size() < 18; ++i) {
        const qsizetype next = (i + 1 < hits.size()) ? hits.at(i + 1).start : html.size();
        const qsizetype length = qMin(next - hits.at(i).start, qsizetype(3500));
        const auto segment = html.mid(hits.at(i).start, length);
        auto skin = QSharedPointer<Skin>::create();
        skin->hash = hits.at(i).uuid;
        const auto nameMatch = nameRe.match(segment);
        skin->username = nameMatch.hasMatch() ? nameMatch.captured(1) : QStringLiteral("skin ") + hits.at(i).uuid.left(8);
        const auto timeMatch = timeRe.match(segment);
        skin->createdAt = timeMatch.hasMatch() ? timeMatch.captured(1) : QString();
        skin->textureUrl = QUrl(QStringLiteral("https://skinmc.net/api/v1/renders/skins/%1/skin").arg(skin->hash));
        result << skin;
    }
    return result;
}

// Curated famous-players fallback, resolved through Mojang in fetchTextures,
// like CrestLauncher's TRENDING list. Later pages rotate the list.
static QList<SkinPtr> trendingPage(int page)
{
    static const QStringList kTrending = { "jeb_",   "Grumm",          "Notch",          "Dinnerbone",     "Technoblade",
                                           "dreamwastaken", "CaptainSparklez", "Skyth",     "MumboJumbo",     "Grian",
                                           "Etho",    "Xisuma",         "Keralis",        "Docm77",         "Zedaph",
                                           "Tango",   "impulseSV",      "PearlescentMoon" };
    auto names = kTrending;
    if (page > 1 && !names.isEmpty()) {
        const auto shift = (page - 1) * 6 % names.size();
        std::rotate(names.begin(), names.begin() + shift, names.end());
    }

    QList<SkinPtr> result;
    for (const auto& name : names) {
        if (result.size() >= 18)
            break;
        auto skin = QSharedPointer<Skin>::create();
        skin->username = name;
        result << skin;
    }
    return result;
}

NetJob::Ptr API::catalogPage(int page, PageCallback callback)
{
    auto url = QUrl(QStringLiteral("https://skinmc.net/skins?sort=popular&page=%1").arg(page));
    return fetchBytes(this, url, [this, page, callback](const QByteArray* response, const QString& error) {
        SkinPage result;
        result.page = page;
        if (!error.isEmpty() || !response) {
            result.skins = trendingPage(page);
            result.hasMore = true;
            callback(result, {});
            return;
        }
        int totalFound = 0;
        result.skins = parseSkinMcCards(QString::fromUtf8(*response), totalFound);
        if (result.skins.isEmpty()) {
            result.skins = trendingPage(page);
            result.hasMore = true;
        } else {
            result.hasMore = totalFound >= 18;
        }
        callback(result, {});
    });
}

NetJob::Ptr API::fetchSkins(int page, const QString& query, PageCallback callback)
{
    if (m_pageJob && m_pageJob->isRunning())
        m_pageJob->abort();
    m_pageJob = nullptr;

    if (query.isEmpty()) {
        m_pageJob = catalogPage(page, callback);
        return m_pageJob;
    }

    // a name search is a direct Mojang lookup for that player's current skin
    m_pageJob = lookupPlayer(query, [page, callback](const QString& uuid, const QString& name, const QUrl& skinUrl, bool slim, const QString&) {
        SkinPage result;
        result.page = page;
        result.playerName = name;
        if (!skinUrl.isEmpty()) {
            auto skin = QSharedPointer<Skin>::create();
            skin->hash = uuid;
            skin->username = name;
            skin->textureUrl = skinUrl;
            skin->slim = slim;
            skin->slimKnown = true;
            result.skins = { skin };
        }
        callback(result, {});
    });
    return m_pageJob;
}

NetJob::Ptr API::fetchTextures(const QList<SkinPtr>& skins, EachCallback each, DoneCallback done)
{
    m_textureJobs.removeIf([](const NetJob::Ptr& job) { return job->isFinished(); });

    struct State {
        int remaining = 0;
        QString error;
    };
    auto state = std::make_shared<State>();
    NetJob::Ptr lastJob;

    auto finishOne = [state, done](const QString& error) {
        if (!error.isEmpty() && state->error.isEmpty())
            state->error = error;
        if (--state->remaining == 0 && done)
            done(state->error);
    };

    for (const auto& skin : skins) {
        if (loadCached(skin)) {
            if (each)
                each(skin);
            continue;
        }
        state->remaining++;

        if (!skin->textureUrl.isEmpty()) {
            lastJob = fetchBytes(this, skin->textureUrl, [skin, each, finishOne](const QByteArray* response, const QString& error) {
                if (response && fillFromPng(skin, *response)) {
                    if (each)
                        each(skin);
                    finishOne({});
                } else {
                    finishOne(error.isEmpty() ? QStringLiteral("Downloaded image is not a skin") : error);
                }
            });
            m_textureJobs << lastJob;
        } else {
            // fallback-list entry: resolve the player's current skin through Mojang first
            lastJob = lookupPlayer(skin->username, [this, skin, each, finishOne](const QString& uuid, const QString& name, const QUrl& skinUrl, bool slim, const QString& error) {
                if (uuid.isEmpty() || skinUrl.isEmpty()) {
                    finishOne(error.isEmpty() ? QStringLiteral("Player has no custom skin") : error);
                    return;
                }
                skin->hash = uuid;
                skin->username = name;
                skin->textureUrl = skinUrl;
                skin->slim = slim;
                skin->slimKnown = true;
                if (loadCached(skin)) {
                    if (each)
                        each(skin);
                    finishOne({});
                    return;
                }
                auto job = fetchBytes(this, skinUrl, [skin, each, finishOne](const QByteArray* response, const QString& bytesError) {
                    if (response && fillFromPng(skin, *response)) {
                        if (each)
                            each(skin);
                        finishOne({});
                    } else {
                        finishOne(bytesError.isEmpty() ? QStringLiteral("Downloaded image is not a skin") : bytesError);
                    }
                });
                m_textureJobs << job;
            });
            m_textureJobs << lastJob;
        }
    }

    if (state->remaining == 0) {
        if (done)
            done({});
        return nullptr;
    }
    return lastJob;
}

void API::abortAll()
{
    if (m_pageJob && m_pageJob->isRunning())
        m_pageJob->abort();
    for (const auto& job : m_textureJobs)
        if (job && job->isRunning())
            job->abort();
    m_pageJob = nullptr;
    m_textureJobs.clear();
}

}  // namespace SkinMc
