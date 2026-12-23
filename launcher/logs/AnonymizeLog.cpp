// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (c) 2025 Trial97 <alexandru.tripon97@gmail.com>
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
 *
 * This file incorporates work covered by the following copyright and
 * permission notice:
 *
 *      Copyright 2026 PollyMC-Continued Contributors
 *
 *      Licensed under the Apache License, Version 2.0 (the "License");

 *      you may not use this file except in compliance with the License.
 *      You may obtain a copy of the License at
 *
 *          http://www.apache.org/licenses/LICENSE-2.0
 *
 *      Unless required by applicable law or agreed to in writing, software
 *      distributed under the License is distributed on an "AS IS" BASIS,
 *      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *      See the License for the specific language governing permissions and
 *      limitations under the License.
 */
#include "AnonymizeLog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QThread>
#include <QVector>

struct RegReplace {
    RegReplace(QRegularExpression r, QString w) : reg(r), with(w) { reg.optimize(); }
    QRegularExpression reg;
    QString with;
};

static const QVector<RegReplace> anonymizeRules = {
    RegReplace(QRegularExpression("([A-Za-z]):\\\\Users\\\\([^\\\\]+)\\\\", QRegularExpression::CaseInsensitiveOption),
               "\\1:\\Users\\********\\"),  // windows, any drive
    RegReplace(QRegularExpression("([A-Za-z]):\\\\\\\\Users\\\\\\\\([^\\\\]+)\\\\\\\\", QRegularExpression::CaseInsensitiveOption),
               "\\1:\\\\Users\\\\********\\\\"),  // windows, backslashes escaped as in JSON
    RegReplace(QRegularExpression("([A-Za-z]):\\/Users\\/([^\\/]+)\\/", QRegularExpression::CaseInsensitiveOption),
               "\\1:/Users/********/"),  // windows with forward slashes
    RegReplace(QRegularExpression("(?<!\\\\w)\\/home\\/[^\\/]+\\/", QRegularExpression::CaseInsensitiveOption),
               "/home/********/"),  // linux
    RegReplace(QRegularExpression("(?<!\\\\w)\\/Users\\/[^\\/]+\\/", QRegularExpression::CaseInsensitiveOption),
               "/Users/********/"),  // macos
    RegReplace(QRegularExpression("\\(Session ID is [^\\)]+\\)", QRegularExpression::CaseInsensitiveOption),
               "(Session ID is <SESSION_TOKEN>)"),  // SESSION_TOKEN
    RegReplace(QRegularExpression("new refresh token: \"[^\"]+\"", QRegularExpression::CaseInsensitiveOption),
               "new refresh token: \"<TOKEN>\""),  // refresh token
    RegReplace(QRegularExpression("\"device_code\" :  \"[^\"]+\"", QRegularExpression::CaseInsensitiveOption),
               "\"device_code\" :  \"<DEVICE_CODE>\""),  // device code
};

// The user name of the person running the launcher, wherever it shows up on its own: "user.name = ...", a
// "Welcome, ..." line or a path the rules above do not know. Names shorter than three characters are left alone,
// they would shred ordinary words.
static const QVector<RegReplace>& systemUserRules()
{
    static const QVector<RegReplace> rules = []() {
        QSet<QString> names;
        const auto env = QProcessEnvironment::systemEnvironment();
        for (const char* key : { "USERNAME", "USER", "LOGNAME" }) {
            names.insert(env.value(QString::fromLatin1(key)).trimmed());
        }
        names.insert(QDir::home().dirName().trimmed());

        QVector<RegReplace> result;
        for (const auto& name : names) {
            if (name.size() < 3)
                continue;
            result.append(RegReplace(QRegularExpression("(?<![\\p{L}\\p{N}_])" + QRegularExpression::escape(name) + "(?![\\p{L}\\p{N}_])",
                                                        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption),
                                     "********"));
        }
        return result;
    }();
    return rules;
}

void anonymizeLog(QString& log)
{
    for (const auto& rule : anonymizeRules) {
        log.replace(rule.reg, rule.with);
    }
    for (const auto& rule : systemUserRules()) {
        log.replace(rule.reg, rule.with);
    }
}

bool anonymizeLogFile(const QString& path)
{
    // the game may still hold the file for a moment after it exits (Windows), so retry a few times
    for (int attempt = 0; attempt < 5; attempt++) {
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly)) {
            QThread::msleep(500);
            continue;
        }
        QSaveFile out(path);
        if (!out.open(QIODevice::WriteOnly)) {
            QThread::msleep(500);
            continue;
        }

        bool changed = false;
        while (!in.atEnd()) {
            const QByteArray raw = in.readLine();
            QString line = QString::fromUtf8(raw);
            anonymizeLog(line);
            const QByteArray cleaned = line.toUtf8();
            if (cleaned != raw)
                changed = true;
            out.write(cleaned);
        }
        in.close();

        if (!changed) {
            out.cancelWriting();
            return false;
        }
        return out.commit();
    }
    return false;
}

void anonymizeInstanceLogs(const QString& gameRoot, const QDateTime& since)
{
    const QDir root(gameRoot);
    const QList<QPair<QString, QStringList>> places = {
        { root.filePath("logs"), { "*.log" } },
        { root.filePath("crash-reports"), { "*.txt", "*.log" } },
        { root.absolutePath(), { "hs_err_pid*.log" } },
    };
    for (const auto& place : places) {
        const auto files = QDir(place.first).entryInfoList(place.second, QDir::Files | QDir::Readable);
        for (const auto& info : files) {
            if (info.lastModified() >= since)
                anonymizeLogFile(info.absoluteFilePath());
        }
    }
}
