// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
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

#include "GZip.h"

#include <QDebug>
#include <QFile>

#include <pollymc_core.h>

/*
 * The zlib core (one-member gzip inflate/deflate and the streamed file
 * reader of the old inf()) now lives in the Rust core crate
 * (rust/pollymc-core/src/gzip.rs, C ABI in rust/pollymc-core/include/
 * pollymc_core.h). The numeric error codes it returns are the public
 * zlib constants the zerr() switch below always translated, so the
 * user-facing strings are unchanged.
 */

bool GZip::unzip(const QByteArray& compressedBytes, QByteArray& uncompressedBytes)
{
    if (compressedBytes.size() == 0) {
        uncompressedBytes = compressedBytes;
        return true;
    }

    pmc_buffer* out = pmc_gzip_inflate(reinterpret_cast<const uint8_t*>(compressedBytes.constData()),
                                       static_cast<size_t>(compressedBytes.size()));
    if (!out) {
        return false;
    }
    uncompressedBytes = QByteArray(reinterpret_cast<const char*>(out->data), static_cast<qsizetype>(out->len));
    pmc_buffer_free(out);
    return true;
}

bool GZip::zip(const QByteArray& uncompressedBytes, QByteArray& compressedBytes)
{
    if (uncompressedBytes.size() == 0) {
        compressedBytes = uncompressedBytes;
        return true;
    }

    pmc_buffer* out = pmc_gzip_deflate(reinterpret_cast<const uint8_t*>(uncompressedBytes.constData()),
                                       static_cast<size_t>(uncompressedBytes.size()));
    if (!out) {
        return false;
    }
    compressedBytes = QByteArray(reinterpret_cast<const char*>(out->data), static_cast<qsizetype>(out->len));
    pmc_buffer_free(out);
    return true;
}

namespace {
bool handleGzBlock(void* user, const uint8_t* data, size_t len)
{
    auto block = static_cast<std::function<bool(const QByteArray&)>*>(user);
    return (*block)(QByteArray(reinterpret_cast<const char*>(data), static_cast<qsizetype>(len)));
}
}  // namespace

QString zerr(int ret)
{
    switch (ret) {
        case PMC_GZIP_ERRNO:
            return QObject::tr("error handling file");
        case PMC_GZIP_DATA_ERROR:
            return QObject::tr("invalid or incomplete deflate data");
        case PMC_GZIP_MEM_ERROR:
            return QObject::tr("out of memory");
    }
    return {};
}

QString GZip::readGzFileByBlocks(QFile* source, std::function<bool(const QByteArray&)> handleBlock)
{
    if (!source || source->fileName().isEmpty()) {
        return zerr(PMC_GZIP_ERRNO);
    }

    auto pathUtf8 = source->fileName().toUtf8();
    int ret = pmc_gzip_inflate_file_by_blocks(pathUtf8.constData(), pathUtf8.size(), &handleBlock, &handleGzBlock);
    return zerr(ret);
}
