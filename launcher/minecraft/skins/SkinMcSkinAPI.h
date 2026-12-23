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

#pragma once

#include <functional>

#include <QImage>
#include <QList>
#include <QSharedPointer>
#include <QString>
#include <QUrl>

#include "net/NetJob.h"
#include "tasks/Task.h"

namespace SkinMc {

// one entry of the skinmc.net catalog (or a Mojang player lookup result)
struct Skin {
    QString hash;       // SkinMC skin uuid, or the Mojang player id (undashed) for lookups
    QString username;   // wearer name shown in the list
    QString createdAt;  // SkinMC "x ago" caption from the catalog card, may be empty
    bool slim = false;
    bool slimKnown = false;  // true when slim came from Mojang metadata, not detection
    int playersCount = 0;
    int upvotes = 0;
    int views = 0;
    QString texturePath;
    QImage preview;
    QImage texture;
    QUrl textureUrl;  // raw skin PNG to download in fetchTextures, empty when a Mojang lookup is needed first
};
using SkinPtr = QSharedPointer<Skin>;

// one page of catalog results
struct SkinPage {
    QList<SkinPtr> skins;
    QString playerName;
    int page = 1;
    bool hasMore = false;
};

// Small async client for the skinmc.net skin catalog, mirroring CrestLauncher's
// search_skins: browse the SkinMC catalog pages, look a player up directly via
// Mojang for a name search, and fall back to a curated famous-players list
// (resolved via Mojang) when the catalog page cannot be parsed.
class API : public QObject {
    Q_OBJECT
   public:
    using PageCallback = std::function<void(const SkinPage&, const QString&)>;
    using EachCallback = std::function<void(const SkinPtr&)>;
    using DoneCallback = std::function<void(const QString&)>;
    // uuid (undashed), canonical name, skin texture URL, slim flag, error
    using LookupCallback = std::function<void(const QString&, const QString&, const QUrl&, bool, const QString&)>;

    explicit API(QObject* parent = nullptr);

    // an empty query browses the catalog, a query is a single Mojang player lookup
    NetJob::Ptr fetchSkins(int page, const QString& query, PageCallback callback);
    // fills texture/preview/texturePath on every entry, cached textures are not downloaded again;
    // entries without a textureUrl are resolved through Mojang first (the fallback list)
    NetJob::Ptr fetchTextures(const QList<SkinPtr>& skins, EachCallback each, DoneCallback done);
    // resolves a player name to uuid + current skin via Mojang, used by name searches
    NetJob::Ptr lookupPlayer(const QString& name, LookupCallback callback);

    // stops any request still in flight, used when the dialog goes away
    void abortAll();

    static QString pageUrl(const QString& hash);
    // writes the texture to the local cache so the skin can be previewed and installed later
    static bool cacheTexture(const SkinPtr& skin);

   private:
    NetJob::Ptr catalogPage(int page, PageCallback callback);
    bool loadCached(const SkinPtr& skin);

    NetJob::Ptr m_pageJob;
    QList<NetJob::Ptr> m_textureJobs;
};

}  // namespace SkinMc
