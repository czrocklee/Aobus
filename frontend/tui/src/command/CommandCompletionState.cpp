// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/CommandCompletionState.h"

#include "tui/command/CommandCompletionResult.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/common/TextFieldModel.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <variant>

namespace ao::tui
{
  namespace
  {
    std::int32_t wrapSelection(std::int32_t const current, std::int32_t const delta, std::int32_t const itemCount)
    {
      auto next = (static_cast<std::int64_t>(current) + static_cast<std::int64_t>(delta)) % itemCount;

      if (next < 0)
      {
        next += itemCount;
      }

      return static_cast<std::int32_t>(next);
    }
  } // namespace

  void CommandCompletionState::update(CommandCompletionResponse response)
  {
    if (source() != CommandCompletionSource::Quick || response.source != CommandCompletionSource::Quick)
    {
      _selection = std::monostate{};
    }
    else if (auto& optResult = _response.optResult; optResult && isNavigated())
    {
      auto& item = optResult->items[static_cast<std::size_t>(selection())].completion;
      _selection = DeferredSelection{
        .replaceBegin = optResult->replaceBegin,
        .replaceEnd = optResult->replaceEnd,
        .insertText = std::move(item.insertText),
      };
    }

    _response = std::move(response);
    auto& optResult = _response.optResult;

    if (optResult && optResult->items.empty())
    {
      optResult.reset();
    }

    if (auto const* preferred = std::get_if<DeferredSelection>(&_selection); preferred != nullptr)
    {
      bool const spanChanged = optResult && (preferred->replaceBegin != optResult->replaceBegin ||
                                             preferred->replaceEnd != optResult->replaceEnd);

      if (optResult && !spanChanged)
      {
        for (std::size_t index = 0; index < optResult->items.size(); ++index)
        {
          if (optResult->items[index].completion.insertText == preferred->insertText)
          {
            _selection = static_cast<std::int32_t>(index);
            return;
          }
        }
      }

      if (spanChanged || isDefinitive())
      {
        _selection = std::monostate{};
      }
    }
  }

  std::int32_t CommandCompletionState::selection() const noexcept
  {
    // A temporary literal-only page can highlight row zero without making it the user's choice.
    auto const* index = std::get_if<std::int32_t>(&_selection);
    return index != nullptr ? *index : 0;
  }

  bool CommandCompletionState::tryMoveSelection(std::int32_t const delta)
  {
    auto const& optResult = _response.optResult;

    if (!optResult)
    {
      return false;
    }

    auto const count = static_cast<std::int32_t>(optResult->items.size());
    _selection = wrapSelection(selection(), delta, count);
    return true;
  }

  bool CommandCompletionState::tryMoveSelectionByPage(std::int32_t const delta)
  {
    auto const& optResult = _response.optResult;

    if (!optResult)
    {
      return false;
    }

    _selection = moveSelection(selection(), delta, optResult->items.size());
    return true;
  }

  bool CommandCompletionState::tryApplyTo(TextFieldModel& draft)
  {
    auto const& optResult = _response.optResult;

    if (!optResult)
    {
      return false;
    }

    auto const& item = optResult->items[static_cast<std::size_t>(selection())].completion;
    bool const applied = draft.tryReplaceRange(optResult->replaceBegin, optResult->replaceEnd, item.insertText);
    clear();
    return applied;
  }

  void CommandCompletionState::clear()
  {
    _response = {.source = CommandCompletionSource::Inactive};
    _selection = std::monostate{};
  }
} // namespace ao::tui
