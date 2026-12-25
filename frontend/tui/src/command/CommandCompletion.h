// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "tui/command/CommandCompletionResult.h"
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <cstddef>
#include <functional>
#include <span>
#include <string_view>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  inline constexpr std::size_t kInputCompletionResultLimit = 8;

  using FilterQuery = std::function<rt::CompletionResponse(std::string_view text,
                                                           std::size_t cursor,
                                                           std::size_t limit,
                                                           uimodel::TrackFilterSyntax syntax)>;

  struct CommandCompletionContext final
  {
    std::span<rt::CustomTrackPresentationPreset const> customPresentations{};
    std::span<rt::TrackField const> sortableColumns{};
    FilterQuery filterCompleter{};
    bool deferQuick = false;
  };

  CommandCompletionResponse queryFilterDraft(std::string_view text,
                                             std::size_t cursor,
                                             FilterQuery const& filterCompleter,
                                             std::size_t limit = kInputCompletionResultLimit,
                                             bool deferQuick = false,
                                             uimodel::TrackFilterSyntax syntax = uimodel::TrackFilterSyntax::Auto);
  CommandCompletionResponse completeCommandDraft(i18n::MessageCatalog const& textCatalog,
                                                 std::string_view draft,
                                                 std::size_t cursor,
                                                 CommandCompletionContext const& context,
                                                 std::size_t limit = kInputCompletionResultLimit);
} // namespace ao::tui
