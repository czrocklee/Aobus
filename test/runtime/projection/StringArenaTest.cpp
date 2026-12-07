// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "runtime/projection/StringArena.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace ao::rt::detail::test
{
  TEST_CASE("StringArena - interns and deduplicates projection text")
  {
    auto arena = StringArena{};

    SECTION("empty input is not stored and yields the empty handle")
    {
      auto const empty = arena.intern("");
      CHECK(empty.empty());
      CHECK(empty.view().empty());
      CHECK(empty == ArenaString{});
      CHECK(arena.empty());
      CHECK(arena.allocatedBytes() == 0);

      auto const alpha = arena.intern("alpha");
      CHECK_FALSE(alpha.empty());
      CHECK(empty.compare(alpha) < 0);
      CHECK(alpha.compare(empty) > 0);
      CHECK_FALSE(alpha == empty);
    }

    SECTION("distinct strings each get stored")
    {
      auto const a = arena.intern("alpha").view();
      auto const b = arena.intern("beta").view();

      CHECK(a == "alpha");
      CHECK(b == "beta");
      CHECK(arena.size() == 2);
      CHECK(arena.allocatedBytes() > 0);
      CHECK(a.data() != b.data());
    }

    SECTION("equal content returns the same handle")
    {
      auto const first = arena.intern("gamma");

      // Use a distinct buffer with equal content to prove deduplication is by value, not pointer.
      auto const other = std::string{"gamma"};
      auto const second = arena.intern(other);

      CHECK(first.view().data() == second.view().data());
      CHECK(first.view() == "gamma");
      CHECK(arena.size() == 1);
    }

    SECTION("interned copy is independent of the source buffer")
    {
      auto source = std::string{"mutable"};
      auto const view = arena.intern(source).view();

      source[0] = 'X';
      source.clear();

      CHECK(view == "mutable");
    }
  }

  TEST_CASE("StringArena - handles from different arenas compare by content")
  {
    auto first = StringArena{};
    auto second = StringArena{};
    auto const alpha = first.intern("alpha");
    auto const otherAlpha = second.intern("alpha");
    auto const beta = second.intern("beta");

    CHECK(alpha.view().data() != otherAlpha.view().data());
    CHECK(alpha == otherAlpha);
    CHECK(alpha.compare(otherAlpha) == 0);
    CHECK(alpha.compare(beta) < 0);
    CHECK(beta.compare(alpha) > 0);
    CHECK_FALSE(alpha == beta);
  }

  TEST_CASE("StringArena - a handle's length comes from the arena, not a terminator")
  {
    auto arena = StringArena{};
    // The arena stores strings back to back with no terminator, so a view
    // that read up to a NUL byte would read past each string.
    auto const prefix = arena.intern("alp");
    auto const full = arena.intern("alpha");
    auto const withNul = arena.intern(std::string_view{"a\0b", 3});

    CHECK(prefix.view() == "alp");
    CHECK(full.view() == "alpha");
    CHECK(withNul.view() == std::string_view{"a\0b", 3});
    CHECK(prefix.compare(full) < 0);
    CHECK(full.compare(prefix) > 0);
    CHECK_FALSE(prefix == full);
    CHECK_FALSE(withNul == arena.intern("a"));
  }

  TEST_CASE("StringArena - handles stay valid across arena and index growth")
  {
    auto arena = StringArena{};

    // Retain early handles, then force both index rehashing and monotonic-resource growth.
    // Neither operation may move the bytes those handles reference.
    auto strings = std::vector<ArenaString>{};
    strings.reserve(1000);

    for (std::int32_t index = 0; index < 1000; ++index)
    {
      strings.push_back(arena.intern(std::format("entry-{:04d}", index)));
    }

    CHECK(arena.size() == 1000);

    for (std::int32_t index = 0; index < 1000; ++index)
    {
      CHECK(strings[static_cast<std::size_t>(index)].view() == std::format("entry-{:04d}", index));
    }
  }

  TEST_CASE("StringArena - clear resets projection storage")
  {
    auto arena = StringArena{};

    arena.intern("one");
    arena.intern("two");
    CHECK(arena.size() == 2);
    CHECK(arena.allocatedBytes() > 0);

    arena.clear();
    CHECK(arena.empty());
    CHECK(arena.allocatedBytes() == 0);

    // Clearing resets ownership without making the arena unusable.
    auto const view = arena.intern("three").view();
    CHECK(view == "three");
    CHECK(arena.size() == 1);
  }
} // namespace ao::rt::detail::test
