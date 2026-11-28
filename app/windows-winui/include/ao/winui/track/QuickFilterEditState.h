// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ao::winui
{
  /** Distinguishes a delayed render echo from a coalesced native edit with the same spelling. */
  class QuickFilterEditState final
  {
  public:
    /// Records the model text and returns whether the control needs a text write.
    bool tryPrepareTextReplacement(std::wstring_view controlText, std::wstring_view modelText);
    void editorTextChanging(std::wstring_view text, std::uint64_t observedFocusGeneration) noexcept;
    bool tryAcceptUserInput(std::wstring_view text, std::uint64_t observedFocusGeneration) noexcept;
    void discardPendingEdit() noexcept { _optEditGeneration.reset(); }

  private:
    std::wstring _renderedText;
    std::optional<std::uint64_t> _optEditGeneration;
  };
} // namespace ao::winui
