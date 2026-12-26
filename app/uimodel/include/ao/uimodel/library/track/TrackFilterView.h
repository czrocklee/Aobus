// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/async/Subscription.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/ViewIds.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace ao::rt
{
  class ViewService;
  class WorkspaceService;
  struct WorkspaceSnapshot;
}

namespace ao::uimodel
{
  struct TrackFilterViewState final
  {
    std::string entryText;
    std::string resolvedExpression;
    std::string tooltip;
    bool enabled = false;
    bool hasError = false;
    bool canCreateSmartList = false;
  };

  class TrackFilterViewModel final
  {
  public:
    TrackFilterViewModel(rt::ViewService& viewService,
                         rt::WorkspaceService& workspaceService,
                         i18n::MessageCatalog textCatalog,
                         std::function<void(TrackFilterViewState const&)> onRender);

    TrackFilterViewModel(TrackFilterViewModel const&) = delete;
    TrackFilterViewModel& operator=(TrackFilterViewModel const&) = delete;
    TrackFilterViewModel(TrackFilterViewModel&&) = delete;
    TrackFilterViewModel& operator=(TrackFilterViewModel&&) = delete;

    ~TrackFilterViewModel() = default;

    /// Identifies the focus to which the displayed text belongs, even when a focus notice is pending.
    std::uint64_t observedFocusGeneration() const noexcept { return _focusGeneration; }

    /// Retain an unsubmitted edit without replacing the installed filter.
    void editFilter(std::string const& rawText);
    /// Submit the pending draft only if its view has held focus continuously.
    void commitDraft();
    /// Submit immediately unless the displayed focus has been superseded.
    void updateFilter(std::string const& rawText);

  private:
    void submitResolvedFilter();
    void handleFocusedViewChanged(rt::WorkspaceSnapshot const& snapshot);
    void syncCommittedFilter();
    void refresh();

    rt::ViewService& _viewService;
    rt::WorkspaceService& _workspaceService;
    i18n::MessageCatalog _textCatalog;
    std::function<void(TrackFilterViewState const&)> _onRender;

    rt::ViewId _viewId{rt::kInvalidViewId};
    std::uint64_t _focusGeneration = 0;
    std::string _entryText;
    std::string _resolvedExpression;
    std::optional<Error> _optFilterError;
    bool _draftPending = false;

    async::Subscription _projectionSub;
    async::Subscription _filterErrorSub;
    async::Subscription _focusSub;
  };
} // namespace ao::uimodel
