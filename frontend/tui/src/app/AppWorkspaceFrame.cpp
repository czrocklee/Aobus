// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/app/AppFrameRenderer.h"
#include "tui/app/ExitController.h"
#include "tui/command/Command.h"
#include "tui/command/GoToMenuHitRegions.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/NavigationPanel.h"
#include "tui/preference/Preferences.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/shell/Render.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/shell/ShellText.h"
#include "tui/status/StatusBar.h"
#include "tui/track/edit/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>

#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui::detail
{
  bool AppFrameRenderer::isDetailArtworkSuppressed() const
  {
    return settings.isActive() || trackEdit.isActive() || listAuthoring.isActive() ||
           exitController.phase() != ExitController::Phase::Running;
  }

  void AppFrameRenderer::syncNavigationList()
  {
    if (observedList != library.currentListId())
    {
      observedList = library.currentListId();

      if (!shell.isNavigationFocused())
      {
        library.navigation().reveal(observedList);
      }
      else if (!library.navigation().search().isActive())
      {
        library.navigation().expandPath(observedList);
      }
    }
  }

  void AppFrameRenderer::addDetailPane(ftxui::Element& mainContentPtr,
                                       rt::TrackRow const* const track,
                                       ftxui::Element coverPtr,
                                       std::int32_t const columns,
                                       bool const suspended)
  {
    auto const trackId = track == nullptr ? kInvalidTrackId : track->id;

    if (trackId != observedDetailTrack)
    {
      observedDetailTrack = trackId;
      shell.resetDetailScroll();
      shell.detailSections().selected = 0;
    }

    if (shell.isDetailVisible())
    {
      hitRegions.detailTrack = trackId;
      auto const& credits = library.focusedCredits();
      mainContentPtr = dockDetailPane(
        std::move(mainContentPtr),
        detailPane(textCatalog,
                   track,
                   std::move(coverPtr),
                   columns,
                   &hitRegions.detailPanel,
                   shell.detailScroll(),
                   {
                     .sections = shell.detailSections(),
                     .headerBoxes = &hitRegions.detailSectionBoxes,
                     .credits = &credits,
                     .focused = shell.isDetailFocused() && !suspended,
                   }),
        columns,
        suspended ? nullptr : &hitRegions.detailToggleBox,
        events.hoveredButton() == HoveredButton::DetailToggle || events.isPanelResizing(HoveredButton::DetailToggle),
        {
          .separateBorders = preferences.panelSeparator == "double",
          .hoverBox = suspended ? nullptr : &hitRegions.detailDividerBox,
          .revealOnHover = preferences.revealIndicatorsOnHover,
          .dragging = events.isPanelResizing(HoveredButton::DetailToggle),
        });
    }
    else if (!suspended)
    {
      mainContentPtr =
        collapsedDetailPane(std::move(mainContentPtr),
                            hitRegions.detailToggleBox,
                            events.hoveredButton() == HoveredButton::DetailToggle,
                            preferences.revealIndicatorsOnHover,
                            preferences.revealIndicatorsOnHover ? &hitRegions.detailDividerBox : nullptr);
    }
  }

  void AppFrameRenderer::addNavigationPane(ftxui::Element& mainContentPtr, bool const navigationSuspended)
  {
    if (auto const& layout = hitRegions.navigationLayout; layout.docked)
    {
      auto const focused = shell.isNavigationFocused() && !navigationSuspended;
      auto const creationHint =
        focused ? listCreationHint(textCatalog, keymapPlan, style::popupPanelBodyColumns(layout.columns))
                : std::string{};
      auto navigationPtr = navigationPanel(textCatalog,
                                           library.navigation(),
                                           library.currentListId(),
                                           {
                                             .columns = layout.columns,
                                             .focused = focused,
                                             .creationHint = creationHint,
                                             .regions = navigationSuspended ? nullptr : &hitRegions.navigation,
                                           });
      mainContentPtr =
        dockNavigationPanel(std::move(navigationPtr),
                            std::move(mainContentPtr),
                            layout.columns,
                            navigationSuspended ? nullptr : &hitRegions.navigationPinBox,
                            events.hoveredButton() == HoveredButton::NavigationToggle ||
                              events.isPanelResizing(HoveredButton::NavigationToggle),
                            {
                              .separateBorders = preferences.panelSeparator == "double",
                              .hoverBox = navigationSuspended ? nullptr : &hitRegions.navigationDividerBox,
                              .revealOnHover = preferences.revealIndicatorsOnHover,
                              .dragging = events.isPanelResizing(HoveredButton::NavigationToggle),
                            });
    }
    else if (layout.canDock && !navigationSuspended)
    {
      mainContentPtr =
        collapsedNavigationPanel(std::move(mainContentPtr),
                                 hitRegions.navigationPinBox,
                                 events.hoveredButton() == HoveredButton::NavigationToggle,
                                 preferences.revealIndicatorsOnHover,
                                 preferences.revealIndicatorsOnHover ? &hitRegions.navigationDividerBox : nullptr);
    }
  }

  ftxui::Element AppFrameRenderer::workspacePanel(ftxui::Element tableElementPtr,
                                                  std::string_view const presentationTitle,
                                                  HoveredButton const hoveredButton)
  {
    tableElementPtr = style::scrollablePanelBody(std::move(tableElementPtr));
    auto const showList = !hitRegions.navigationLayout.docked;
    auto const listLabel = showList ? chromeText(textCatalog, i18n::TuiMessageId::ShellWorkspaceList) : std::string{};
    auto const viewLabel = chromeText(textCatalog, i18n::TuiMessageId::ShellWorkspaceView);
    auto const fixedColumns = 11 + cellWidth(viewLabel) + (showList ? cellWidth(listLabel) + 4 : 0);
    auto const panelColumns = hitRegions.navigationLayout.trackColumns + 2 + style::kPanelBodyPaddingColumns;

    if (panelColumns < fixedColumns)
    {
      return style::titledPanel("", std::move(tableElementPtr)) | ftxui::flex;
    }

    auto summary = selectionSummary(textCatalog,
                                    library.tracks().size(),
                                    library.selectedTrack(),
                                    library.markedIds().size(),
                                    library.isVisualSelectionActive());
    auto const valueColumns = std::max(0, panelColumns - fixedColumns);
    summary = ellipsizeToCellWidth(summary, std::max(0, valueColumns - 4));
    auto const titleColumns = std::max(0, valueColumns - cellWidth(summary));
    auto const listTitleLimit = showList ? titleColumns / 2 : 0;
    auto const listTitle = listTitleLimit > 0 ? library.currentListTitle() : std::string{};
    auto const listColumns = std::min(cellWidth(listTitle), listTitleLimit);
    auto const visibleListTitle = ellipsizeToCellWidth(listTitle, listColumns);
    auto const viewTitle = ellipsizeToCellWidth(presentationTitle, titleColumns - listColumns);
    auto panelOptions = style::PanelOptions{
      .leftFooter =
        {
          .label = viewLabel,
          .value = viewTitle,
          .box = &hitRegions.presentationButtonBox,
          .hovered = hoveredButton == HoveredButton::Presentation,
        },
    };

    if (showList)
    {
      panelOptions.leftFooterRight = panelOptions.leftFooter;
      panelOptions.leftFooter = {
        .label = listLabel,
        .value = visibleListTitle,
        .box = &hitRegions.libraryButtonBox,
        .hovered = hoveredButton == HoveredButton::Library,
      };
    }

    panelOptions.rightFooter = summary;
    return style::titledPanel("", std::move(tableElementPtr), panelOptions) | ftxui::flex;
  }

  ftxui::Element AppFrameRenderer::renderStatusBar(std::int32_t const terminalColumns,
                                                   HoveredButton const hoveredButton,
                                                   GoToMenuState const& goToState)
  {
    using namespace ftxui;
    hitRegions.statusFilterProjectionPtr = library.filterProjectionPtr();
    return exitController.isWaitingForSubmittedWrite()
             ? text(i18n::requiredText(textCatalog, i18n::TuiMessageId::EditorExitWaiting)) | style::warning()
             : statusBar(textCatalog,
                         StatusBarViewState{
                           .activityStatus = &activityStatusViewModel.viewState(),
                           .terminalColumns = terminalColumns,
                           .filterDraft = library.filterDraft(),
                           .filterInvalid = !library.filterError().empty(),
                           .hasTrackSelection = !library.tracks().empty(),
                           .visualSelectionActive = library.isVisualSelectionActive(),
                           .navigationSearching = library.navigation().search().isActive(),
                           .navigationDocked = hitRegions.navigationLayout.docked,
                           .optResizingDivider = events.keyboardResizeDivider(),
                           .shell = &shell,
                           .activityStatusBox = &hitRegions.activityStatusBox,
                           .cancelSelectionBox = &hitRegions.cancelSelectionBox,
                           .navigationSearchBox = &hitRegions.navigationSearchBox,
                           .activityStatusHovered = hoveredButton == HoveredButton::ActivityStatus,
                           .settingsButtonBox = &hitRegions.settingsButtonBox,
                           .settingsHovered = hoveredButton == HoveredButton::Settings,
                           .hoveredPlaybackMode =
                             hoveredButton == HoveredButton::PlaybackMode ? &playback.snapshot().succession : nullptr,
                           .actionHitRegions = &hitRegions.statusActions,
                           .inputHitRegions = &hitRegions.completion,
                           .goToState = goToState,
                           .goToHitRegions = &hitRegions.goToStatus,
                         },
                         keymapPlan);
  }
} // namespace ao::tui::detail
