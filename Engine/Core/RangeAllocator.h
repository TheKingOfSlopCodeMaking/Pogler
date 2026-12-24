#pragma once

#include <map>
#include <optional>

#include "Core/Types.h"

namespace nova {

// Manages offsets inside a fixed-size range (e.g. a large GPU buffer) with a sorted free list.
// First-fit allocation, immediate coalescing on free. Not thread-safe.
//
// The caller frees with the same (offset, size) it allocated; alignment padding in front of an
// allocation stays in the free list, so nothing is lost.
class RangeAllocator {
public:
    explicit RangeAllocator(u64 capacity);

    // alignment must be a non-zero power of two.
    [[nodiscard]] std::optional<u64> Allocate(u64 size, u64 alignment);
    void Free(u64 offset, u64 size);

    [[nodiscard]] u64 Capacity() const { return m_capacity; }
    [[nodiscard]] u64 BytesAllocated() const { return m_allocated; }
    [[nodiscard]] u64 LargestFreeBlock() const;
    [[nodiscard]] size_t FreeBlockCount() const { return m_free.size(); }

private:
    u64 m_capacity;
    u64 m_allocated = 0;
    std::map<u64, u64> m_free; // offset -> size, non-overlapping, never adjacent
    u64 m_largest;             // no free block is larger; saves going through them all in vain
};

} // namespace nova
