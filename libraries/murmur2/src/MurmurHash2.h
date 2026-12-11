//-----------------------------------------------------------------------------
// The original MurmurHash2 was written by Austin Appleby, and is placed in the
// public domain. The author hereby disclaims copyright to this source code.
//
// This was modified as to possibilitate it's usage incrementally.
// Those modifications are also placed in the public domain, and the author of
// such modifications hereby disclaims copyright to this source code.

#pragma once

#include <cstdint>
#include <functional>

// NOTE: the hash algorithm itself is implemented in Rust
// (rust/pollymc-core, C ABI in rust/pollymc-core/include/pollymc_core.h);
// MurmurHash2.cpp is a thin adapter over it. Only the public C++ API below
// (the Reader interface and hash()) is kept for callers such as
// launcher/modplatform/helpers/HashUtils.cpp.

namespace Murmur2 {

#define KiB 1024
#define MiB 1024 * KiB

class Reader {
   public:
    virtual ~Reader() = default;
    virtual int read(char* s, int n) = 0;
    virtual bool eof() = 0;
    virtual void goToBeginning() = 0;
};

uint32_t hash(Reader* file_stream, std::size_t buffer_size = 4 * MiB, std::function<bool(char)> filter_out = [](char) { return false; });
}  // namespace Murmur2
