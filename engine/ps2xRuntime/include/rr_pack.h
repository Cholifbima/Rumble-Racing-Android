#pragma once
// local: transparent reader for data files compressed by tools/rrpack.py.
#include <cstddef>
#include <cstdint>
#include <string>
namespace rr_pack
{
    bool size(const std::string &path, uint64_t &bytes);           // false: not a packed file
    // -1: not packed, -2: damaged, otherwise bytes read.
    int64_t read(const std::string &path, uint64_t offset, uint8_t *destination, size_t bytes);
}
