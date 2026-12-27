// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_FNV1A64_HPP
#define ROSETTASTONE_FNV1A64_HPP

#include <cstdint>
#include <string_view>

namespace RosettaStone
{
inline std::uint64_t Fnv1a64(std::string_view bytes)
{
    std::uint64_t hash = 14695981039346656037ULL;

    for (const unsigned char byte : bytes)
    {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }

    return hash;
}
}  // namespace RosettaStone

#endif  // ROSETTASTONE_FNV1A64_HPP
