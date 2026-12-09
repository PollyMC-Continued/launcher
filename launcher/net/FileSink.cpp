// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (c) 2022 flowln <flowlnlnln@gmail.com>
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

#include "FileSink.h"

#include <QDir>
#include <QUuid>

#include "FileSystem.h"

#include "net/Logging.h"

namespace Net {

namespace {
// On Windows a "Permission denied" while writing a download is very often another program (real-time antivirus,
// Defender ransomware protection, a cloud-sync client) holding or blocking the file, so say so.
QString accessHint(const QString& errorString)
{
    const QString hint =
        QStringLiteral(" Another program (such as antivirus software, ransomware protection or a cloud-sync client) may be blocking or locking this file.");
#if defined(Q_OS_WIN)
    // Windows reports the error in the OS language ("Acceso denegado", "Zugriff verweigert", ...), so matching
    // English words misses most users. Any failure to write or replace a file here that is not a full disk is
    // almost always a lock or block by another program, so always add the hint.
    Q_UNUSED(errorString)
    return hint;
#else
    if (errorString.contains("denied", Qt::CaseInsensitive) || errorString.contains("access", Qt::CaseInsensitive))
        return hint;
    return {};
#endif
}

// Windows/Qt report a full disk in the OS language ("Espacio en disco insuficiente"), so ask the
// drive itself instead of parsing the message. Returns an empty string when there is room.
QString diskFullHint(const QString& path)
{
    constexpr qint64 lowBytes = 50LL * 1024 * 1024;
    const auto info = FS::statFS(path);
    if (info.bytesTotal <= 0 || info.bytesAvailable < 0 || info.bytesAvailable >= lowBytes)
        return {};
    return QStringLiteral("Not enough disk space on %1 (only %2 MiB free). ")
        .arg(QDir::toNativeSeparators(info.rootPath))
        .arg(info.bytesAvailable / (1024 * 1024));
}
}  // namespace

Task::State FileSink::init(QNetworkRequest& request)
{
    auto result = initCache(request);
    if (result != Task::State::Running) {
        return result;
    }

    // create a new save file and open it for writing
    if (!FS::ensureFilePathExists(m_filename)) {
        qCCritical(taskNetLogC) << QString("Could not create download folder for %1").arg(m_filename);
        m_fail_reason = "Could not create the download folder";
        return Task::State::Failed;
    }

    m_wroteAnyData = false;

    // With a user-picked staging folder ("Permission denied" workaround), download there first and
    // move the finished file over at the end: antivirus tools then never see partial writes in the
    // folder they are blocking. Without one, keep writing directly next to the destination.
    QString write_target = m_filename;
    m_staging_path.clear();
#if defined(LAUNCHER_APPLICATION)
    if (APPLICATION_DYN && !APPLICATION->downloadStagingDir().isEmpty()) {
        const QDir staging_dir(APPLICATION->downloadStagingDir());
        if (staging_dir.exists()) {
            m_staging_path = FS::PathCombine(
                staging_dir.absolutePath(), QStringLiteral("download-%1.part").arg(QUuid::createUuid().toString(QUuid::Id128)));
            write_target = m_staging_path;
            qCDebug(taskNetLogC) << "Staging download in" << m_staging_path << "before moving to" << m_filename;
        } else {
            qCWarning(taskNetLogC) << "Configured download staging folder does not exist, downloading directly:" << staging_dir.absolutePath();
        }
    }
#endif

    m_output_file.reset(new PSaveFile(write_target));
    if (!m_output_file->open(QIODevice::WriteOnly)) {
        const auto error = QString("Could not open %1 for writing: %2.%3")
                               .arg(write_target, m_output_file->errorString(), accessHint(m_output_file->errorString()));
        qCCritical(taskNetLogC) << error;
        m_fail_reason = error;
        return Task::State::Failed;
    }

    if (initAllValidators(request))
        return Task::State::Running;
    m_fail_reason = "Could not initialize download validators";
    return Task::State::Failed;
}

Task::State FileSink::write(QByteArray& data)
{
    if (!writeAllValidators(data) || m_output_file->write(data) != data.size()) {
        QString error = QString("Could not write downloaded data to %1: %2").arg(m_filename);
        if (m_output_file->error() == QFileDevice::NoError) {
            error = error.arg("Validators failed");
        } else {
            error = diskFullHint(m_filename) + error.arg(m_output_file->errorString());
        }
        qCCritical(taskNetLogC) << error;
        m_fail_reason = error;
        m_output_file->cancelWriting();
        m_output_file.reset();
        m_wroteAnyData = false;
        return Task::State::Failed;
    }

    m_wroteAnyData = true;
    return Task::State::Running;
}

Task::State FileSink::abort()
{
    if (m_output_file) {
        m_output_file->cancelWriting();
    }
    failAllValidators();
    return Task::State::Failed;
}

Task::State FileSink::finalize(QNetworkReply& reply)
{
    bool gotFile = false;
    QVariant statusCodeV = reply.attribute(QNetworkRequest::HttpStatusCodeAttribute);
    bool validStatus = false;
    int statusCode = statusCodeV.toInt(&validStatus);
    if (validStatus) {
        // this leaves out 304 Not Modified
        gotFile = statusCode == 200 || statusCode == 203;
    }

    // if we wrote any data to the save file, we try to commit the data to the real file.
    // if it actually got a proper file, we write it even if it was empty
    if (gotFile || m_wroteAnyData) {
        // ask validators for data consistency
        // we only do this for actual downloads, not 'your data is still the same' cache hits
        if (!finalizeAllValidators(reply)) {
            m_fail_reason = "Could not finalize download validators";
            return Task::State::Failed;
        }

        // nothing went wrong...
        if (!m_output_file->commit()) {
            const auto error = diskFullHint(m_filename) + QString("Could not save downloaded file %1: %2.%3")
                               .arg(m_output_file->fileName(), m_output_file->errorString(), accessHint(m_output_file->errorString()));
            qCCritical(taskNetLogC) << error;
            m_fail_reason = error;
            m_output_file->cancelWriting();
            return Task::State::Failed;
        }

        // A staged download: the finished file now moves from the staging folder to its real home.
        if (!m_staging_path.isEmpty()) {
            if (!FS::move(m_staging_path, m_filename)) {
                const auto error = QString("Could not move the downloaded file from the staging folder to %1.").arg(m_filename);
                qCCritical(taskNetLogC) << error;
                m_fail_reason = error;
                FS::deletePath(m_staging_path);
                m_staging_path.clear();
                return Task::State::Failed;
            }
            qCDebug(taskNetLogC) << "Moved staged download" << m_staging_path << "to" << m_filename;
            m_staging_path.clear();
        }
    }

    // then get rid of the save file
    m_output_file.reset();

    return finalizeCache(reply);
}

Task::State FileSink::initCache(QNetworkRequest&)
{
    return Task::State::Running;
}

Task::State FileSink::finalizeCache(QNetworkReply&)
{
    return Task::State::Succeeded;
}

bool FileSink::hasLocalData()
{
    QFileInfo info(m_filename);
    return info.exists() && info.size() != 0;
}
}  // namespace Net
