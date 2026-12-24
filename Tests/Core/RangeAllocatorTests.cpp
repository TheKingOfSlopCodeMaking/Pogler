#include <catch2/catch_test_macros.hpp>

#include "Core/RangeAllocator.h"

using nova::RangeAllocator;

TEST_CASE("RangeAllocator hands out disjoint ranges until full", "[core][allocator]") {
    RangeAllocator a(1024);
    const auto x = a.Allocate(512, 16);
    const auto y = a.Allocate(512, 16);
    REQUIRE(x.has_value());
    REQUIRE(y.has_value());
    CHECK(*x == 0);
    CHECK(*y == 512);
    CHECK(a.BytesAllocated() == 1024);
    CHECK_FALSE(a.Allocate(1, 1).has_value());
    CHECK_FALSE(a.Allocate(0, 1).has_value());
}

TEST_CASE("RangeAllocator respects alignment and keeps the padding free", "[core][allocator]") {
    RangeAllocator a(1024);
    REQUIRE(a.Allocate(10, 1) == 0u);
    const auto aligned = a.Allocate(100, 256);
    REQUIRE(aligned.has_value());
    CHECK(*aligned == 256);
    // The 246-byte gap between 10 and 256 is still usable.
    const auto gap = a.Allocate(200, 2);
    REQUIRE(gap.has_value());
    CHECK(*gap == 10);
}

TEST_CASE("Freed neighbours coalesce into one block", "[core][allocator]") {
    RangeAllocator a(300);
    const auto x = a.Allocate(100, 1);
    const auto y = a.Allocate(100, 1);
    const auto z = a.Allocate(100, 1);
    REQUIRE((x && y && z));

    a.Free(*x, 100);
    a.Free(*z, 100);
    CHECK(a.FreeBlockCount() == 2);
    CHECK(a.LargestFreeBlock() == 100);

    a.Free(*y, 100); // merges with both sides
    CHECK(a.FreeBlockCount() == 1);
    CHECK(a.LargestFreeBlock() == 300);
    CHECK(a.BytesAllocated() == 0);
    CHECK(a.Allocate(300, 1) == 0u);
}

TEST_CASE("Freed space is reused (first fit)", "[core][allocator]") {
    RangeAllocator a(1000);
    const auto first = a.Allocate(400, 16);
    const auto second = a.Allocate(400, 16);
    REQUIRE((first && second));
    a.Free(*first, 400);
    const auto again = a.Allocate(300, 16);
    REQUIRE(again.has_value());
    CHECK(*again == *first);
}

TEST_CASE("Space that was too small is found again once it has grown", "[core][allocator]") {
    RangeAllocator a(1000);
    REQUIRE(a.Allocate(400, 1) == 0u);
    REQUIRE(a.Allocate(400, 1) == 400u);
    CHECK_FALSE(a.Allocate(300, 1).has_value()); // 200 left
    CHECK_FALSE(a.Allocate(201, 1).has_value());
    a.Free(400, 400); // joins them
    CHECK(a.Allocate(600, 1) == 400u);
    CHECK_FALSE(a.Allocate(1, 1).has_value());
    a.Free(0, 400);
    CHECK_FALSE(a.Allocate(401, 1).has_value());
    CHECK(a.Allocate(400, 1) == 0u);
}
