// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "CommandCompletionResult.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/completion/CompletionResult.h>

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string_view>

namespace ao::tui
{
  inline constexpr std::size_t kInputCompletionResultLimit = 8;

  struct CommandCompletionContext final
  {
    std::span<rt::TrackPresentationPreset const> builtinPresentations{};
    std::span<rt::CustomTrackPresentationPreset const> customPresentations{};
    std::span<rt::TrackField const> sortableColumns{};
    std::function<std::optional<rt::CompletionResult>(std::string_view text, std::size_t cursor, std::size_t limit)>
      filterCompleter{};
  };

  std::optional<CommandCompletionResult> completeCommandDraft(i18n::MessageCatalog const& textCatalog,
                                                              std::string_view draft,
                                                              std::size_t cursor,
                                                              CommandCompletionContext const& context,
                                                              std::size_t limit = kInputCompletionResultLimit);
} // namespace ao::tui
