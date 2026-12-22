// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/rt/TrackPresentation.h>

#include <cstddef>
#include <deque>
#include <optional>
#include <string>

namespace ao::rt
{
  struct NavigationPoint final
  {
    ListId listId{};
    std::string filterExpression{};
    TrackPresentationSpec presentation{};

    bool operator==(NavigationPoint const&) const = default;
  };

  class NavigationHistory final
  {
  public:
    static constexpr std::size_t kDefaultMaxSize = 256;

    explicit NavigationHistory(std::size_t maxSize = kDefaultMaxSize);

    bool tryCommit(NavigationPoint point);
    /// Checkpoint a manual sort on a matching list, filter, and base presentation without adding a stop.
    bool tryCheckpointColumnSort(NavigationPoint const& live);
    std::optional<NavigationPoint> back();
    std::optional<NavigationPoint> forward();
    std::optional<NavigationPoint> current() const;

    bool canGoBack() const noexcept;
    bool canGoForward() const noexcept;
    std::size_t size() const noexcept;

  private:
    std::deque<NavigationPoint> _points;
    std::optional<std::size_t> _optCurrentIndex;
    std::size_t _maxSize;
  };
} // namespace ao::rt
