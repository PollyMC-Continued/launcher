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
 *  The libarchive core of this file (zip writer + the old disk writer)
 *  now lives in the Rust core crate (rust/pollymc-core/src/zip.rs, C ABI
 *  in rust/pollymc-core/include/pollymc_core.h). The disk writer itself
 *  is gone: extraction goes through ArchiveReader::File::writeFile()
 *  (see ArchiveReader.h).
 */
#include "ArchiveWriter.h"

#include <QFile>
#include <QFileInfo>

namespace MMCZip {

ArchiveWriter::ArchiveWriter(const QString& archiveName) : m_filename(archiveName) {}

ArchiveWriter::~ArchiveWriter()
{
    close();
}

bool ArchiveWriter::open()
{
    if (m_filename.isEmpty()) {
        qCritical() << "Archive m_filename not set.";
        return false;
    }
    if (m_writer) {
        qCritical() << "Archive is already open:" << m_filename;
        return false;
    }

    // Give the open failure the same quality of message the old
    // libarchive open produced (it included the system error text).
    QFile probe(m_filename);
    if (!probe.open(QIODevice::WriteOnly)) {
        qCritical() << "Failed to open archive file:" << m_filename << "-" << probe.errorString();
        return false;
    }
    probe.close();

    auto filenameUtf8 = m_filename.toUtf8();
    m_writer = pmc_zip_writer_open(filenameUtf8.constData(), filenameUtf8.size());
    if (!m_writer) {
        qCritical() << "Failed to open archive file:" << m_filename;
        return false;
    }

    return true;
}

bool ArchiveWriter::close()
{
    if (!m_writer) {
        return true;
    }
    bool success = true;
    if (pmc_zip_writer_close(m_writer) != 0) {
        qCritical() << "Failed to close archive" << m_filename << "-" << lastError();
        success = false;
    }
    pmc_zip_writer_free(m_writer);
    m_writer = nullptr;
    return success;
}

bool ArchiveWriter::addFile(const QString& fileName, const QString& fileDest)
{
    if (!m_writer) {
        qCritical() << "Archive is not open:" << m_filename;
        return false;
    }

    auto fsPathUtf8 = fileName.toUtf8();
    auto fileDestUtf8 = fileDest.toUtf8();
    if (pmc_zip_writer_add_file(m_writer, fsPathUtf8.constData(), fsPathUtf8.size(), fileDestUtf8.constData(),
                                fileDestUtf8.size()) != 0) {
        const char* reason = pmc_zip_writer_last_error(m_writer);
        qCritical() << "Failed to add" << fileName << "to the archive -" << (reason ? reason : "unknown error");
        return false;
    }
    return true;
}

bool ArchiveWriter::addFile(const QString& fileDest, const QByteArray& data)
{
    if (!m_writer) {
        qCritical() << "Archive is not open:" << m_filename;
        return false;
    }

    auto fileDestUtf8 = fileDest.toUtf8();
    if (pmc_zip_writer_add_bytes(m_writer, fileDestUtf8.constData(), fileDestUtf8.size(),
                                 reinterpret_cast<const uint8_t*>(data.constData()), data.size()) != 0) {
        const char* reason = pmc_zip_writer_last_error(m_writer);
        qCritical() << "Failed to add" << fileDest << "to the archive -" << (reason ? reason : "unknown error");
        return false;
    }
    return true;
}

bool ArchiveWriter::addFile(ArchiveReader::File* f)
{
    if (!m_writer) {
        qCritical() << "Archive is not open:" << m_filename;
        return false;
    }
    if (!f || !f->m_reader) {
        qCritical() << "No entry to add to the archive";
        return false;
    }

    if (!f->copyToWriter(m_writer)) {
        const char* reason = pmc_zip_writer_last_error(m_writer);
        qCritical() << "Failed to copy data of" << f->filename() << "into the archive -"
                    << (reason ? reason : "unknown error");
        return false;
    }
    return true;
}

QString ArchiveWriter::lastError() const
{
    if (!m_writer) {
        return {};
    }
    const char* reason = pmc_zip_writer_last_error(m_writer);
    return QString::fromUtf8(reason ? reason : "");
}

}  // namespace MMCZip
