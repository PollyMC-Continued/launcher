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
 *
 *  The libarchive core of this file (open/parse/readAll/goToFile and the
 *  disk-writer extraction) now lives in the Rust core crate
 *  (rust/pollymc-core/src/zip.rs for zip, rust/pollymc-core/src/tar.rs
 *  for tar/tar.gz - Java runtime downloads are tarballs on every
 *  non-Windows runtimeOS - C ABI in rust/pollymc-core/include/
 *  pollymc_core.h). This file is the Qt-facing facade with the same
 *  class and method names as before.
 */
#include "ArchiveReader.h"
#include <QFile>
#include <QFileInfo>

namespace MMCZip {

ArchiveReader::~ArchiveReader() = default;

void ArchiveReader::RustReaderDeleter::operator()(struct pmc_zip_reader* reader) const
{
    pmc_zip_reader_free(reader);
}

QStringList ArchiveReader::getFiles()
{
    return m_fileNames;
}

bool ArchiveReader::collectFiles(bool onlyFiles)
{
    m_fileNames.clear();
    m_fileSizes.clear();
    return parse([this, onlyFiles](File* f) {
        if (!onlyFiles || f->isFile()) {
            m_fileNames << f->filename();
            m_fileSizes << (f->m_size > 0 ? f->m_size : 0);
        }
        return f->skip();
    });
}

qint64 ArchiveReader::totalSizeOf(const QString& prefix) const
{
    qint64 total = 0;
    for (int i = 0; i < m_fileNames.size(); ++i) {
        if (m_fileNames.at(i).startsWith(prefix))
            total += m_fileSizes.at(i);
    }
    return total;
}

QString ArchiveReader::File::filename()
{
    return m_name;
}

QByteArray ArchiveReader::File::readAll(int* outStatus)
{
    QByteArray data;
    if (!m_reader || !m_reader->handle()) {
        if (outStatus)
            *outStatus = -1;
        return data;
    }

    pmc_buffer* buffer = nullptr;
    int status = 0;
    pmc_zip_reader_read_current(m_reader->handle(), &buffer, &status);
    if (buffer) {
        // the buffer is owned by us until pmc_buffer_free; copy it into the QByteArray right away
        data = QByteArray(reinterpret_cast<const char*>(buffer->data), static_cast<qsizetype>(buffer->len));
        pmc_buffer_free(buffer);
    }
    if (status != 0) {
        qWarning() << "zip read error:" << (m_reader->error() ? m_reader->error() : "unknown error");
    }
    if (outStatus) {
        *outStatus = status;
    }
    return data;
}

QDateTime ArchiveReader::File::dateTime()
{
    return m_dateTime;
}

std::unique_ptr<ArchiveReader::File> ArchiveReader::goToFile(QString filename)
{
    if (!ensureOpen()) {
        qCritical() << "Failed to open archive file:" << m_archivePath << "-" << m_openError;
        return nullptr;
    }

    auto nameUtf8 = filename.toUtf8();
    if (pmc_zip_reader_seek(m_rustReader.get(), nameUtf8.constData(), nameUtf8.size()) != 1) {
        return nullptr;
    }

    pmc_zip_entry entry;
    if (pmc_zip_reader_current(m_rustReader.get(), &entry) != 1) {
        return nullptr;
    }
    auto f = std::make_unique<File>();
    f->fill(this, entry);
    return f;
}

bool ArchiveReader::File::writeFile(QString targetFileName, std::optional<QDir> root)
{
    m_lastError.clear();
    if (!m_reader || !m_reader->handle()) {
        return false;
    }

    auto destUtf8 = targetFileName.toUtf8();
    QByteArray rootUtf8;
    if (root.has_value()) {
        rootUtf8 = root.value().absolutePath().toUtf8();
    }
    if (pmc_zip_extract_current(m_reader->handle(), destUtf8.constData(), destUtf8.size(),
                                rootUtf8.isEmpty() ? nullptr : rootUtf8.constData(),
                                rootUtf8.isEmpty() ? 0 : rootUtf8.size()) != 0) {
        const char* reason = m_reader->error();
        qCritical() << "Failed to extract file:" << filename() << "-" << (reason ? reason : "unknown error");
        m_lastError = QString::fromUtf8(reason ? reason : "");
        return false;
    }
    return true;
}

bool ArchiveReader::parse(std::function<bool(File*, bool&)> doStuff)
{
    if (!ensureOpen()) {
        qCritical() << "Failed to open archive file:" << m_archivePath << "-" << m_openError;
        return false;
    }

    bool breakControl = false;
    pmc_zip_entry entry;
    int status;
    while ((status = pmc_zip_reader_next(m_rustReader.get(), &entry)) == 1) {
        auto f = std::make_unique<File>();
        f->fill(this, entry);
        if (!doStuff(f.get(), breakControl)) {
            qCritical() << "Failed to parse file:" << f->filename() << "-" << f->error();
            return false;
        }
        if (breakControl) {
            break;
        }
    }
    if (status < 0) {
        // a broken entry ends the iteration without failing the whole
        // parse, exactly like the old readNextHeader() loop did
        qWarning() << "Archive read error:" << error();
    }
    return true;
}

bool ArchiveReader::parse(std::function<bool(File*)> doStuff)
{
    return parse([doStuff](File* f, bool&) { return doStuff(f); });
}

bool ArchiveReader::File::copyToWriter(pmc_zip_writer* writer)
{
    if (!m_reader || !m_reader->handle() || !writer) {
        return false;
    }
    return pmc_zip_writer_add_from_reader(writer, m_reader->handle(), nullptr, 0) == 0;
}

bool ArchiveReader::File::isFile()
{
    return m_isFile;
}

bool ArchiveReader::File::skip()
{
    // Skipping is free now: entries are listed from the central
    // directory, so no data is read for entries the callback does not
    // consume. (The old code called archive_read_data_skip here.)
    return true;
}

const char* ArchiveReader::File::error()
{
    return m_reader ? m_reader->error() : nullptr;
}

QString ArchiveReader::getZipName()
{
    return m_archivePath;
}

bool ArchiveReader::exists(const QString& filePath) const
{
    if (filePath == QLatin1String("/") || filePath.isEmpty())
        return true;
    // Normalize input path (remove trailing slash, if any)
    QString normalizedPath = QDir::cleanPath(filePath);
    if (normalizedPath.startsWith('/'))
        normalizedPath.remove(0, 1);
    if (normalizedPath == QLatin1String("."))
        return true;
    if (normalizedPath == QLatin1String(".."))
        return false;  // root only

    // Check for exact file match
    if (m_fileNames.contains(normalizedPath, Qt::CaseInsensitive))
        return true;

    // Check for directory existence by seeing if any file starts with that path
    QString dirPath = normalizedPath + QLatin1Char('/');
    for (const QString& f : m_fileNames) {
        if (f.startsWith(dirPath, Qt::CaseInsensitive))
            return true;
    }

    return false;
}

ArchiveReader::File::File() {}

void ArchiveReader::File::fill(ArchiveReader* reader, const pmc_zip_entry& entry)
{
    m_reader = reader;
    // name/link_target are borrowed from the reader and only valid until
    // its next call - turn them into QStrings right away
    m_name = QString::fromUtf8(entry.name);
    m_linkTarget = entry.link_target ? QString::fromUtf8(entry.link_target) : QString();
    m_size = static_cast<qint64>(entry.size);
    m_isFile = entry.is_file;
    m_dateTime = QDateTime::fromSecsSinceEpoch(entry.mtime_sec);
}

bool ArchiveReader::ensureOpen()
{
    if (m_rustReader) {
        return true;
    }
    // Give the open failure the same quality of message the old
    // libarchive open produced (it included the system error text).
    QFile probe(m_archivePath);
    if (!probe.open(QIODevice::ReadOnly)) {
        m_openError = probe.errorString();
        return false;
    }
    probe.close();

    auto pathUtf8 = m_archivePath.toUtf8();
    m_rustReader.reset(pmc_zip_reader_open(pathUtf8.constData(), pathUtf8.size()));
    if (!m_rustReader) {
        m_openError = QStringLiteral("invalid or unsupported archive file");
        return false;
    }
    return true;
}

const char* ArchiveReader::error()
{
    if (!m_rustReader) {
        return nullptr;
    }
    const char* error = pmc_zip_reader_last_error(m_rustReader.get());
    return (error && *error) ? error : nullptr;
}

}  // namespace MMCZip
