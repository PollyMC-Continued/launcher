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
 *
 *  Thin Qt wrapper over the Rust NBT core (rust/pollymc-core/src/nbt.rs,
 *  C ABI in rust/pollymc-core/include/pollymc_core.h). This replaces
 *  the libnbtplusplus API for the two places that used it:
 *  minecraft/World.cpp (level.dat) and ServersPage.cpp (servers.dat).
 *  It deliberately re-implements only the small surface those call
 *  sites need, not the whole libnbt++ API.
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <memory>
#include <optional>

#include "pollymc_core.h"

namespace MMCNbt {

class Tree;

/// A non-owning view of one compound node of a [Tree]. Handles stay
/// valid for the tree's lifetime; an invalid/absent key is reported by
/// the optional-returning accessors, like the old at()/has_key() code.
class Compound {
   public:
    /// Child compound (World.cpp: `at("Data")`).
    std::optional<Compound> compound(const QString& key) const;
    /// Typed reads; `string` converts with QString::fromUtf8, which
    /// replaces invalid bytes with U+FFFD (NBT strings are raw bytes
    /// and hostile files may contain invalid ones).
    std::optional<QString> string(const QString& key) const;
    std::optional<int64_t> longValue(const QString& key) const;
    std::optional<int32_t> intValue(const QString& key) const;
    /// Byte tags: reading one through longValue()/intValue() reports
    /// "wrong type" (the getters are exactly one tag type, like the old
    /// read_int/read_long) - acceptTextures is a Byte tag.
    std::optional<int8_t> byteValue(const QString& key) const;
    bool hasKey(const QString& key, int type) const;  // PMC_NBT_* type

    /// Typed writes (replace or insert).
    void putString(const QString& key, const QByteArray& value);
    void putLong(const QString& key, int64_t value);
    void putInt(const QString& key, int32_t value);
    void putByte(const QString& key, int8_t value);
    void remove(const QString& key);

    /// The list child `key` (ServersPage: `at("servers")`).
    class List list(const QString& key) const;  // null handle when absent
    /// Create or replace the list child `key`.
    class List putList(const QString& key);

    bool isValid() const { return m_tree != nullptr; }
    /// The raw handle (ServersPage keeps origin handles around for the
    /// save path) and re-wrapping for a known tree.
    uint32_t handle() const { return m_handle; }
    Compound(pmc_nbt* tree, uint32_t handle) : m_tree(tree), m_handle(handle) {}

   private:
    friend class List;
    friend class Tree;
    pmc_nbt* m_tree = nullptr;
    uint32_t m_handle = 0;
};

/// A non-owning view of one list node.
class List {
   public:
    int size() const;
    /// Compound item at `index` (invalid Compound when out of range or
    /// the item is not a compound - the old `as<tag_compound>()` threw,
    /// ServersPage never hit that on well-formed files).
    Compound at(int index) const;
    /// Append a new empty compound and return it.
    Compound appendCompound();
    /// Append a deep copy of `from` (possibly from another tree) and
    /// return it - used so unknown keys of server entries survive a
    /// read-modify-write.
    Compound appendCompoundCopy(const Compound& from);

    bool isValid() const { return m_tree != nullptr; }

   private:
    friend class Compound;
    List(pmc_nbt* tree, uint32_t handle) : m_tree(tree), m_handle(handle) {}
    pmc_nbt* m_tree = nullptr;
    uint32_t m_handle = 0;
};

/// A parsed (or freshly built) NBT file. The root tag must be a
/// compound; level.dat/servers.dat both use an empty root name, which
/// parse() requires like the old nbt::io::read_compound callers did.
class Tree {
   public:
    /// Parse UNcompressed NBT bytes (level.dat goes through GZip::unzip
    /// first). Returns nullptr on failure with `error` (when non-null)
    /// holding the message the qWarning paths print.
    static std::unique_ptr<Tree> parse(const QByteArray& bytes, QString* error);
    /// An empty tree (root compound, empty name) - the servers.dat save
    /// path starts from one.
    static std::unique_ptr<Tree> makeEmpty();

    QByteArray serialize() const;
    QString lastError() const;
    Compound root() const;

    /// Access for wrappers that need to reach into this tree.
    pmc_nbt* handle() const { return m_tree.get(); }

   private:
    struct Deleter {
        void operator()(pmc_nbt* t) const { pmc_nbt_free(t); }
    };
    std::unique_ptr<pmc_nbt, Deleter> m_tree;
};

}  // namespace MMCNbt
