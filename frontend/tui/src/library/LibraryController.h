// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "tui/library/LibraryTrackRows.h"
#include "tui/list/ListChooserRows.h"
#include "tui/list/ListNavigationModel.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/track/TrackPresentationNavigation.h"
#include "tui/track/TrackSection.h"
#include "tui/track/TrackSelection.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/detail/TrackCredits.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/uimodel/library/track/TrackNavigation.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ao::rt
{
  class Library;
  class TrackListProjection;
  class TrackSourceCache;
  class ViewService;
  class WorkspaceService;
  struct NavigationRequest;
  struct NowPlayingInfo;
} // namespace ao::rt

namespace ao::uimodel
{
  class ListPresentations;
  class TrackColumnLayouts;
} // namespace ao::uimodel

namespace ao::tui
{
  struct PresentationSelectionError final
  {
    std::string message{};
    rt::NotificationSeverity severity = rt::NotificationSeverity::Info;
  };

  using PresentationSelectionResult = std::expected<std::string, PresentationSelectionError>;

  class LibraryController final
  {
  public:
    LibraryController(rt::Library const& library,
                      rt::ViewService& views,
                      rt::WorkspaceService& workspace,
                      i18n::MessageCatalog textCatalog,
                      uimodel::ListPresentations& listPresentations,
                      uimodel::TrackColumnLayouts const& trackColumnLayouts);

    std::vector<TrackPresentationNavEntry> const& presentationEntries() const noexcept { return _presentationEntries; }
    /// The active view's rows in display order; row data loads on demand.
    LibraryTrackRows const& tracks() const noexcept { return _trackRows; }
    std::vector<TrackSection> const& sections() const noexcept { return _sections; }
    std::uint64_t trackRowsRevision() const noexcept { return _trackRowsRevision; }
    ListId currentListId() const noexcept { return _currentListId; }
    rt::ViewId activeViewId() const noexcept { return _activeViewId; }
    std::uint64_t focusGeneration() const;
    std::int32_t selectedPresentation() const noexcept { return _selectedPresentation; }
    std::int32_t selectedTrack() const noexcept { return _selectedTrack; }
    std::unordered_set<TrackId> const& markedIds() const noexcept { return _markedIds; }
    bool isVisualSelectionActive() const noexcept { return _optVisualAnchor.has_value(); }
    // Marked ids in the current display order, or the focused track when none
    // are marked.
    std::vector<TrackId> selectedTrackIds() const;
    TrackSelection trackSelection() const;
    std::string const& filterDraft() const noexcept { return _filterDraft.text; }
    std::string const& filterError() const noexcept { return _filterError; }
    std::string_view filterErrorFor(std::string_view text, uimodel::TrackFilterSyntax syntax) const;
    std::weak_ptr<rt::TrackListProjection const> filterProjectionPtr() const noexcept { return _loadedProjectionPtr; }
    bool isFilterTargetCurrent(std::weak_ptr<rt::TrackListProjection const> const& targetPtr) const;
    Result<std::string_view> filterForNewList() const;
    i18n::MessageCatalog const& textCatalog() const noexcept { return _textCatalog; }

    std::string emptyStateText() const;
    std::string currentListTitle() const;
    // Borrowed from the active view (or the process-stable default); consume
    // before the active view can be replaced or destroyed.
    rt::TrackPresentationSpec const& activePresentation() const;
    /// The focused row, or nullptr when no track is focused or the library no
    /// longer holds it. Valid until the controller next changes or another row
    /// read has to make room in the row cache.
    rt::TrackRow const* selectedTrackRow() const;
    /// Whether a track is focused, without reading its row data. Agrees with
    /// signalTrackCursorAvailable().
    bool hasFocusedTrack() const noexcept { return focusedTrackId() != kInvalidTrackId; }
    TrackId focusedTrackId() const noexcept;
    async::Signal<bool>& signalTrackCursorAvailable() noexcept { return _trackCursorAvailableSignal; }

    /// Borrowed owning credit sections for the focused track. Valid only for synchronous use
    /// in the current turn; the next focus change, reload, reset, deletion,
    /// committed library change, or cache miss invalidates the reference.
    /// Absent when no loaded track is focused; an engaged empty list is a
    /// stored value, not a missing track.
    uimodel::TrackCreditSections const& focusedCredits() const;

    void setTextCatalog(i18n::MessageCatalog textCatalog);
    Result<ShellInputDraft> beginFilterEdit();
    void setFilterDraft(ShellInputDraft draft);
    void moveTrackSelection(std::int32_t delta);
    void movePresentationSelection(std::int32_t delta);
    bool trySetSelectedPresentation(std::int32_t index);
    void setSelectedTrackIndex(std::int32_t index);
    void toggleFocusedMark();
    void toggleVisualSelection();
    void cancelVisualSelection();
    /// Stops extending a visual range, keeping every row it already marked.
    void commitVisualSelection();
    void markAllTracks();
    void clearMarks();

    std::string jumpToAdjacentSection(std::int32_t delta);
    std::string selectSection(std::int32_t sectionIndex);
    bool isTrackInLibrary(TrackId trackId) const;
    Result<std::string> revealTrack(TrackId trackId,
                                    rt::ViewId preferredViewId = rt::kInvalidViewId,
                                    ListId preferredListId = kInvalidListId);
    Result<std::string> revealPlayingTrack(TrackId trackId, ListId sourceListId);
    bool canNavigateBack() const;
    bool canNavigateForward() const;
    Result<> navigateHistory(bool forward);
    uimodel::TrackNavigationSubject focusedNavigationSubject() const;
    uimodel::TrackNavigationSubject navigationSubject(rt::NowPlayingInfo const& playing) const;
    Result<> navigateToArtist(std::string_view artist);
    Result<> revealTrackGroup(TrackId trackId, rt::BuiltinPreset preset);
    PresentationSelectionResult setPresentation(rt::TrackPresetId id);
    PresentationSelectionResult setPresentationKey(std::string_view key);
    PresentationSelectionResult selectSelectedPresentation();
    std::vector<rt::TrackField> sortableTrackColumns() const;
    Result<> sortByColumn(std::string_view columnId);
    Result<bool> openList(ListId id);
    /// Opens the unfiltered Playlist, marking the surviving targets and focusing the first in capture order.
    Result<> openPlaylist(rt::TrackSourceCache& sources, ListId listId, std::span<TrackId const> trackIds);
    ListChooserRows const& chooserRows() const noexcept { return _chooserRows; }
    std::int32_t selectedList() const noexcept { return _selectedList; }
    void selectListRow(std::int32_t index);
    void revealActiveList();
    ListNavigationModel& navigation() noexcept { return _navigation; }
    ListNavigationModel const& navigation() const noexcept { return _navigation; }
    /// Reloads the active view and reads its rows again: a row's resolved file
    /// path depends on the filesystem as well as on the library.
    void reloadActiveList();
    Result<> applyFilter();

  private:
    Result<std::string> revealLoadedTrack(TrackId trackId);
    bool trySetSelectedTrackById(TrackId trackId);
    void invalidateFocusedCredits() noexcept;
    std::optional<std::size_t> rowIndexOf(TrackId trackId) const;
    // @p projection is the loaded projection already locked by a caller that
    // looks up many ids, or nullptr when it has expired.
    std::optional<std::size_t> rowIndexOf(TrackId trackId, rt::TrackListProjection const* projection) const;
    bool containsTrackId(TrackId trackId) const;
    void clearMarkState();
    void reconcileMarks();
    std::unordered_set<TrackId> liveSubset(std::unordered_set<TrackId> const& ids) const;
    void applyVisualRange();
    void endVisualSelection();
    void publishSelection();
    void publishFocusMove();
    void afterFocusMove();
    void focusActiveView();
    PresentationSelectionResult applyPresentation(std::optional<rt::TrackPresetId> optId);
    void syncSelectedPresentation();
    void refreshPresentationNavigation();
    void syncFilter(rt::TrackListViewState const& state, rt::TrackListProjection const& projection);
    void refreshNavigationTree();
    // The display order and sections of a view; row data is not read here.
    struct TrackItemsSnapshot final
    {
      std::shared_ptr<rt::TrackListProjection const> projectionPtr{};
      std::vector<TrackId> trackIds{};
      std::vector<TrackSection> sections{};
      rt::TrackRowPathMode pathMode = rt::TrackRowPathMode::IfUntitled;
      // False when tracks deleted by an unpublished commit were left out.
      bool matchesProjection = true;
    };

    Result<TrackItemsSnapshot> materializeView(rt::TrackListViewState const& state);
    TrackItemsSnapshot materializeUpdatedView(rt::TrackListViewState const& state);
    void installRows(rt::TrackListViewState const& state, TrackItemsSnapshot snapshot);
    Result<> refreshActiveView();
    Result<> refreshKeepingSelection();
    void refreshActiveList();
    void restoreSelection(TrackId previousTrackId);
    void recoverWorkspaceView(bool tryKeepCurrentView = true);
    Error formatNavigationFailedError(Error const& error) const;
    Result<> syncRevealView(rt::ViewId viewId);
    void recoverFailedReveal(rt::ViewId previousView, rt::ViewId destination);
    struct PreparedView final
    {
      rt::TrackListViewState state{};
      TrackItemsSnapshot rows{};
    };

    Result<PreparedView> prepareView(rt::ViewId viewId);
    void installView(PreparedView view);
    Result<> attachView(rt::ViewId viewId);
    Result<bool> attachActiveWorkspaceView();
    rt::TrackPresentationSpec presentationForList(ListId listId) const;
    Result<> navigateToList(ListId listId);
    Result<> navigateFromActiveView(rt::NavigationRequest const& request, TrackId target = kInvalidTrackId);
    Result<> finishNavigation(rt::ViewId viewId, TrackId target = kInvalidTrackId);

    rt::Library const& _library;
    rt::ViewService& _views;
    rt::WorkspaceService& _workspace;
    i18n::MessageCatalog _textCatalog;
    uimodel::ListPresentations& _listPresentations;
    uimodel::TrackColumnLayouts const& _trackColumnLayouts;
    ListNavigationModel _navigation{};
    ListChooserRows _chooserRows{};
    std::int32_t _selectedList = 0;
    std::string _viewSyncError{};
    std::vector<TrackPresentationNavEntry> _presentationEntries{};
    LibraryTrackRows _trackRows;
    std::vector<TrackSection> _sections{};
    std::uint64_t _trackRowsRevision = 0;
    std::weak_ptr<rt::TrackListProjection const> _loadedProjectionPtr;
    bool _loadedRowsDirty = false;
    // The installed order is exactly the loaded projection's until it changes.
    bool _loadedOrderIsProjection = false;
    ListId _currentListId{rt::kAllTracksListId};
    rt::ViewId _activeViewId{rt::kInvalidViewId};
    std::int32_t _selectedPresentation = 0;
    std::int32_t _selectedTrack = 0;
    bool _trackCursorAvailable = false;
    async::Signal<bool> _trackCursorAvailableSignal;
    std::unordered_set<TrackId> _markedIds{};
    // Set while a visual selection is running; the base holds the mark set the
    // selection started from so cancelling can restore it exactly.
    std::optional<TrackId> _optVisualAnchor{};
    std::unordered_set<TrackId> _visualBaseIds{};
    struct FilterInput final
    {
      ShellInputDraft draft;
      std::weak_ptr<rt::TrackListProjection const> projectionPtr;
    };
    std::unordered_map<rt::ViewId, FilterInput> _filterInputs{};
    std::string _committedFilter{};
    ShellInputDraft _filterDraft{};
    bool _filterDraftPending = false;
    std::string _filterError{};
    // One focused track. Hits compare that id with the library revision last
    // observed from a committed change or from the snapshot that filled the
    // slot. They do not open a read transaction, and trackRowsRevision is not
    // a library revision.
    mutable TrackId _focusedCreditsTrackId = kInvalidTrackId;
    mutable std::uint64_t _focusedCreditsLibraryRevision = 0;
    mutable std::uint64_t _observedLibraryRevision = 0;
    mutable bool _focusedCreditsPopulated = false;
    mutable uimodel::TrackCreditSections _focusedCredits{};
    async::Subscription _viewDestroyedSub;
    async::Subscription _loadedProjectionSub;
    async::Subscription _customPresetsSub;
    async::Subscription _libraryChangesSub;
  };
} // namespace ao::tui
