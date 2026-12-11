// SPDX-License-Identifier: GPL-3.0-only
/*
 *  PollyMC-Continued - Minecraft Launcher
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
#include "nbt/Nbt.h"

#include <QDebug>

namespace MMCNbt {

namespace {
QByteArray keyUtf8(const QString& key)
{
    return key.toUtf8();
}
}  // namespace

// ----------------------------------------------------------------- Compound

std::optional<Compound> Compound::compound(const QString& key) const
{
    if (!m_tree) {
        return std::nullopt;
    }
    const auto k = keyUtf8(key);
    const uint32_t child = pmc_nbt_compound_get(m_tree, m_handle, k.constData(), k.size());
    if (child == 0) {
        return std::nullopt;
    }
    return Compound(m_tree, child);
}

std::optional<QString> Compound::string(const QString& key) const
{
    if (!m_tree) {
        return std::nullopt;
    }
    const auto k = keyUtf8(key);
    pmc_buffer* buf = nullptr;
    const int status = pmc_nbt_compound_get_string(m_tree, m_handle, k.constData(), k.size(), &buf);
    if (status != 1 || !buf) {
        return std::nullopt;
    }
    // QString::fromUtf8 replaces invalid sequences with U+FFFD; the
    // raw bytes stay intact in the tree either way
    const QString result = QString::fromUtf8(reinterpret_cast<const char*>(buf->data), int(buf->len));
    pmc_buffer_free(buf);
    return result;
}

std::optional<int64_t> Compound::longValue(const QString& key) const
{
    if (!m_tree) {
        return std::nullopt;
    }
    const auto k = keyUtf8(key);
    int64_t out = 0;
    if (pmc_nbt_compound_get_long(m_tree, m_handle, k.constData(), k.size(), &out) != 1) {
        return std::nullopt;
    }
    return out;
}

std::optional<int32_t> Compound::intValue(const QString& key) const
{
    if (!m_tree) {
        return std::nullopt;
    }
    const auto k = keyUtf8(key);
    int32_t out = 0;
    if (pmc_nbt_compound_get_int(m_tree, m_handle, k.constData(), k.size(), &out) != 1) {
        return std::nullopt;
    }
    return out;
}

std::optional<int8_t> Compound::byteValue(const QString& key) const
{
    if (!m_tree) {
        return std::nullopt;
    }
    const auto k = keyUtf8(key);
    int out = 0;
    if (pmc_nbt_compound_get_byte(m_tree, m_handle, k.constData(), k.size(), &out) != 1) {
        return std::nullopt;
    }
    return int8_t(out);
}

bool Compound::hasKey(const QString& key, int type) const
{
    if (!m_tree) {
        return false;
    }
    const auto k = keyUtf8(key);
    const uint32_t child = pmc_nbt_compound_get(m_tree, m_handle, k.constData(), k.size());
    if (child == 0) {
        return false;
    }
    return pmc_nbt_node_type(m_tree, child) == type;
}

void Compound::putString(const QString& key, const QByteArray& value)
{
    if (!m_tree) {
        return;
    }
    const auto k = keyUtf8(key);
    pmc_nbt_compound_put_string(m_tree, m_handle, k.constData(), k.size(), value.constData(), value.size());
}

void Compound::putLong(const QString& key, int64_t value)
{
    if (!m_tree) {
        return;
    }
    const auto k = keyUtf8(key);
    pmc_nbt_compound_put_long(m_tree, m_handle, k.constData(), k.size(), value);
}

void Compound::putInt(const QString& key, int32_t value)
{
    if (!m_tree) {
        return;
    }
    const auto k = keyUtf8(key);
    pmc_nbt_compound_put_int(m_tree, m_handle, k.constData(), k.size(), value);
}

void Compound::putByte(const QString& key, int8_t value)
{
    if (!m_tree) {
        return;
    }
    const auto k = keyUtf8(key);
    pmc_nbt_compound_put_byte(m_tree, m_handle, k.constData(), k.size(), value);
}

void Compound::remove(const QString& key)
{
    if (!m_tree) {
        return;
    }
    const auto k = keyUtf8(key);
    pmc_nbt_compound_remove(m_tree, m_handle, k.constData(), k.size());
}

List Compound::list(const QString& key) const
{
    if (!m_tree) {
        return List(nullptr, 0);
    }
    const auto k = keyUtf8(key);
    const uint32_t child = pmc_nbt_compound_get(m_tree, m_handle, k.constData(), k.size());
    if (child == 0 || pmc_nbt_node_type(m_tree, child) != PMC_NBT_LIST) {
        return List(nullptr, 0);
    }
    return List(m_tree, child);
}

List Compound::putList(const QString& key)
{
    if (!m_tree) {
        return List(nullptr, 0);
    }
    const auto k = keyUtf8(key);
    const uint32_t child = pmc_nbt_list_new(m_tree, m_handle, k.constData(), k.size());
    if (child == 0) {
        return List(nullptr, 0);
    }
    return List(m_tree, child);
}

// -------------------------------------------------------------------- List

int List::size() const
{
    if (!m_tree) {
        return -1;
    }
    return pmc_nbt_list_len(m_tree, m_handle);
}

Compound List::at(int index) const
{
    if (!m_tree) {
        return Compound(nullptr, 0);
    }
    const uint32_t child = pmc_nbt_list_at(m_tree, m_handle, index);
    if (child == 0 || pmc_nbt_node_type(m_tree, child) != PMC_NBT_COMPOUND) {
        return Compound(nullptr, 0);
    }
    return Compound(m_tree, child);
}

Compound List::appendCompound()
{
    if (!m_tree) {
        return Compound(nullptr, 0);
    }
    // handle 0 IS the root compound: a failed append must surface as an
    // invalid Compound, never as a view of the root (writes would go to
    // the root behind the caller's back)
    const uint32_t child = pmc_nbt_list_append_compound(m_tree, m_handle);
    return child != 0 ? Compound(m_tree, child) : Compound(nullptr, 0);
}

Compound List::appendCompoundCopy(const Compound& from)
{
    if (!m_tree || !from.m_tree || from.m_handle == 0) {
        return Compound(nullptr, 0);
    }
    // same as appendCompound: 0 means failure, and failure must not
    // alias the root
    const uint32_t child = pmc_nbt_list_append_compound_copy(m_tree, m_handle, from.m_tree, from.m_handle);
    return child != 0 ? Compound(m_tree, child) : Compound(nullptr, 0);
}

// -------------------------------------------------------------------- Tree

std::unique_ptr<Tree> Tree::parse(const QByteArray& bytes, QString* error)
{
    pmc_buffer* errBuf = nullptr;
    pmc_nbt* tree = pmc_nbt_parse(bytes.constData(), size_t(bytes.size()), error ? &errBuf : nullptr);
    if (tree == nullptr) {
        if (error) {
            *error = errBuf
                         ? QString::fromUtf8(reinterpret_cast<const char*>(errBuf->data), int(errBuf->len))
                         : QStringLiteral("unable to parse NBT data");
        }
        if (errBuf) {
            pmc_buffer_free(errBuf);
        }
        return nullptr;
    }
    // the old callers required the root name to be empty, like
    // nbt::io::read_compound + `pair.first != ""`
    pmc_buffer* nameBuf = nullptr;
    pmc_nbt_root_name(tree, &nameBuf);
    const bool emptyName = nameBuf && nameBuf->len == 0;
    if (nameBuf) {
        pmc_buffer_free(nameBuf);
    }
    if (!emptyName) {
        if (error) {
            *error = QStringLiteral("root tag has a name");
        }
        pmc_nbt_free(tree);
        return nullptr;
    }
    Tree out;
    out.m_tree.reset(tree);
    return std::make_unique<Tree>(std::move(out));
}

std::unique_ptr<Tree> Tree::makeEmpty()
{
    pmc_nbt* tree = pmc_nbt_new();
    if (tree == nullptr) {
        return nullptr;
    }
    Tree out;
    out.m_tree.reset(tree);
    return std::make_unique<Tree>(std::move(out));
}

QByteArray Tree::serialize() const
{
    if (!m_tree) {
        return {};
    }
    pmc_buffer* buf = nullptr;
    if (pmc_nbt_write(m_tree.get(), &buf) != 0 || !buf) {
        if (buf) {
            pmc_buffer_free(buf);
        }
        return {};
    }
    QByteArray out(reinterpret_cast<const char*>(buf->data), int(buf->len));
    pmc_buffer_free(buf);
    return out;
}

QString Tree::lastError() const
{
    if (!m_tree) {
        return {};
    }
    const char* err = pmc_nbt_last_error(m_tree.get());
    return err ? QString::fromUtf8(err) : QString();
}

Compound Tree::root() const
{
    if (!m_tree) {
        return Compound(nullptr, 0);
    }
    return Compound(m_tree.get(), pmc_nbt_root(m_tree.get()));
}

}  // namespace MMCNbt
