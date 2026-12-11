// SPDX-License-Identifier: GPL-3.0-only AND LicenseRef-PublicDomain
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
 *  Additional note: Portions of this file are released into the public domain
 *  under LicenseRef-PublicDomain.
 */
#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QStringList>
#include <functional>
#include <memory>
#include <optional>

#include <pollymc_core.h>

namespace MMCZip {
class ArchiveReader {
   public:
    ArchiveReader(QString fileName) : m_archivePath(fileName) {}
    virtual ~ArchiveReader();

    QStringList getFiles();
    QString getZipName();
    bool collectFiles(bool onlyFiles = true);
    bool exists(const QString& filePath) const;
    /// Total uncompressed size of the collected files whose names start with \a prefix.
    /// Only meaningful after a successful collectFiles().
    qint64 totalSizeOf(const QString& prefix = QString()) const;

    class File {
       public:
        File();
        virtual ~File() = default;

        QString filename();
        bool isFile();
        QDateTime dateTime();
        const char* error();
        /// The reason the last writeFile() failed, with the system error included
        /// (e.g. "Write failed: No space left on device"). Empty when it did not fail.
        QString lastError() const { return m_lastError; }

        QByteArray readAll(int* outStatus = nullptr);
        bool skip();
        /// Extract this entry to \a targetFileName (the absolute destination path)
        /// with the security policy of the old libarchive disk writer: targets with
        /// ".." components, targets outside \a root (when given) and symlink targets
        /// escaping the root are rejected, nothing is written through symlinked
        /// directories, and mtime and permissions are restored.
        /// Replaces the writeFile(archive*, ...) overloads that leaked the raw
        /// libarchive writer handle (Phase 2).
        bool writeFile(QString targetFileName, std::optional<QDir> root = std::nullopt);

       private:
        friend ArchiveReader;
        friend class ArchiveWriter;
        void fill(ArchiveReader* reader, const pmc_zip_entry& entry);
        /// Copy this entry into a Rust zip writer (the mergeZipFiles/
        /// createModdedJar path). Private: only ArchiveWriter calls it.
        bool copyToWriter(pmc_zip_writer* writer);

       private:
        ArchiveReader* m_reader = nullptr;
        QString m_name;
        QString m_linkTarget;
        QDateTime m_dateTime;
        qint64 m_size = 0;
        bool m_isFile = true;
        QString m_lastError;
    };

    std::unique_ptr<File> goToFile(QString filename);
    bool parse(std::function<bool(File*)>);
    bool parse(std::function<bool(File*, bool&)>);

   private:
    bool ensureOpen();
    struct pmc_zip_reader* handle() const { return m_rustReader.get(); }
    const char* error();

   private:
    QString m_archivePath;

    struct RustReaderDeleter {
        void operator()(struct pmc_zip_reader* reader) const;
    };
    std::unique_ptr<struct pmc_zip_reader, RustReaderDeleter> m_rustReader;
    QString m_openError;

    QStringList m_fileNames = {};
    QList<qint64> m_fileSizes = {};
};
}  // namespace MMCZip