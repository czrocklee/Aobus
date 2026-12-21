// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "tui/command/CommandCompletionResult.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace ao::tui
{
  class TextFieldModel;
  class CommandCompletionState final
  {
  public:
    std::optional<CommandCompletionResult> const& result() const noexcept { return _response.optResult; }
    std::int32_t selection() const noexcept;
    bool isNavigated() const noexcept { return std::holds_alternative<std::int32_t>(_selection); }
    bool isPending() const noexcept { return _response.status.isPending(); }
    CommandCompletionSource source() const noexcept { return _response.source; }

    bool isDefinitive() const noexcept
    {
      return source() != CommandCompletionSource::Inactive && _response.status.isDefinitive();
    }

    void update(CommandCompletionResponse response);
    bool tryMoveSelection(std::int32_t delta);
    bool tryMoveSelectionByPage(std::int32_t delta);
    bool tryApplyTo(TextFieldModel& draft);
    void clear();

  private:
    struct DeferredSelection final
    {
      std::size_t replaceBegin;
      std::size_t replaceEnd;
      std::string insertText;
    };

    CommandCompletionResponse _response{.source = CommandCompletionSource::Inactive};
    std::variant<std::monostate, std::int32_t, DeferredSelection> _selection;
  };
} // namespace ao::tui
