// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/winui/track/QuickFilterEditState.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

namespace ao::winui::test
{
  TEST_CASE("QuickFilterEditState - a status-only render preserves a same-text edit for one user input")
  {
    auto edits = QuickFilterEditState{};
    constexpr std::uint64_t kFocusA = 1;
    REQUIRE(edits.tryPrepareTextReplacement(L"", L"true"));
    edits.editorTextChanging(L"tru", kFocusA);
    edits.editorTextChanging(L"true", kFocusA);

    // A filter error clears before AutoSuggestBox delivers the coalesced UserInput.
    CHECK_FALSE(edits.tryPrepareTextReplacement(L"true", L"true"));
    CHECK(edits.tryAcceptUserInput(L"true", kFocusA));
    CHECK_FALSE(edits.tryAcceptUserInput(L"true", kFocusA));
  }

  TEST_CASE("QuickFilterEditState - returning to a view with the same text rejects its earlier edit")
  {
    auto edits = QuickFilterEditState{};
    constexpr std::uint64_t kFirstFocusA = 1;
    constexpr std::uint64_t kNextFocusA = 3;
    REQUIRE(edits.tryPrepareTextReplacement(L"", L"true"));
    edits.editorTextChanging(L"tru", kFirstFocusA);
    edits.editorTextChanging(L"true", kFirstFocusA);

    // Both focus notifications (B, then A again) render the same stored predicate.
    CHECK_FALSE(edits.tryPrepareTextReplacement(L"true", L"true"));
    CHECK_FALSE(edits.tryPrepareTextReplacement(L"true", L"true"));
    CHECK_FALSE(edits.tryAcceptUserInput(L"true", kNextFocusA));
  }
} // namespace ao::winui::test
