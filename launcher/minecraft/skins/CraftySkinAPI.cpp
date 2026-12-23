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

#include "CraftySkinAPI.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include "Application.h"
#include "FileSystem.h"
#include "QObjectPtr.h"
#include "net/ByteArraySink.h"
#include "net/Download.h"
#include "net/NetJob.h"

static QString baseUrl()
{
    return QStringLiteral("https://api.crafty.gg/api/v2");
}

static QString encode(const QString& text)
{
    return QString::fromUtf8(QUrl::toPercentEncoding(text));
}

namespace {

// One budget for every crafty.gg request, so the 150/minute API limit is never reached.
class RateGate {
   public:
    RateGate() { m_clock.start(); }

    // Milliseconds to wait, or 0 when the request may start right now (its start is then reserved).
    int acquire()
    {
        const qint64 now = m_clock.elapsed();
        while (!m_starts.isEmpty() && now - m_starts.first() >= kWindowMs)
            m_starts.removeFirst();
        qint64 ready = now;
        if (!m_starts.isEmpty())
            ready = qMax(ready, m_starts.last() + kSpacingMs);
        if (m_starts.size() >= kBudget)
            ready = qMax(ready, m_starts.first() + kWindowMs);
        if (ready > now) {
            // the slot is reserved even when it lies in the future, so waiters stagger instead of firing together
            m_starts.append(ready);
            return int(ready - now);
        }
        m_starts.append(now);
        return 0;
    }

   private:
    static constexpr int kBudget = 120;         // rolling budget, the API allows 150
    static constexpr qint64 kWindowMs = 60000;  // rate limit window
    static constexpr qint64 kSpacingMs = 500;   // minimum gap between two request starts
    QElapsedTimer m_clock;
    QList<qint64> m_starts;
};

RateGate& gate()
{
    static RateGate instance;
    return instance;
}

// A crafty.gg download that waits for its turn in the rate gate instead of firing immediately.
class PacedDownload : public Net::Download {
   public:
    static std::pair<Net::Download::Ptr, QByteArray*> makeByteArray(const QUrl& url);

   protected:
    void executeTask() override;
};

std::pair<Net::Download::Ptr, QByteArray*> PacedDownload::makeByteArray(const QUrl& url)
{
    auto dl = makeShared<PacedDownload>();
    dl->setUrl(url);
    dl->setObjectName(QString("BYTES:") + url.toString());
    // a rate limited reply is retried after the wait the server asks for instead of failing the page
    dl->enableAutoRetry(true);

    auto sink = std::make_unique<Net::ByteArraySink>();
    QByteArray* response = sink->output();
    dl->m_sink = std::move(sink);

    return { dl, response };
}

void PacedDownload::executeTask()
{
    const auto wait = getState() == Task::State::Running ? gate().acquire() : 0;
    if (wait > 0) {
        // the task stays running while it waits, the base class still emits the final signals
        QTimer::singleShot(wait, this, [this] { Net::Download::executeTask(); });
        return;
    }
    Net::Download::executeTask();
}

}  // namespace

namespace Crafty {

API::API(QObject* parent) : QObject(parent) {}

namespace {

// --------------------------------------------------------------------- cape lookup
//
// crafty.gg does not document a cape catalog, so the player profile is scraped for anything
// that looks like a cape texture URL. The walk is deliberately shape-agnostic: an explicit
// "capes" array of {url, name} objects is found by the same rules as every other .png URL
// anywhere in the document, and when the profile carries no cape URLs at all the result is
// simply empty.

struct CapeCandidate {
    QUrl url;
    QString name;
    QString source;
};

constexpr int kMaxCapes = 8;

QString capeSourceForHost(const QUrl& url)
{
    const auto host = url.host().toLower();
    if (host.contains(QStringLiteral("optifine")))
        return QStringLiteral("optifine");
    if (host == QStringLiteral("textures.minecraft.net") || host.endsWith(QStringLiteral(".mojang.com")))
        return QStringLiteral("mojang");
    if (host.endsWith(QStringLiteral("crafty.gg")))
        return QStringLiteral("crafty");
    return QStringLiteral("url");
}

bool looksLikeCapeUrl(const QString& text)
{
    // only direct image URLs are considered; the .png suffix keeps avatars and web pages out
    return (text.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive) ||
            text.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) &&
           text.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive);
}

void walkForCapeCandidates(const QJsonValue& value, const QString& nameHint, QList<CapeCandidate>& found, QSet<QString>& seen)
{
    if (found.size() >= kMaxCapes)
        return;
    if (value.isString()) {
        const auto text = value.toString();
        if (looksLikeCapeUrl(text)) {
            const auto url = QUrl(text);
            if (url.isValid() && !url.host().isEmpty() && !seen.contains(url.toString())) {
                seen.insert(url.toString());
                found.append({ url, nameHint, capeSourceForHost(url) });
            }
        }
        return;
    }
    if (value.isArray()) {
        for (const auto& element : value.toArray())
            walkForCapeCandidates(element, nameHint, found, seen);
        return;
    }
    if (value.isObject()) {
        const auto object = value.toObject();
        // a cape object usually carries its display name next to the texture URL, so the
        // object's own name (or the player behind the profile) labels the capes inside it
        QString name = nameHint;
        for (const auto& key : { QStringLiteral("name"), QStringLiteral("alias"), QStringLiteral("cape_name") }) {
            const auto label = object.value(key).toString();
            if (!label.isEmpty()) {
                name = label;
                break;
            }
        }
        for (const auto& key : object.keys())
            walkForCapeCandidates(object.value(key), name, found, seen);
    }
}

QString contentSha1(const QByteArray& data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex());
}

QString capeCachePath(const QString& sha1)
{
    return FS::PathCombine(APPLICATION->dataRoot(), "cache", "capes", sha1 + ".png");
}

// writes the cape PNG to the cache under its content hash, so the same image is stored (and
// skipped on the next download) no matter which URL it was fetched from
QString cacheCapePng(const QByteArray& png)
{
    const auto path = capeCachePath(contentSha1(png));
    if (QFileInfo::exists(path))
        return path;
    FS::ensureFolderPathExists(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return {};
    if (file.write(png) != png.size()) {
        file.close();
        QFile::remove(path);
        return {};
    }
    return path;
}

CapePtr makeCape(const QString& name, const QString& username, const QString& source, const QUrl& url, const QByteArray& png)
{
    QImage texture;
    if (!texture.loadFromData(png, "PNG") || texture.isNull())
        return {};
    auto cape = QSharedPointer<CapeEntry>::create();
    cape->name = name;
    cape->username = username;
    cape->source = source;
    cape->textureUrl = url;
    cape->texture = texture;
    cape->preview = texture.scaled(128, 60, Qt::KeepAspectRatio, Qt::FastTransformation);
    cape->cachePath = cacheCapePng(png);
    return cape;
}

// crafty.gg's player profile carries every cape inline: the "texture" field of each entry is the
// base64 PNG itself, with no image URL. Mojang capes come under "capes", OptiFine ones under "optifine_capes".
QList<CapePtr> inlineCapes(const QJsonObject& profile, const QString& username)
{
    QList<CapePtr> result;
    for (const auto& key : { QStringLiteral("capes"), QStringLiteral("optifine_capes") }) {
        for (const auto& value : profile.value(key).toArray()) {
            if (result.size() >= kMaxCapes)
                return result;
            const auto object = value.toObject();
            const auto encoded = object.value(QStringLiteral("texture")).toString();
            if (encoded.isEmpty())
                continue;
            const auto png = QByteArray::fromBase64(encoded.toLatin1());
            auto source = object.value(QStringLiteral("type")).toObject().value(QStringLiteral("slug")).toString();
            if (source.isEmpty())
                source = key == QStringLiteral("optifine_capes") ? QStringLiteral("optifine") : QStringLiteral("crafty");
            if (auto cape = makeCape(object.value(QStringLiteral("name")).toString(), username, source, QUrl(), png))
                result << cape;
        }
    }
    return result;
}

}  // namespace

QString API::noCapesMessage()
{
    return QStringLiteral("No capes found for this player on crafty.gg");
}

NetJob::Ptr API::fetchPlayerCapes(const QString& username, CapeListCallback callback)
{
    if (m_capeJob && m_capeJob->isRunning())
        m_capeJob->abort();
    // a new lookup invalidates the capes of the previous one, their downloads are stopped
    for (const auto& job : m_capeTextureJobs)
        if (job && job->isRunning())
            job->abort();
    m_capeJob = nullptr;

    auto job = makeShared<NetJob>(tr("Find player capes"), APPLICATION->network());
    job->setAskRetry(false);
    auto request = PacedDownload::makeByteArray(QUrl(QStringLiteral("%1/players/%2").arg(baseUrl(), encode(username))));
    auto action = request.first;
    auto response = request.second;
    job->addNetAction(action);

    connect(job.get(), &NetJob::succeeded, this, [this, response, username, callback] {
        QJsonParseError parseError{};
        auto doc = QJsonDocument::fromJson(*response, &parseError);
        if (parseError.error != QJsonParseError::NoError) {
            callback({}, parseError.errorString());
            return;
        }
        const auto root = doc.object();
        if (root.contains(QStringLiteral("success")) && !root.value(QStringLiteral("success")).toBool()) {
            callback({}, root.value(QStringLiteral("message")).toString(QStringLiteral("crafty.gg rejected the request")));
            return;
        }

        // the capes are inline in the profile, which is wrapped in {"success": ..., "data": {...}}
        const auto profile = root.contains(QStringLiteral("data")) ? root.value(QStringLiteral("data")).toObject() : root;
        if (auto inlined = inlineCapes(profile, username); !inlined.isEmpty()) {
            callback(inlined, {});
            return;
        }

        QList<CapeCandidate> candidates;
        QSet<QString> seen;
        walkForCapeCandidates(doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(root), username, candidates, seen);
        if (candidates.isEmpty()) {
            callback({}, noCapesMessage());
            return;
        }

        m_capeTextureJobs.removeIf([](const NetJob::Ptr& job) { return job->isFinished(); });
        auto textureJob = makeShared<NetJob>(tr("Download player capes"), APPLICATION->network());
        textureJob->setAskRetry(false);
        auto capes = std::make_shared<QList<CapePtr>>();
        for (const auto& candidate : candidates) {
            auto request = PacedDownload::makeByteArray(candidate.url);
            auto action = request.first;
            auto response = request.second;
            textureJob->addNetAction(action);
            connect(action.get(), &Task::succeeded, this, [candidate, response, username, capes] {
                if (auto cape = makeCape(candidate.name, username, candidate.source, candidate.url, *response))
                    *capes << cape;
            });
        }
        connect(textureJob.get(), &NetJob::succeeded, this, [capes, callback] {
            // every download finished, but some images may still have failed to decode
            callback(*capes, capes->isEmpty() ? QStringLiteral("None of the cape textures could be decoded") : QString());
        });
        connect(textureJob.get(), &NetJob::failed, this, [capes, callback](const QString& reason) {
            // the capes that did arrive are still handed over, the message tells what went wrong
            callback(*capes, reason);
        });
        // an aborted job means the dialog went away, nobody is waiting for that answer anymore
        connect(textureJob.get(), &NetJob::aborted, this, [] {});

        m_capeTextureJobs << textureJob;
        textureJob->start();
    });
    connect(job.get(), &NetJob::failed, this, [callback](const QString& reason) { callback({}, reason); });
    connect(job.get(), &NetJob::aborted, this, [] {});

    m_capeJob = job;
    m_capeJob->start();
    return m_capeJob;
}

NetJob::Ptr API::fetchCapeFromUrl(const QUrl& url, CapeListCallback callback)
{
    m_capeTextureJobs.removeIf([](const NetJob::Ptr& job) { return job->isFinished(); });

    auto job = makeShared<NetJob>(tr("Download cape"), APPLICATION->network());
    job->setAskRetry(false);
    auto request = PacedDownload::makeByteArray(url);
    auto action = request.first;
    auto response = request.second;
    job->addNetAction(action);

    auto capeOut = std::make_shared<CapePtr>();
    connect(action.get(), &Task::succeeded, this, [url, response, capeOut] { *capeOut = makeCape({}, {}, QStringLiteral("url"), url, *response); });
    connect(job.get(), &NetJob::succeeded, this, [capeOut, callback] {
        if (*capeOut)
            callback({ *capeOut }, {});
        else
            callback({}, QStringLiteral("The URL did not contain a valid cape image"));
    });
    connect(job.get(), &NetJob::failed, this, [callback](const QString& reason) { callback({}, reason); });
    connect(job.get(), &NetJob::aborted, this, [] {});

    m_capeTextureJobs << job;
    job->start();
    return job;
}

void API::abortAll()
{
    if (m_capeJob && m_capeJob->isRunning())
        m_capeJob->abort();
    for (const auto& job : m_capeTextureJobs)
        if (job && job->isRunning())
            job->abort();
    m_capeJob = nullptr;
    m_capeTextureJobs.clear();
}

}  // namespace Crafty
