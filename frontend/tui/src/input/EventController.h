// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "tui/command/Command.h"
#include "tui/command/CommandCompletion.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/command/GoToMenuHitRegions.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/list/NavigationGeometry.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/PanelResize.h"
#include "tui/shell/PanelWidths.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/NotificationCenterPanel.h"
#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/track/TrackNavigation.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>
#include <ao/uimodel/playback/output/VolumeViewModel.h>
#include <ao/uimodel/playback/seek/PlaybackPosition.h>
#include <ao/uimodel/playback/seek/PlaybackPositionInteraction.h>
#include <ao/utility/ScopedRegistration.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ao::async
{
  class Runtime;
}

namespace ao::rt
{
  class NotificationService;
  class PlaybackService;
}

namespace ao::uimodel
{
  class ActivityStatusViewModel;
}

namespace ao::tui
{
  class LibraryScanController;
  class ListAuthoringController;
  class ListOrderController;
  class OutputDeviceController;
  class SettingsEditor;
  class TrackEditController;
  struct GoToMetadata;
  struct QuickFilterPanelState;
  enum class ListOrderCommand : std::uint8_t;
  enum class TrackEditorMode : std::uint8_t;

  using InputCompletionCallback =
    std::function<CommandCompletionResponse(std::string_view draft, std::size_t cursor, bool deferQuick)>;

  struct TrackColumnResizeTarget final
  {
    ListId listId = kInvalidListId;
    std::uint64_t rowsRevision = 0;

    bool matches(LibraryController const& library) const noexcept;
  };

  struct TrackColumnResizePreview final
  {
    TrackColumnResizeTarget target{};
    std::vector<uimodel::TrackColumnState> layout{};

    std::vector<uimodel::TrackColumnState> const& layoutFor(LibraryController const& library,
                                                            uimodel::TrackColumnLayouts const& layouts) const noexcept;
  };

  /**
   * The collaborators an EventController drives. Every field is mandatory; the
   * aggregate exists because they do not read as positional constructor
   * arguments, not to make any of them optional.
   */
  struct EventControllerBindings final
  {
    OutputDeviceController& outputDevices;
    HitRegions& hitRegions;
    uimodel::TrackColumnLayouts& trackColumnLayouts;
    TrackColumnResizePreview& trackColumnResizePreview;
    uimodel::ActivityStatusViewModel& activityStatusViewModel;
    rt::NotificationService& notifications;
    LibraryScanController& libraryScan;
    ListOrderController& listOrder;
    TrackEditController& trackEdit;
    ListAuthoringController& listAuthoring;
    SettingsEditor& settings;
    Preferences const& preferences;
    std::function<void()> requestRefresh;
    std::function<void()> requestExit;
    /// Whether the shell is holding input while a submitted write settles.
    std::function<bool()> isExitWaiting{};
    InputCompletionCallback commandCompletionCallback;
    FilterQuery filterCompletionCallback;
    std::function<void()> requestLayoutCheckpoint{};
  };

  class EventController final
  {
  public:
    EventController(ShellInteractionModel& shell,
                    LibraryController& library,
                    async::Runtime& asyncRuntime,
                    rt::PlaybackService& playback,
                    KeymapPlan const& keymapPlan,
                    EventControllerBindings bindings);

    bool isQualityHoverVisible() const noexcept { return _preferences.qualityHover && _qualityHoverVisible; }
    PanelWidths panelWidths() const noexcept;
    bool isPanelResizing(HoveredButton panel) const noexcept;
    std::optional<PanelDivider> keyboardResizeDivider() const noexcept;
    HoveredButton hoveredButton() const noexcept { return _hoveredButton; }
    GoToMenuState goToMenuState() const;
    NotificationCenterPanel& notificationCenter() noexcept { return _notificationCenter; }
    bool tryHandleEvent(ftxui::Event const& event);
    QuickFilterPanelState quickFilterPanelState() const;
    std::string commandHint() const;
    bool tryMarkCompletionReady() noexcept;
    void prepareCompletionFrame();
    bool tryInvalidateCompletion();
    // Media composition borrows the same selection-aware actions. Its native
    // producer and subscriptions must retire before this controller.
    uimodel::PlaybackActions& playbackActions() noexcept { return _playbackActions; }
    // Check retained hover against the painted frame; return whether a redraw is needed.
    bool tryRetireHover();
    void cancelTransientInteractions();
    void syncWorkspaceGeometry();

  private:
    bool isExitWaiting() const { return _isExitWaiting && _isExitWaiting(); }
    bool tryHandleDetailEvent(ftxui::Event const& event);
    void scrollDetail(std::int32_t delta);
    bool tryHandleNavigationEvent(ftxui::Event const& event);
    std::optional<bool> tryHandleNavigationMouse(ftxui::Mouse const& mouse);
    void activateNavigation(bool keyboard);
    void handleNavigationPress(ftxui::Mouse const& mouse);
    void leaveNavigation();
    void switchWorkspaceFocus();
    void reportNavigationPinChange(bool previous);
    void selectNavigationFromScrollbar(std::int32_t row);
    void applyFilter(ShellInputDraft draft, bool reportError = true);
    void toggleLists();
    void togglePinnedLists();
    void toggleDetailPanel();
    std::optional<bool> tryHandleDetailMouse(ftxui::Mouse const& mouse);
    void toggleQualityPanel();
    void toggleOutputDevices();
    void togglePresentationPanel();
    void toggleNotificationCenter();
    void handOffInputToModal();
    void editSelectedTrackProperties(TrackEditorMode mode);
    bool tryHandleListCreation(ftxui::Event const& event);
    /// The chooser's highlighted row, the focused Lists cursor, or the active List otherwise.
    /// From Filter always uses the active view instead.
    ListId listAuthoringTargetId() const;
    void createList(ListId targetId, std::string_view expression = {});
    void editList();
    void deleteList();
    void selectOutputDevice();
    void finishPresentationSelection(PresentationSelectionResult res);
    void revealCurrentTrack();
    void activateGoTo(CommandAction action, GoToMenuState const* painted = nullptr);
    bool tryHandleGoToEvent(ftxui::Event const& event);
    uimodel::TrackNavigationSubject metadataSubject(GoToMetadata target) const;
    void navigateMetadata(GoToMetadata target, uimodel::TrackNavigationSubject const& subject);
    bool tryPlaySelectedTrack();
    void reportPlaybackControlUnavailable();
    void applyListOrderCommand(ListOrderCommand command);
    void applyColumnSort(std::string_view columnId);
    void applyPaintedColumnSort(rt::TrackField field, bool ascending);
    void executePlaybackCommand(uimodel::PlaybackCommand command);
    void executeKeyAction(KeyAction action);
    void runCommand(Command const& command);
    void postActivityNotification(rt::NotificationSeverity severity, std::string message);
    void openInput(ShellInputMode mode, std::optional<ShellInputDraft> optDraft = std::nullopt);
    void inputEdited();
    bool isFilterFocusCurrent() const;
    void refreshCommandCompletion();
    void dismissCompletion();
    void dismissStaleCompletion();
    void cancelFilterDebounce() noexcept;
    void applyPendingFilter(std::uint64_t generation);
    void closeQuickFilter(bool acceptCompletion);
    bool tryHandleMouse(ftxui::Mouse const& mouse);
    bool tryHandleInputMouse(ftxui::Mouse const& mouse);
    bool tryHandleTrackPress(ftxui::Mouse const& mouse);
    std::optional<bool> handleActiveMouseDrag(ftxui::Mouse const& mouse);
    bool tryHandleTrackColumnResizeDrag(ftxui::Mouse const& mouse);
    bool tryHandleMouseWheel(ftxui::Mouse const& mouse, std::int32_t wheel);
    bool tryHandleMouseMove(ftxui::Mouse const& mouse);
    std::optional<bool> handleSeekRailPress(ftxui::Mouse const& mouse, bool modalInputActive);
    std::optional<bool> handleColumnResizePress(ftxui::Mouse const& mouse);
    bool tryHandleColumnSortPress(ftxui::Mouse const& mouse);
    std::optional<bool> handleScrollbarPress(ftxui::Mouse const& mouse);
    std::optional<bool> handleSectionPress(ftxui::Mouse const& mouse);
    bool tryHandlePlaybackMetadataPress(ftxui::Mouse const& mouse);
    bool tryHandlePlaybackModePress(ftxui::Mouse const& mouse);
    std::optional<bool> handleButtonPress(ftxui::Mouse const& mouse);
    bool tryHandleListChooserPress(ftxui::Mouse const& mouse);
    void openSelectedList();
    bool tryHandlePresentationPress(ftxui::Mouse const& mouse);
    bool tryHandleGoToPress(ftxui::Mouse const& mouse, GoToMenuHitRegions const& hitRegions);
    bool tryHandleOverlayPress(ftxui::Mouse const& mouse);
    void submitCommandInput();
    bool tryHandleCommandEvent(ftxui::Event const& event);
    bool tryHandleListSearchEvent(ftxui::Event const& event);
    bool tryMoveOverlaySelection(std::int32_t delta);
    bool tryHandleOverlayNavigation(ftxui::Event const& event);
    bool tryHandleOverlayActivation(ftxui::Event const& event);
    bool tryHandleOverlayEvent(ftxui::Event const& event);
    bool tryHandleRootEvent(ftxui::Event const& event);
    bool trySelectTrackFromScrollbar(std::int32_t row);
    void syncSeekSlider();
    std::chrono::milliseconds seekRailElapsed(std::int32_t column) const;
    void applySeekUpdate(uimodel::SeekSliderUpdate const& update);
    void cancelColumnResize();
    bool hasWorkspaceGesture() const noexcept;
    /**
     * @brief Drops pointer gestures the workspace can no longer own.
     *
     * Seek, scrollbar, and column drags are all aimed at geometry that an
     * overlay or text input either moves or takes away, so a surface change
     * ends them rather than letting them finish against a layout the user
     * never aimed at.
     */
    void cancelWorkspaceGestures();
    /// Opens @p overlay, retiring gestures the change invalidates.
    void openOverlay(Overlay overlay);
    /// Closes the active overlay, retiring gestures the change invalidates.
    void closeOverlay();

    NavigationGeometry panelGeometry() const;
    void beginKeyboardPanelResize();
    bool tryHandleKeyboardPanelResize(ftxui::Event const& event);
    void finishPanelResize(bool apply);
    bool tryBeginPanelResize(ftxui::Mouse const& mouse);
    bool tryHandlePanelResizeKey(ftxui::Event const& event);
    bool tryHandlePanelResizeDrag(ftxui::Mouse const& mouse);
    void commitPanelWidths(PanelWidths widths);

    struct PanelResizeInteraction final
    {
      PanelResize resize;
      std::optional<std::int32_t> optPointerStartX{};
      std::int32_t terminalColumns = 0;
      bool navigationPinned = false;
      bool detailVisible = false;
      PanelWidths preview{};
    };

    struct TrackColumnResizeDrag final
    {
      rt::TrackField field = rt::TrackField::Title;
      std::int32_t startX = 0;
      std::optional<std::int32_t> optSortClickY{};
      bool nextSortAscending = true;
      std::int32_t startColumns = 0;
      TrackColumnResizeTarget target{};
    };

    struct TrackScrollbarDrag final
    {};

    struct SeekRailDrag final
    {};

    ShellInteractionModel& _shell;
    LibraryController& _library;
    KeymapPlan const& _keymapPlan;
    async::Runtime& _asyncRuntime;
    rt::PlaybackService& _playback;
    uimodel::PlaybackActions _playbackActions;
    uimodel::PlaybackPositionViewModel _seekViewModel;
    uimodel::VolumeViewModel _volumeViewModel;
    OutputDeviceController& _outputDevices;
    HitRegions& _hitRegions;
    uimodel::TrackColumnLayouts& _trackColumnLayouts;
    TrackColumnResizePreview& _trackColumnResizePreview;
    std::variant<std::monostate, TrackColumnResizeDrag, TrackScrollbarDrag, SeekRailDrag, PanelResizeInteraction>
      _workspaceGesture{};
    uimodel::SeekInteraction _seekSlider{};
    GoToMenuState _goTo{};
    NotificationCenterPanel _notificationCenter{};
    uimodel::ActivityStatusViewModel& _activityStatusViewModel;
    rt::NotificationService& _notifications;
    LibraryScanController& _libraryScan;
    ListOrderController& _listOrder;
    TrackEditController& _trackEdit;
    ListAuthoringController& _listAuthoring;
    SettingsEditor& _settings;
    Preferences const& _preferences;
    std::function<void()> _requestRefresh;
    std::function<void()> _requestExit;
    std::function<bool()> _isExitWaiting;
    InputCompletionCallback _commandCompletionCallback;
    FilterQuery _filterCompletionCallback;
    std::uint64_t _filterFocusGeneration = 0;
    bool _quickRefreshDue = false;
    std::function<void()> _requestLayoutCheckpoint;
    NavigationGeometry _lastNavigationGeometry{};
    ftxui::Box _lastTrackTableBox = kEmptyMouseBox;
    bool _navigationScrollbarDrag = false;
    TrackId _lastClickedTrack = kInvalidTrackId;
    ListId _lastClickedList = kInvalidListId;
    std::chrono::steady_clock::time_point _lastTrackClickedAt{};
    bool _qualityHoverVisible = false;
    HoveredButton _hoveredButton = HoveredButton::None;
    std::optional<ftxui::Mouse> _optLastMouse;
    std::uint64_t _filterDebounceGeneration = 0;
    async::Subscription _trackCursorSub;
    async::Subscription _revealSub;
    // Declared last so teardown requests stop before any callback target is destroyed.
    utility::ScopedRegistration _filterDebounceTask{};
  };
} // namespace ao::tui
