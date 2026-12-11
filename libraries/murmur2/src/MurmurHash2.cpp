//-----------------------------------------------------------------------------
// MurmurHash2 was written by Austin Appleby, and is placed in the public
// domain. The author hereby disclaims copyright to this source code.
//
// This was modified as to possibilitate it's usage incrementally.
// Those modifications are also placed in the public domain, and the author of
// such modifications hereby disclaims copyright to this source code.
//
// The hash algorithm itself now lives in Rust: rust/pollymc-core
// (src/murmur2.rs, C ABI in include/pollymc_core.h). This file is only a thin
// adapter that keeps the public C++ API (Reader + std::function filter) intact
// so callers - launcher/modplatform/helpers/HashUtils.cpp and
// launcher/modplatform/EnsureMetadataTask.cpp - did not have to change.
//-----------------------------------------------------------------------------

#include "MurmurHash2.h"

#include <pollymc_core.h>

namespace Murmur2 {

uint32_t hash(Reader* file_stream, std::size_t buffer_size, std::function<bool(char)> filter_out)
{
    // A null reader was undefined behavior in the old implementation (it was
    // dereferenced unconditionally); the Rust side rejects it with 0 instead.
    if (file_stream == nullptr) {
        return 0;
    }

    // Capture-less adapters for the C callbacks: Rust drives the same
    // two-pass streaming loop the old implementation ran, forwarding every
    // read/eof/reset to the virtual Reader interface and every byte to the
    // std::function filter.
    pmc_murmur2_reader reader = {};
    reader.read = [](void* user, char* buf, int n) -> int { return static_cast<Reader*>(user)->read(buf, n); };
    reader.eof = [](void* user) -> bool { return static_cast<Reader*>(user)->eof(); };
    reader.reset = [](void* user) -> void { static_cast<Reader*>(user)->goToBeginning(); };
    reader.user = file_stream;

    auto filter = +[](void* user, char c) -> bool { return (*static_cast<const std::function<bool(char)>*>(user))(c); };

    return pmc_murmur2_hash(&reader, buffer_size, filter, &filter_out);
}

}  // namespace Murmur2
