#include "Core/RangeAllocator.h"

#include <algorithm>
#include <iterator>

#include "Core/Assert.h"

namespace nova {

RangeAllocator::RangeAllocator(u64 capacity) : m_capacity(capacity), m_largest(capacity) {
    if (capacity > 0) {
        m_free.emplace(0, capacity);
    }
}

std::optional<u64> RangeAllocator::Allocate(u64 size, u64 alignment) {
    NOVA_ASSERT(alignment != 0 && (alignment & (alignment - 1)) == 0);
    if (size == 0 || size > m_largest) {
        return std::nullopt;
    }

    u64 largest = 0;
    for (auto it = m_free.begin(); it != m_free.end(); ++it) {
        const u64 blockStart = it->first;
        const u64 blockEnd = it->first + it->second;
        const u64 start = (blockStart + alignment - 1) & ~(alignment - 1);
        largest = std::max(largest, it->second);
        if (start > blockEnd || blockEnd - start < size) {
            continue;
        }

        const u64 end = start + size;
        m_free.erase(it);
        if (start > blockStart) {
            m_free.emplace(blockStart, start - blockStart); // alignment padding stays free
        }
        if (end < blockEnd) {
            m_free.emplace(end, blockEnd - end);
        }
        m_allocated += size;
        return start;
    }
    m_largest = largest;
    return std::nullopt;
}

void RangeAllocator::Free(u64 offset, u64 size) {
    NOVA_ASSERT(size > 0 && offset + size <= m_capacity);
    NOVA_ASSERT(m_allocated >= size);
    m_allocated -= size;

    auto next = m_free.lower_bound(offset);
    NOVA_ASSERT_MSG(next == m_free.end() || offset + size <= next->first, "freed range overlaps a free block");

    u64 start = offset;
    u64 end = offset + size;
    if (next != m_free.begin()) {
        const auto prev = std::prev(next);
        NOVA_ASSERT_MSG(prev->first + prev->second <= offset, "freed range overlaps a free block");
        if (prev->first + prev->second == offset) {
            start = prev->first;
            m_free.erase(prev);
        }
    }
    if (next != m_free.end() && next->first == end) {
        end = next->first + next->second;
        m_free.erase(next);
    }
    m_free.emplace(start, end - start);
    m_largest = std::max(m_largest, end - start);
}

u64 RangeAllocator::LargestFreeBlock() const {
    u64 largest = 0;
    for (const auto& [offset, size] : m_free) {
        largest = std::max(largest, size);
    }
    return largest;
}

} // namespace nova
