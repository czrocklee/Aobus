// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "TrackFilterPolicy.h"
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <cstddef>
#include <optional>
#include <string_view>
#include <utility>

namespace ao::uimodel
{
  TrackFilterCompleter::TrackFilterCompleter(rt::CompletionService& vocabulary)
    : _quickMatcher{vocabulary}, _expressionCompleter{vocabulary}
  {
  }

  rt::CompletionResponse TrackFilterCompleter::query(std::string_view text, std::size_t cursor, std::size_t limit)
  {
    return lookup(text, cursor, limit, true);
  }

  std::optional<rt::CompletionResult> TrackFilterCompleter::complete(std::string_view text,
                                                                     std::size_t cursor,
                                                                     std::size_t limit)
  {
    return lookup(text, cursor, limit, false).optResult;
  }

  rt::CompletionResponse TrackFilterCompleter::lookup(std::string_view text,
                                                      std::size_t cursor,
                                                      std::size_t limit,
                                                      bool allowPending)
  {
    if (cursor > text.size() || limit == 0)
    {
      return {};
    }

    if (detail::isExplicitTrackFilterExpression(text))
    {
      return {.optResult = _expressionCompleter.complete(text, cursor, limit)};
    }

    auto const optToken = detail::analyzeQuickFilterCompletion(text, cursor);

    if (!optToken)
    {
      return {};
    }

    auto matches = allowPending ? _quickMatcher.query(optToken->prefix, limit)
                                : rt::QuickFilterMatches{.items = _quickMatcher.complete(optToken->prefix, limit)};
    auto response = rt::CompletionResponse{
      .optResult = std::nullopt,
      .isFinal = matches.isFinal,
      .optAliasError = matches.optAliasError,
    };

    if (!matches.items.empty())
    {
      response.optResult = rt::CompletionResult{
        .replaceBegin = optToken->replaceBegin,
        .replaceEnd = optToken->replaceEnd,
        .items = std::move(matches.items),
      };
    }

    return response;
  }
} // namespace ao::uimodel
