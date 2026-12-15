// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/QueryExpressionCompleter.h>
#include <ao/rt/completion/QuickFilterMatcher.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ao::rt
{
  class CompletionService;
}

namespace ao::uimodel
{
  enum class TrackFilterMode : std::uint8_t
  {
    None,
    Quick,
    Expression,
  };

  struct ResolvedTrackFilter final
  {
    TrackFilterMode mode = TrackFilterMode::None;
    std::string expression{};
  };

  bool isExplicitTrackFilterExpression(std::string_view text);
  ResolvedTrackFilter resolveTrackFilter(std::string_view rawFilter);

  /// Returns an empty expression for an empty value or a field without a filter variable.
  std::string trackFieldTextEqualityFilter(rt::TrackField field, std::string_view value);

  class TrackFilterCompleter final
  {
  public:
    explicit TrackFilterCompleter(rt::CompletionService& vocabulary);
    ~TrackFilterCompleter() = default;
    TrackFilterCompleter(TrackFilterCompleter const&) = delete;
    TrackFilterCompleter& operator=(TrackFilterCompleter const&) = delete;
    TrackFilterCompleter(TrackFilterCompleter&&) = delete;
    TrackFilterCompleter& operator=(TrackFilterCompleter&&) = delete;

    /// A non-final response, including an empty one, can gain matches on the next readiness notification.
    rt::CompletionResponse query(std::string_view text,
                                 std::size_t cursor,
                                 std::size_t limit = rt::kCompletionResultLimit);

    /// Synchronous path for clients without a readiness subscription.
    std::optional<rt::CompletionResult> complete(std::string_view text,
                                                 std::size_t cursor,
                                                 std::size_t limit = rt::kCompletionResultLimit);

  private:
    rt::CompletionResponse lookup(std::string_view text, std::size_t cursor, std::size_t limit, bool allowPending);

    rt::QuickFilterMatcher _quickMatcher;
    rt::QueryExpressionCompleter _expressionCompleter;
  };
} // namespace ao::uimodel
