// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/utility/CacheLineIsolated.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ao::utility::test
{
  TEST_CASE("CacheLineIsolatedAllocator - every array starts on an isolation boundary")
  {
    for (std::size_t const count : {1U, 3U, 200U})
    {
      auto const values = std::vector<std::uint8_t, CacheLineIsolatedAllocator<std::uint8_t>>(count);
      CHECK(reinterpret_cast<std::uintptr_t>(values.data()) % kCacheLineIsolationBytes == 0);
    }
  }

  TEST_CASE("CacheLineIsolatedAllocator - an over-aligned type keeps its own alignment")
  {
    constexpr std::size_t kWideAlignment = 2 * kCacheLineIsolationBytes;

    // As large as its alignment, so no padding follows the bytes.
    struct alignas(kWideAlignment) Wide final
    {
      std::array<std::byte, kWideAlignment> bytes{};
    };

    // An isolation-aligned block lands on a wide boundary only by chance, so
    // several arrays alive at once expose an allocator that ignores alignof(T).
    auto arrays = std::vector<std::vector<Wide, CacheLineIsolatedAllocator<Wide>>>{};

    for (std::size_t count = 1; count <= 16; ++count)
    {
      arrays.emplace_back(count);
    }

    for (auto const& values : arrays)
    {
      CHECK(reinterpret_cast<std::uintptr_t>(values.data()) % kWideAlignment == 0);
    }
  }
} // namespace ao::utility::test
