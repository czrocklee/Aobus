// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/projection/TrackDetailProjection.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <variant>

namespace ao::async
{
  class Executor;
}

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class ViewService;
  class LibraryChanges;
  class ConfigStore;

  enum class NavigationPresentationMode : std::uint8_t
  {
    Override,
    NewViewDefault,
  };

  struct NavigationPresentation final
  {
    NavigationPresentationMode mode = NavigationPresentationMode::Override;
    TrackPresentationSpec spec{};
  };

  struct FilteredListTarget
  {
    ListId listId;
    std::string filterExpression;
  };

  using NavigationTarget = std::variant<ListId, FilteredListTarget, GlobalViewKind>;

  struct NavigationRequest final
  {
    NavigationTarget target = ListId{kInvalidListId};
    bool recordHistory = true;
    std::optional<NavigationPresentation> optPresentation = std::nullopt;
  };

  struct PresentationChangeOptions final
  {
    bool recordHistory = true;
  };

  class WorkspaceService final
  {
  public:
    WorkspaceService(async::Executor& executor,
                     ViewService& views,
                     library::MusicLibrary const& library,
                     LibraryChanges const& changes);
    ~WorkspaceService();

    WorkspaceService(WorkspaceService const&) = delete;
    WorkspaceService& operator=(WorkspaceService const&) = delete;
    WorkspaceService(WorkspaceService&&) = delete;
    WorkspaceService& operator=(WorkspaceService&&) = delete;

    WorkspaceSnapshot snapshot() const;
    std::uint64_t focusGeneration() const;

    Result<> focusView(ViewId viewId);
    Result<ViewId> navigate(NavigationRequest const& request);
    /// Prepare rows against the exact unfiltered view before recording navigation. Only new views
    /// use @p newViewPresentation. The synchronous callback must not mutate views or the workspace.
    /// Rejecting a candidate preserves focus and history and discards any provisional view.
    Result<ViewId> navigateToList(ListId listId,
                                  TrackPresentationSpec const& newViewPresentation,
                                  std::function<Result<>(ViewId)> const& prepare);
    /// Navigate to this exact open view, recording the live departure and destination together.
    Result<ViewId> navigateToOpenView(ViewId viewId);
    /// Focus the track's source list (or All Tracks if it is no longer a member), without editing a view's filter.
    /// Only a new view asks for a presentation. The caller owns row selection and scrolling.
    Result<ViewId> navigateToTrackSource(TrackId trackId,
                                         ListId sourceListId,
                                         std::function<TrackPresentationSpec(ListId)> const& newViewPresentation = {});
    Result<> closeView(ViewId viewId);

    Result<> setActivePresentation(TrackPresentationSpec const& presentation, PresentationChangeOptions options = {});
    Result<TrackPresentationSpec> setActivePresentation(TrackPresetId const& presetId,
                                                        PresentationChangeOptions options = {});

    Result<> goBack();
    Result<> goForward();
    bool canGoBack() const;
    bool canGoForward() const;

    std::unique_ptr<TrackDetailProjection> detailProjection(DetailTarget const& target);

    async::Subscription onChanged(compat::MoveOnlyFunction<void(WorkspaceChanged const&)> handler);

    std::span<CustomTrackPresentationPreset const> customPresets() const;
    Result<> addCustomPreset(CustomTrackPresentationPreset const& preset);
    Result<> removeCustomPreset(CustomPresetId presetId);

    void saveSession(ConfigStore& store) const;
    Result<> restoreSession(ConfigStore& store);

  private:
    struct Impl;
    std::unique_ptr<Impl> _implPtr;
  };
} // namespace ao::rt
