// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "CommandCompletionResult.h"

#include <cstdint>
#include <optional>

namespace ao::tui
{
  class TextFieldModel;
  class CommandCompletionState final
  {
  public:
    std::optional<CommandCompletionResult> const& result() const noexcept { return _optResult; }
    std::int32_t selection() const noexcept { return _selection; }

    void set(std::optional<CommandCompletionResult> optResult);
    bool tryMoveSelection(std::int32_t delta);
    bool tryMoveSelectionByPage(std::int32_t delta);
    bool tryApplyTo(TextFieldModel& draft);
    void clear();

  private:
    std::optional<CommandCompletionResult> _optResult{};
    std::int32_t _selection = 0;
  };
} // namespace ao::tui
