// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/winui/track/QuickFilterEditState.h>

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace ao::winui
{
  bool QuickFilterEditState::tryPrepareTextReplacement(std::wstring_view const controlText,
                                                       std::wstring_view const modelText)
  {
    auto const replaceText = controlText != modelText;

    if (replaceText || _renderedText != modelText)
    {
      _renderedText = modelText;
      discardPendingEdit();
    }

    return replaceText;
  }

  void QuickFilterEditState::editorTextChanging(std::wstring_view const text,
                                                std::uint64_t const observedFocusGeneration) noexcept
  {
    if (text != _renderedText)
    {
      _optEditGeneration = observedFocusGeneration;
    }
  }

  bool QuickFilterEditState::tryAcceptUserInput(std::wstring_view const text,
                                                std::uint64_t const observedFocusGeneration) noexcept
  {
    auto const optEditGeneration = std::exchange(_optEditGeneration, std::nullopt);
    return text != _renderedText || optEditGeneration == observedFocusGeneration;
  }
} // namespace ao::winui
