#pragma once

#include <cstddef>
#include <cstdint>

namespace nova {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;
using f32 = float;
using f64 = double;
using usize = std::size_t;

struct Extent2D {
    u32 width = 0;
    u32 height = 0;

    [[nodiscard]] constexpr bool IsEmpty() const { return width == 0 || height == 0; }
    constexpr bool operator==(const Extent2D&) const = default;
};

} // namespace nova
