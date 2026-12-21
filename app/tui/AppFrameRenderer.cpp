// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "AppFrameRenderer.h"

#include "AnchoredOverlay.h"
#include "CommandPalettePanel.h"
#include "CoverArt.h"
#include "CoverArtLoader.h"
#include "EventController.h"
#include "ExitController.h"
#include "FrameTimer.h"
#include "GoToMenu.h"
#include "GoToMenuHitRegions.h"
#include "HitRegions.h"
#include "Keymap.h"
#include "LibraryChooser.h"
#include "LibraryController.h"
#include "ListAuthoringController.h"
#include "MouseBindings.h"
#include "NavigationGeometry.h"
#include "NotificationCenterPanel.h"
#include "OutputDeviceController.h"
#include "OutputDevicePanel.h"
#include "PlaybackPanel.h"
#include "Preferences.h"
#include "PresentationPanel.h"
#include "QualityPanel.h"
#include "Render.h"
#include "SettingsEditor.h"
#include "ShellInteractionModel.h"
#include "StatusBar.h"
#include "TerminalTrackColumnProjection.h"
#include "TrackEditController.h"
#include "TrackPresentationNavigation.h"
#include "TrackPropertiesEditor.h"
#include "TrackTable.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/FrameClock.h>
#include <ao/uimodel/playback/seek/PlaybackPositionInteraction.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

namespace ao::tui::detail
{
  namespace
  {
    ftxui::Element commandPalettePopover(i18n::MessageCatalog const& textCatalog,
                                         ShellInteractionModel const& shell,
                                         KeymapPlan const& keymapPlan,
                                         std::int32_t const terminalColumns,
                                         std::int32_t const terminalRows,
                                         HitRegions& hitRegions)
    {
      if (shell.inputMode() != ShellInputMode::Command)
      {
        return {};
      }

      auto const panelColumns = commandPalettePanelColumns(terminalColumns);
      auto const panelRows = commandPalettePanelRows(terminalRows);

      return centerPopover(
        mousePanel(commandPalettePanel(textCatalog, shell, keymapPlan, panelColumns, &hitRegions.completion),
                   hitRegions.inputPanel) |
        ftxui::size(ftxui::WIDTH, ftxui::EQUAL, panelColumns) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, panelRows));
    }

    ftxui::Element quickFilterPopover(i18n::MessageCatalog const& textCatalog,
                                      ShellInteractionModel const& shell,
                                      KeymapPlan const& keymapPlan,
                                      QuickFilterPanelState const state,
                                      std::int32_t const terminalColumns,
                                      std::int32_t const terminalRows,
                                      HitRegions& hitRegions)
    {
      if (shell.inputMode() != ShellInputMode::QuickFilter)
      {
        return {};
      }

      auto const panelColumns = commandPalettePanelColumns(terminalColumns);
      auto const panelRows = quickFilterPanelRows(shell, state, terminalRows);

      return anchoredOverlay(
        mousePanel(
          quickFilterCompletionPanel(textCatalog, shell, keymapPlan, state, panelColumns, &hitRegions.completion),
          hitRegions.inputPanel) |
          ftxui::size(ftxui::WIDTH, ftxui::EQUAL, panelColumns) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, panelRows),
        {},
        AnchoredOverlayPlacement::Above,
        AnchoredOverlaySize{.columns = panelColumns, .rows = panelRows},
        AnchoredOverlayTerminal{.columns = terminalColumns, .rows = terminalRows},
        AnchoredOverlayOptions{.fallbackToBottom = true});
    }

    ftxui::Element libraryPopover(i18n::MessageCatalog const& textCatalog,
                                  ShellInteractionModel const& shell,
                                  KeymapPlan const& keymapPlan,
                                  LibraryController const& library,
                                  std::int32_t const terminalColumns,
                                  std::int32_t const terminalRows,
                                  HitRegions& hitRegions)
    {
      if (shell.overlay() != Overlay::ListChooser)
      {
        return {};
      }

      auto const& chooserRows = library.chooserRows();
      auto const columns = libraryChooserPaneColumns(textCatalog, chooserRows.labels(), keymapPlan, terminalColumns);
      auto const rows =
        std::min(kLibraryChooserRows, std::max(1, static_cast<std::int32_t>(chooserRows.entries().size())) + 5);
      return followingAnchoredOverlay(mousePanel(libraryChooserPane(textCatalog,
                                                                    chooserRows,
                                                                    library.selectedList(),
                                                                    keymapPlan,
                                                                    columns,
                                                                    shell.listSearch(),
                                                                    hitRegions.libraryRows,
                                                                    hitRegions.overlayPanel.navigationBox),
                                                 hitRegions.overlayPanel),
                                      hitRegions.libraryButtonBox,
                                      AnchoredOverlayPlacement::Above,
                                      AnchoredOverlaySize{.columns = columns, .rows = rows},
                                      AnchoredOverlayTerminal{.columns = terminalColumns, .rows = terminalRows},
                                      AnchoredOverlayOptions{.fallbackToBottom = true});
    }

    ftxui::Element pickerPopover(i18n::MessageCatalog const& textCatalog,
                                 ShellInteractionModel const& shell,
                                 KeymapPlan const& keymapPlan,
                                 LibraryController const& library,
                                 ftxui::Box const& presentationButtonBox,
                                 std::int32_t const terminalColumns,
                                 std::int32_t const terminalRows,
                                 HitRegions& hitRegions)
    {
      if (shell.overlay() == Overlay::ListChooser)
      {
        return libraryPopover(textCatalog, shell, keymapPlan, library, terminalColumns, terminalRows, hitRegions);
      }

      if (shell.overlay() != Overlay::PresentationPanel)
      {
        return {};
      }

      auto const& presetId = library.activePresentation().presetId;
      auto const panelColumns =
        presentationPanelColumns(textCatalog, library.presentationEntries(), presetId, keymapPlan, terminalColumns);

      return followingAnchoredOverlay(mousePanel(presentationPanel(textCatalog,
                                                                   library.presentationEntries(),
                                                                   presetId,
                                                                   library.selectedPresentation(),
                                                                   keymapPlan,
                                                                   &hitRegions.presentationRows,
                                                                   panelColumns,
                                                                   &shell.listSearch(),
                                                                   &hitRegions.overlayPanel.navigationBox),
                                                 hitRegions.overlayPanel) |
                                        ftxui::size(ftxui::HEIGHT, ftxui::LESS_THAN, kPresentationPanelRows),
                                      presentationButtonBox,
                                      AnchoredOverlayPlacement::Above,
                                      AnchoredOverlaySize{.columns = panelColumns, .rows = kPresentationPanelRows},
                                      AnchoredOverlayTerminal{.columns = terminalColumns});
    }

    enum class OverlayBackdrop : std::uint8_t
    {
      /// Left lit, because the workspace is still what the surface is about.
      Live,
      /// Dimmed, because the surface stands on its own and the workspace is not.
      Dimmed,
    };

    /**
     * @brief Composes @p overlayPtr over @p rootPtr, or reports nothing composed.
     *
     * Only a centred modal surface is dimmed. Anchored menus and the quick filter leave the workspace lit,
     * because the track table behind the filter is what the typing changes.
     *
     * @p rootPtr is left untouched when @p overlayPtr is null, so a caller can
     * offer candidates in turn and still fall through to the bare root.
     */
    ftxui::Element composeOverlay(ftxui::Element& rootPtr,
                                  ftxui::Element overlayPtr,
                                  OverlayBackdrop const backdrop = OverlayBackdrop::Live)
    {
      if (overlayPtr == nullptr)
      {
        return {};
      }

      return ftxui::dbox({
        backdrop == OverlayBackdrop::Dimmed ? std::move(rootPtr) | ftxui::dim : std::move(rootPtr),
        std::move(overlayPtr),
      });
    }

    std::int32_t sidePanelColumnsLimit(std::int32_t const terminalColumns)
    {
      return terminalColumns <= 0 ? terminalColumns : std::max(1, terminalColumns / 2);
    }

    uimodel::FrameClock::TimePoint monotonicFrameTime()
    {
      auto const frameTime = std::chrono::steady_clock::now().time_since_epoch();
      auto const micros = std::chrono::duration_cast<uimodel::FrameClock::Duration>(frameTime).count();

      return uimodel::FrameClock::fromMicros(micros);
    }
  } // namespace

  ftxui::Element AppFrameRenderer::activeModal(std::int32_t columns, std::int32_t rows) const
  {
    if (settings.isActive())
    {
      return settings.renderModal(columns, rows);
    }

    if (auto const* editor = trackEdit.activeEditor(); editor != nullptr)
    {
      return editor->renderModal(columns, rows);
    }

    if (auto modalPtr = listAuthoring.activeModal(columns, rows); modalPtr != nullptr)
    {
      return modalPtr;
    }

    return nullptr;
  }

  ftxui::Element AppFrameRenderer::operator()()
  {
    using namespace ftxui;

    auto const frameBuildScope = frameTimer.measureBuild();
    events.prepareCompletionFrame();

    auto const terminalSize = ftxui::Terminal::Size();
    auto const terminalColumns = terminalSize.dimx;
    auto const terminalRows = terminalSize.dimy;
    auto const playbackRows = playbackBarRows(terminalRows);
    auto const mainContentRows = terminalRows - playbackRows - kStatusBarRows;
    auto const detailVisible = shell.isDetailVisible();
    auto const& state = playback.snapshot().transport;
    hitRegions.clearFrameLocalRows();
    library.navigation().search().invalidateMouseRegions();
    shell.listSearch().invalidateMouseRegions();
    auto const frameTime = monotonicFrameTime();
    soulClock.update(state, preferences.reducedMotion, frameTime);
    // Pause coasting and aura cross-fades outlive the transport clock tick.
    soulSettling.store(soulClock.isSettling());

    auto const clockElapsed = playbackClock.interpolateElapsed(frameTime);
    auto const displayElapsed = state.hasSeekableSubject() ? optPreviewElapsed.value_or(clockElapsed) : clockElapsed;
    auto const animationElapsed =
      preferences.reducedMotion ? std::chrono::milliseconds{0}
                                : std::chrono::duration_cast<std::chrono::milliseconds>(frameTime.time_since_epoch());
    soulTransientElapsed = animationElapsed;
    auto const& presentation = library.activePresentation();
    auto const sidePanelLimit = sidePanelColumnsLimit(terminalColumns);
    auto detailPanelColumns = detailVisible ? detailPaneColumns(textCatalog, sidePanelLimit, coverColumns) : 0;
    hitRegions.navigationLayout = navigationGeometry(terminalColumns,
                                                     detailPanelColumns,
                                                     shell.isNavigationPinned(),
                                                     preferences.panelSeparator == "double",
                                                     events.panelWidths());
    detailPanelColumns = hitRegions.navigationLayout.detailColumns;
    auto const& navigationLayout = hitRegions.navigationLayout;
    shell.reconcileNavigationLayout(navigationLayout.canDock);
    auto const navigationSuspended = settings.isActive() || trackEdit.isActive() || listAuthoring.isActive() ||
                                     shell.isInputActive() || isModalOverlay(shell.overlay()) ||
                                     exitController.isWaitingForSubmittedWrite();
    auto const availableTrackColumns = navigationLayout.trackColumns;

    syncNavigationList();
    auto const& storedLayout = trackColumnResizePreview.layoutFor(library, trackColumnLayouts);
    auto const terminalColumnLayout =
      projectTerminalTrackColumnLayout(presentation, storedLayout, availableTrackColumns);
    auto const hoveredButton = shell.isInputActive() ? HoveredButton::None : events.hoveredButton();
    hitRegions.trackTableRevision = library.trackRowsRevision();
    auto tableElementPtr =
      trackTableView(textCatalog,
                     library.tracks(),
                     library.sections(),
                     library.selectedTrack(),
                     state.nowPlaying.trackId,
                     presentation,
                     TrackTableViewOptions{
                       .columnLayout = &terminalColumnLayout,
                       .resizeHandles = &hitRegions.trackColumnResizeHandles,
                       .sectionRowHitRegions = &hitRegions.trackSectionRows,
                       .tableBox = &hitRegions.trackTableBox,
                       .trackRowHitRegions = &hitRegions.trackRows,
                       .availableColumns = availableTrackColumns,
                       .viewportRows = terminalRows,
                       .markedTrackIds = &library.markedIds(),
                       .optRowTextCache = TrackTableRowCacheBinding{trackRowTextCache, hitRegions.trackTableRevision},
                       .emptyText = library.emptyStateText(),
                       .focused = shell.isTracksFocused(),
                     });

    // Read after the table prepared its window, which holds the focused row.
    auto const* const selectedTrack = library.selectedTrackRow();
    auto const coverArtVisible = detailVisible && selectedTrack != nullptr &&
                                 isDetailPaneShowingCoverArt(mainContentRows) && !isDetailArtworkSuppressed();

    // Artwork nobody can see is still a resource read and a transform, so
    // the request follows what the frame will actually show.
    if (coverArtVisible)
    {
      coverArt.request(selectedTrack->coverArtId);
    }
    else
    {
      coverArt.clear();
    }

    auto coverElementPtr = detailCoverArt(textCatalog,
                                          coverArtVisible ? coverArtMode : CoverArtDeliveryMode::Off,
                                          coverArt.preview(),
                                          coverArt.kittyPng(),
                                          coverColumns,
                                          &hitRegions.coverBox);
    auto const presentationTitle =
      trackPresentationDisplayLabel(textCatalog, presentation.presetId, library.presentationEntries());
    auto mainContentPtr = workspacePanel(std::move(tableElementPtr), presentationTitle, hoveredButton);
    auto popoverElementPtr = ftxui::Element{};
    auto const mainLayerPopover = [&](ftxui::Box const& rootAnchor,
                                      AnchoredOverlayPlacement const placement,
                                      std::int32_t const columns,
                                      std::int32_t const rows,
                                      ftxui::Element contentPtr)
    {
      return followingAnchoredOverlay(std::move(contentPtr),
                                      rootAnchor,
                                      placement,
                                      AnchoredOverlaySize{.columns = columns, .rows = rows},
                                      AnchoredOverlayTerminal{.columns = terminalColumns, .rows = terminalRows},
                                      AnchoredOverlayOptions{.overlayLayerTopRows = playbackRows});
    };

    addDetailPane(mainContentPtr, selectedTrack, std::move(coverElementPtr), detailPanelColumns, navigationSuspended);

    switch (shell.overlay())
    {
      case Overlay::None: break;
      case Overlay::QualityPanel:
      {
        auto panel = qualityPanel(textCatalog, state, keymapPlan, terminalColumns);
        popoverElementPtr =
          mainLayerPopover(hitRegions.soulButtonBox,
                           AnchoredOverlayPlacement::Below,
                           panel.columns,
                           0,
                           mousePanel(std::move(panel.elementPtr), hitRegions.overlayPanel, shell.overlayScroll()));
        break;
      }
      case Overlay::OutputDevices:
      {
        auto const panelColumns =
          outputDevicePanelColumns(textCatalog, outputDevices.viewState(), keymapPlan, terminalColumns);
        popoverElementPtr = mainLayerPopover(hitRegions.outputDeviceButtonBox,
                                             AnchoredOverlayPlacement::Below,
                                             panelColumns,
                                             0,
                                             mousePanel(outputDevicePanel(textCatalog,
                                                                          outputDevices.viewState(),
                                                                          outputDevices.selectedRow(),
                                                                          keymapPlan,
                                                                          &hitRegions.outputDeviceRows,
                                                                          panelColumns,
                                                                          &hitRegions.overlayPanel.navigationBox),
                                                        hitRegions.overlayPanel));
        break;
      }
      case Overlay::ListChooser:
      case Overlay::PresentationPanel:
      case Overlay::Notifications:
      case Overlay::Help:
      case Overlay::GoTo: break;
    }

    addNavigationPane(mainContentPtr, navigationSuspended);

    if (!shell.isInputActive() && shell.overlay() == Overlay::None && popoverElementPtr == nullptr &&
        !shell.isNavigationFocused() && events.isQualityHoverVisible())
    {
      auto panel = qualityPanel(textCatalog, state, keymapPlan, terminalColumns);
      popoverElementPtr = mainLayerPopover(hitRegions.soulButtonBox,
                                           AnchoredOverlayPlacement::Below,
                                           panel.columns,
                                           0,
                                           std::move(panel.elementPtr) | reflect(hitRegions.qualityHoverBox));
    }

    // Anchored menus over live content, so they take the same composition
    // as the root layer and the backdrop rule's Live default.
    auto composedMainPtr = composeOverlay(mainContentPtr, std::move(popoverElementPtr));
    auto mainLayerPtr = composedMainPtr != nullptr ? std::move(composedMainPtr) : std::move(mainContentPtr);
    auto const goToActive = shell.overlay() == Overlay::GoTo;
    auto const goToState = goToActive ? events.goToMenuState() : GoToMenuState{};
    auto statusPtr = renderStatusBar(terminalColumns, hoveredButton, goToState);
    auto rootPtr = vbox({
      playbackBar(textCatalog,
                  PlaybackBarViewState{
                    .playbackState = &state,
                    .succession = &playback.snapshot().succession,
                    .displayElapsed = displayElapsed,
                    .animationElapsed = animationElapsed,
                    .soulVisual = soulClock.animation().visualFrame(),
                    .outputView = &outputDevices.viewState(),
                    .outputDeviceBox = &hitRegions.outputDeviceButtonBox,
                    .soulButtonBox = &hitRegions.soulButtonBox,
                    .seekRailBox = &hitRegions.seekRailBox,
                    .volumeBox = &hitRegions.volumeBox,
                    .playbackModeBox = &hitRegions.playbackModeBox,
                    .metadataHitRegions = &hitRegions.playbackMetadata,
                    .outputDeviceHovered = hoveredButton == HoveredButton::OutputDevice,
                    .playbackModeHovered = hoveredButton == HoveredButton::PlaybackMode,
                    .titleHovered = hoveredButton == HoveredButton::PlaybackTitle,
                    .artistHovered = hoveredButton == HoveredButton::PlaybackArtist,
                    .albumHovered = hoveredButton == HoveredButton::PlaybackAlbum,
                    .terminalColumns = terminalColumns,
                  }),
      std::move(mainLayerPtr) | flex,
      goToActive ? text("") : statusPtr,
    });

    auto const modalBackdrop = preferences.dimBackdrop ? OverlayBackdrop::Dimmed : OverlayBackdrop::Live;

    // Root-layer overlays, ordered by keyboard ownership, strongest first:
    // whichever surface answers for every key must be drawn last, so no
    // candidate below may cover one that still owns input. Each is built
    // only once those above it decline, which also keeps a surface nobody
    // sees from publishing hit regions for rows nobody can click.
    if (auto modalPtr = activeModal(terminalColumns, terminalRows); modalPtr != nullptr)
    {
      return composeOverlay(rootPtr, std::move(modalPtr), modalBackdrop);
    }

    if (auto composedPtr = composeOverlay(
          rootPtr,
          commandPalettePopover(textCatalog, shell, keymapPlan, terminalColumns, terminalRows, hitRegions),
          modalBackdrop);
        composedPtr != nullptr)
    {
      return composedPtr;
    }

    if (auto composedPtr = composeOverlay(
          rootPtr,
          quickFilterPopover(
            textCatalog, shell, keymapPlan, events.quickFilterPanelState(), terminalColumns, terminalRows, hitRegions));
        composedPtr != nullptr)
    {
      return composedPtr;
    }

    if (goToActive)
    {
      auto const columns = std::clamp(terminalColumns - 4, 1, 60);
      auto const rows = std::max(1, terminalRows - 4);
      auto menuPtr = goToMenu(textCatalog, goToState, shell.overlayScroll(), columns, &hitRegions.goToMenu);
      auto panelPtr = mousePanel(std::move(menuPtr), hitRegions.overlayPanel) | size(HEIGHT, LESS_THAN, rows);
      return composeOverlay(
        rootPtr, vbox({centerPopover(std::move(panelPtr)) | flex, std::move(statusPtr)}), modalBackdrop);
    }

    if (shell.overlay() == Overlay::Help)
    {
      auto const columns = std::clamp(terminalColumns - 4, 1, 88);
      auto const rows = std::max(1, terminalRows - 4);
      return composeOverlay(
        rootPtr,
        centerPopover(helpPane(textCatalog, keymapPlan, columns, &hitRegions.overlayPanel, shell.overlayScroll()) |
                      size(HEIGHT, LESS_THAN, rows)),
        modalBackdrop);
    }

    if (auto composedPtr = composeOverlay(rootPtr,
                                          pickerPopover(textCatalog,
                                                        shell,
                                                        keymapPlan,
                                                        library,
                                                        hitRegions.presentationButtonBox,
                                                        terminalColumns,
                                                        terminalRows,
                                                        hitRegions));
        composedPtr != nullptr)
    {
      return composedPtr;
    }

    if (shell.overlay() == Overlay::Notifications)
    {
      return composeOverlay(
        rootPtr,
        events.notificationCenter().renderPopover(textCatalog,
                                                  activityStatusViewModel.viewState(),
                                                  hitRegions,
                                                  {.columns = terminalColumns, .rows = terminalRows}));
    }

    return rootPtr;
  }
} // namespace ao::tui::detail
