// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
 *  Copyright (C) 2023 flowln <flowlnlnln@gmail.com>
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
 *  Copyright (C) 2026 Trial97 <alexandru.tripon97@gmail.com>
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

#include "Version.h"

#include <algorithm>
#include <iterator>

#include <QDebug>
#include <QRegularExpressionMatch>
#include <QUrl>
#include <compare>

/// qDebug print support for the Version class
QDebug operator<<(QDebug debug, const Version& v)
{
    const QDebugStateSaver saver(debug);

    debug.nospace() << "Version{ string: " << v.toString() << ", sections: [ ";

    bool first = true;
    const int n = v.m_parsed ? pmc_flexver_sections_count(v.m_parsed) : 0;
    for (int i = 0; i < n; i++) {
        if (!first) {
            debug.nospace() << ", ";
        }
        pmc_buffer* buf = nullptr;
        if (pmc_flexver_section_value_at(v.m_parsed, i, &buf) == 0 && buf) {
            debug.nospace() << QString::fromUtf8(reinterpret_cast<const char*>(buf->data), int(buf->len));
            pmc_buffer_free(buf);
        }
        first = false;
    }

    debug.nospace() << " ]" << " }";

    return debug;
}

Version::Version(QString str) : m_string(std::move(str))
{
    // the parser lives in the Rust core (rust/pollymc-core/src/
    // versions.rs): parse() and both comparators are ported verbatim
    // there and differentially verified against the original code
    // (ffi-tests/flexver_differential.cpp); this class is a thin
    // owner of the handle
    const auto utf8 = m_string.toUtf8();
    m_parsed = pmc_flexver_new(utf8.constData(), size_t(utf8.size()));
}

Version::Version() = default;

Version::Version(const Version& other) : m_string(other.m_string)
{
    const auto utf8 = m_string.toUtf8();
    m_parsed = pmc_flexver_new(utf8.constData(), size_t(utf8.size()));
}

Version& Version::operator=(const Version& other)
{
    if (this != &other) {
        m_string = other.m_string;
        if (m_parsed)
            pmc_flexver_free(m_parsed);
        const auto utf8 = m_string.toUtf8();
        m_parsed = pmc_flexver_new(utf8.constData(), size_t(utf8.size()));
    }
    return *this;
}

Version::~Version()
{
    if (m_parsed)
        pmc_flexver_free(m_parsed);
}

std::strong_ordering Version::operator<=>(const Version& other) const
{
    const int cmp = pmc_flexver_compare(m_parsed, other.m_parsed);
    if (cmp < 0)
        return std::strong_ordering::less;
    if (cmp > 0)
        return std::strong_ordering::greater;
    return std::strong_ordering::equal;
}
