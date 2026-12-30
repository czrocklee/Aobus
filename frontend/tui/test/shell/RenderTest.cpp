// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/shell/Render.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/command/CommandCompletion.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/command/CommandPalettePanel.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/input/Keymap.h"
#include "tui/list/NavigationPanel.h"
#include "tui/playback/OutputDevicePanel.h"
#include "tui/playback/QualityPanel.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/NotificationCenterPanel.h"
#include "tui/status/StatusBar.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/PresentationPanel.h"
#include "tui/track/PresentationRowHitRegion.h"
#include "tui/track/TrackPresentationNavigation.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    ftxui::Element helpPane(std::int32_t const columns = 0)
    {
      return ao::tui::helpPane(ao::test::englishMessageCatalog(), defaultKeymapPlan(), columns);
    }

    ftxui::Element presentationPanel(std::vector<TrackPresentationNavEntry> const& items,
                                     rt::TrackPresetId const& activePresentation,
                                     std::int32_t const selectedIndex,
                                     std::vector<PresentationRowHitRegion>* const rowHitRegions = nullptr,
                                     std::int32_t const columns = 0)
    {
      return ao::tui::presentationPanel(ao::test::englishMessageCatalog(),
                                        items,
                                        activePresentation,
                                        selectedIndex,
                                        defaultKeymapPlan(),
                                        rowHitRegions,
                                        columns);
    }

    std::int32_t presentationPanelColumns(std::vector<TrackPresentationNavEntry> const& items,
                                          rt::TrackPresetId const& activePresentation,
                                          std::int32_t const terminalColumns)
    {
      return ao::tui::presentationPanelColumns(
        ao::test::englishMessageCatalog(), items, activePresentation, defaultKeymapPlan(), terminalColumns);
    }
  } // namespace

  TEST_CASE("Render - pseudo-localized overlays preserve keys and command input")
  {
    auto const pseudo = ao::test::messageCatalog("qps-ploc");
    CHECK(overlayHint(pseudo, defaultKeymapPlan(), Overlay::PresentationPanel).contains("Enter"));

    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "view albums"});
    auto const footer = i18n::requiredFormat(pseudo,
                                             i18n::TuiMessageId::ShellCommandPaletteFooter,
                                             {{"completeKey", "Tab"}, {"runKey", "Enter"}, {"cancelKey", "Esc"}});
    CHECK(renderText(commandPalettePanel(pseudo, shell, defaultKeymapPlan(), 120)).contains(footer));
    auto const narrow = renderElement(commandPalettePanel(pseudo, shell, defaultKeymapPlan(), 32), 32, 8);
    CHECK(narrow.text.contains(":view albums"));
    CHECK_FALSE(narrow.text.empty());
  }

  TEST_CASE("Render - German Quick Filter offers completion only after navigating a prefilled draft")
  {
    auto const german = ao::test::messageCatalog("de-AT");
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter, ShellInputDraft{.text = "Ba"});
    auto result = CommandCompletionResult{
      .replaceEnd = 2,
      .items =
        {
          {.completion = {.displayText = "Bach", .insertText = "Bach"}},
          {.completion = {.displayText = "Bartók", .insertText = "Bartók"}},
        },
    };
    shell.updateCommandCompletion({.optResult = std::move(result), .source = CommandCompletionSource::Quick});
    auto const renderFilter = [&]
    { return renderText(quickFilterCompletionPanel(german, shell, defaultKeymapPlan(), {.canSubmit = true})); };

    auto const unchanged = i18n::requiredFormat(
      german, i18n::TuiMessageId::QuickFilterUnchangedFooter, {{"acceptKey", "Enter"}, {"keepKey", "Esc"}});
    CHECK(renderFilter().contains(unchanged));
    REQUIRE(shell.tryMoveCommandCompletion(1));
    auto const completion = i18n::requiredFormat(german,
                                                 i18n::TuiMessageId::ShellQuickFilterFooter,
                                                 {{"acceptKey", "Enter"}, {"completeKey", "Tab"}, {"keepKey", "Esc"}});
    CHECK(renderFilter().contains(completion));
  }

  TEST_CASE("Render - help pane pairs effective shortcuts with actions and retains command-only entries")
  {
    auto const text = renderElement(helpPane(), 120, 80).text;

    CHECK(text.contains("reveal current track"));
    CHECK(text.contains(":view <id|auto>"));
    REQUIRE(text.contains(":sort <column-id>"));
    CHECK(lineIndexContaining(text, ":sort <column-id>") == lineIndexContaining(text, "sort tracks by column"));
    CHECK(text.contains("choose output"));
    CHECK(text.contains("choose presentation"));
    CHECK(text.contains("show notification center"));
    CHECK(text.contains(":scan / :scan cancel"));
    CHECK(text.contains("m / v / A / u"));
    CHECK(text.contains("{ / }"));
  }

  TEST_CASE("Render - help pane distinguishes playing and focused paths with a rebound or absent Go to key")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::KeymapModel{defaultKeymap()};
    auto const checkPaths = [&](std::string_view playing, std::string_view focused)
    {
      auto const text = renderElement(helpPane(catalog, KeymapPlan{model}, 120), 120, 80).text;
      REQUIRE(text.contains(playing));
      REQUIRE(text.contains(focused));
      CHECK(lineIndexContaining(text, playing) ==
            lineIndexContaining(text, i18n::requiredText(catalog, i18n::TuiMessageId::GoToComposer)));
      CHECK(lineIndexContaining(text, focused) ==
            lineIndexContaining(text, i18n::requiredText(catalog, i18n::TuiMessageId::GoToFocusedComposer)));
    };
    model.applyOverrides({{"tui.navigation.openGoTo", {"Z"}}});
    checkPaths("z c", "z C");
    model.applyOverrides({{"tui.navigation.openGoTo", {}}});
    checkPaths(":composer", ":focused composer");
  }

  TEST_CASE("Render - narrow Help distinguishes focused fields with and without a Go to key")
  {
    using namespace ftxui;

    for (auto const columns : {32, 40, 50})
    {
      CAPTURE(columns);
      auto model = uimodel::KeymapModel{defaultKeymap()};

      if (columns == 32)
      {
        model.applyOverrides({{"tui.navigation.openGoTo", {}}});
      }

      auto regions = PanelMouseRegions{};
      auto const rendered = renderElement(
        centerPopover(helpPane(ao::test::englishMessageCatalog(), KeymapPlan{model}, columns - 4, &regions, 0) |
                      size(HEIGHT, LESS_THAN, 20)),
        columns,
        24);
      INFO(rendered.text);
      auto remaining = std::string_view{rendered.text};

      for (auto const& [shortcut, field] : std::to_array<std::pair<std::string_view, std::string_view>>({
             {"g A", "Artist"},
             {"g B", "Album"},
             {"g C", "Composer"},
             {"g W", "Work"},
           }))
      {
        auto const start = remaining.find(columns == 32 ? ":focused " : shortcut);
        REQUIRE(start != std::string_view::npos);
        auto const end = remaining.find('\n', start);
        REQUIRE(end != std::string_view::npos);
        CHECK(remaining.substr(start, end - start).contains(field));
        remaining.remove_prefix(end + 1);
      }
    }
  }

  TEST_CASE("Render - help pane aligns localized descriptions after effective shortcuts")
  {
    auto const checkAligned =
      [](i18n::MessageCatalog const& textCatalog, std::array<std::string_view, 5> const descriptions)
    {
      auto const rendered = renderElement(helpPane(textCatalog, defaultKeymapPlan(), 120), 120, 80).text;
      auto const optExpectedColumn = textColumn(rendered, descriptions.front());
      REQUIRE(optExpectedColumn);

      for (auto const description : descriptions)
      {
        CHECK(textColumn(rendered, description) == optExpectedColumn);
      }
    };

    checkAligned(
      ao::test::englishMessageCatalog(), {"quick filter", "choose list", "reveal current track", "playback", "exit"});
    checkAligned(ao::test::messageCatalog("de-DE"),
                 {"Schnellfilter", "Liste wählen", "Aktuellen Titel zeigen", "Ausgabegerät wählen", "Beenden"});
    checkAligned(ao::test::messageCatalog("zh-CN"), {"快速筛选", "选择列表", "定位当前曲目", "播放控制", "退出"});

    for (auto const panelColumns : {40, 60})
    {
      auto const rendered = renderElement(helpPane(panelColumns), panelColumns, 80).text;
      CHECK(rendered.contains("quick filter"));
      CHECK(rendered.contains("choose list"));
      CHECK(rendered.contains("playback"));
      CHECK(rendered.contains("show selected track detail") == (panelColumns == 60));
      CHECK(textColumn(rendered, "quick filter") == textColumn(rendered, "choose list"));
      CHECK(textColumn(rendered, "quick filter") == textColumn(rendered, "playback"));
    }
  }

  TEST_CASE("Render - centered Help keeps its frame visible while the body scrolls")
  {
    using namespace ftxui;

    for (auto const* locale : {"en", "de", "zh-Hans"})
    {
      auto const catalog = ao::test::messageCatalog(locale);
      auto const footer = i18n::requiredFormat(catalog, i18n::TuiMessageId::ShellHelpFooter, {{"closeKey", "Esc"}});

      for (auto const columns : {32, 48, 100})
      {
        INFO(locale << " at " << columns << " columns");
        auto regions = PanelMouseRegions{};
        auto workspaceBox = kEmptyMouseBox;
        auto const renderHelp = [&](std::int32_t const scrollRow)
        {
          return renderElement(
            dbox({
              filler() | reflect(workspaceBox),
              centerPopover(helpPane(catalog, defaultKeymapPlan(), columns - 4, &regions, scrollRow) |
                            size(HEIGHT, LESS_THAN, 16)),
            }),
            columns,
            20);
        };
        auto const top = renderHelp(0);
        auto const originalBox = regions.box;
        REQUIRE(!originalBox.IsEmpty());
        CHECK(workspaceBox.x_min == 0);
        CHECK(workspaceBox.x_max == columns - 1);
        CHECK(std::abs(originalBox.x_min - (columns - 1 - originalBox.x_max)) <= 1);
        CHECK(originalBox.y_min == 19 - originalBox.y_max);
        CHECK(originalBox.y_min >= 1);
        CHECK(top.text.contains(footer));
        CHECK(top.text.contains(i18n::requiredText(catalog, i18n::TuiMessageId::ShellOverlayHelp)));
        CHECK(regions.navigationBox.y_min > originalBox.y_min);
        CHECK(regions.navigationBox.y_max < originalBox.y_max - 1);
        auto const bottom = renderHelp(1000);
        CHECK(bottom.text.contains(footer));
        CHECK(bottom.text.contains(i18n::requiredText(catalog, i18n::TuiMessageId::ShellHelpQuit)));
        CHECK(bottom.text.contains(i18n::requiredText(catalog, i18n::TuiMessageId::ShellOverlayHelp)));
        CHECK(regions.box == originalBox);
        CHECK(regions.contentBox.y_max - regions.contentBox.y_min >
              regions.navigationBox.y_max - regions.navigationBox.y_min);
      }
    }
  }

  TEST_CASE("Render - sidebar arrow hover highlights without shifting its click target")
  {
    using namespace ftxui;

    for (bool const hovered : {false, true})
    {
      auto left = Box{};
      auto right = Box{};
      auto const workspace = [] { return style::titledPanel("", text("Tracks") | flex); };
      auto const side = [] { return style::popupPanel("", text("Side")) | size(WIDTH, EQUAL, 26); };
      auto dockedPtr = dockDetailPane(workspace(), side(), 26, &right, hovered);
      dockedPtr = dockNavigationPanel(side(), std::move(dockedPtr), 26, &left, hovered);
      auto const rendered = renderElement(std::move(dockedPtr), 140, 16);

      for (auto const& box : {left, right})
      {
        CHECK(box.x_min == box.x_max);
        CHECK(box.y_min == box.y_max);
        auto const& pixel = rendered.screen.PixelAt(box.x_min, box.y_min);
        checkInteractiveSurface(pixel, hovered);
        CHECK_FALSE(pixel.dim);
      }

      CHECK(left.x_min == 25);
      CHECK(right.x_min == 114);
      auto collapsedPtr = collapsedDetailPane(workspace(), right, hovered);
      collapsedPtr = collapsedNavigationPanel(std::move(collapsedPtr), left, hovered);
      auto const hidden = renderElement(std::move(collapsedPtr), 140, 16);
      CHECK(left.x_min == 0);
      CHECK(right.x_min == 139);
      checkInteractiveSurface(hidden.screen.PixelAt(left.x_min, left.y_min), hovered);
      checkInteractiveSurface(hidden.screen.PixelAt(right.x_min, right.y_min), hovered);
    }
  }

  TEST_CASE("Render - center popover places content in the screen middle")
  {
    auto const rendered =
      renderElement(centerPopover(ftxui::text("Popup") | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, 5)), 21, 7);

    auto const optPopupBox = findTextCells(rendered.screen, "Popup");

    REQUIRE(optPopupBox);
    CHECK(optPopupBox->x_min == 8);
    CHECK(optPopupBox->y_min == 3);
  }

  TEST_CASE("Render - center popover clears a one-cell halo")
  {
    auto rows = ftxui::Elements{};

    for (std::int32_t row = 0; row < 7; ++row)
    {
      rows.push_back(ftxui::text(std::string(21, '#')));
    }

    auto const rendered =
      renderElement(ftxui::dbox({
                      ftxui::vbox(std::move(rows)),
                      centerPopover(ftxui::text("Popup") | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, 5)),
                    }),
                    21,
                    7);

    CHECK(rendered.screen.PixelAt(7, 3).character == " ");
    CHECK(rendered.screen.PixelAt(13, 3).character == " ");
    CHECK(rendered.screen.PixelAt(8, 2).character == " ");
    CHECK(rendered.screen.PixelAt(8, 4).character == " ");
    CHECK(rendered.screen.PixelAt(6, 3).character == "#");
    CHECK(rendered.screen.PixelAt(14, 3).character == "#");
  }

  TEST_CASE("Render - titled panel places workspace context on the lower edge")
  {
    auto listBox = ftxui::Box{};
    auto viewBox = ftxui::Box{};
    auto const rendered =
      renderElement(style::titledPanel(
                      "",
                      ftxui::text("Body"),
                      style::PanelOptions{
                        .leftFooter = style::PanelEdgeButton{.label = "list", .value = "All Tracks", .box = &listBox},
                        .leftFooterRight = style::PanelEdgeButton{.label = "view", .value = "albums", .box = &viewBox},
                        .rightFooter = "3 / 8 tracks",
                      }),
                    64,
                    5);

    auto const optListLabelBox = findTextCells(rendered.screen, "list");
    auto const optListValueBox = findTextCells(rendered.screen, "All Tracks");
    auto const optViewLabelBox = findTextCells(rendered.screen, "view");
    auto const optViewValueBox = findTextCells(rendered.screen, "albums");
    auto const optFooterBox = findTextCells(rendered.screen, "3 / 8 tracks");
    REQUIRE(optListLabelBox);
    REQUIRE(optListValueBox);
    REQUIRE(optViewLabelBox);
    REQUIRE(optViewValueBox);
    REQUIRE(optFooterBox);
    CHECK_FALSE(rendered.text.contains("view:"));
    CHECK(optListLabelBox->y_min == 4);
    CHECK(optListValueBox->y_min == 4);
    CHECK(optViewLabelBox->y_min == 4);
    CHECK(optViewValueBox->y_min == 4);
    CHECK(listBox.y_min == 4);
    CHECK(listBox.x_min <= optListLabelBox->x_min);
    CHECK(listBox.x_max >= optListValueBox->x_max);
    CHECK(viewBox.y_min == 4);
    CHECK(viewBox.x_min <= optViewLabelBox->x_min);
    CHECK(viewBox.x_max >= optViewValueBox->x_max);
    CHECK(rendered.screen.PixelAt(1, 0).character == "─");
    CHECK(rendered.screen.PixelAt(0, 4).character == "╰");
    CHECK(rendered.screen.PixelAt(1, 4).character == "─");
    auto const checkFrameEdgePixel = [&](std::int32_t const column)
    {
      auto const pixel = rendered.screen.PixelAt(column, 4);
      CHECK(pixel.foreground_color == ftxui::Color::Default);
      CHECK_FALSE(pixel.bold);
      CHECK_FALSE(pixel.dim);
    };
    CHECK(rendered.screen.PixelAt(optListValueBox->x_max + 1, 4).character == " ");
    CHECK(rendered.screen.PixelAt(optListValueBox->x_max + 2, 4).character == "─");
    CHECK(rendered.screen.PixelAt(optListValueBox->x_max + 3, 4).character == " ");
    checkFrameEdgePixel(optListValueBox->x_max + 1);
    checkFrameEdgePixel(optListValueBox->x_max + 2);
    checkFrameEdgePixel(optListValueBox->x_max + 3);
    checkSecondaryText(rendered.screen.PixelAt(optListLabelBox->x_min, 4));
    checkSecondaryText(rendered.screen.PixelAt(optViewLabelBox->x_min, 4));

    for (auto const column : {optListValueBox->x_min, optViewValueBox->x_min})
    {
      auto const& value = rendered.screen.PixelAt(column, 4);
      checkDefaultSurface(value);
      CHECK(value.bold);
    }

    CHECK(optFooterBox->y_min == 4);
    CHECK(rendered.screen.PixelAt(optFooterBox->x_min - 2, 4).character == "─");
    checkFrameEdgePixel(optFooterBox->x_min - 2);
    checkFrameEdgePixel(optFooterBox->x_min - 1);
    CHECK(rendered.screen.PixelAt(62, 4).character == "─");
    CHECK(rendered.screen.PixelAt(63, 4).character == "╯");
  }

  TEST_CASE("Render - hovered edge button uses interactive surface without tinting frame separators")
  {
    auto const rendered =
      renderElement(style::titledPanel(
                      "",
                      ftxui::text("Body"),
                      style::PanelOptions{
                        .leftFooter = style::PanelEdgeButton{.label = "list", .value = "All Tracks", .hovered = true},
                        .leftFooterRight = style::PanelEdgeButton{.label = "view", .value = "albums"},
                      }),
                    64,
                    5);

    auto const optListLabelBox = findTextCells(rendered.screen, "list");
    auto const optListValueBox = findTextCells(rendered.screen, "All Tracks");
    auto const optViewValueBox = findTextCells(rendered.screen, "albums");
    REQUIRE(optListLabelBox);
    REQUIRE(optListValueBox);
    REQUIRE(optViewValueBox);

    auto const hoveredPixel = rendered.screen.PixelAt(optListLabelBox->x_min, optListLabelBox->y_min);
    checkInteractiveSurface(hoveredPixel);
    checkInteractiveSurface(rendered.screen.PixelAt(optListValueBox->x_min, optListValueBox->y_min));
    checkDefaultSurface(rendered.screen.PixelAt(optListValueBox->x_max + 2, optListValueBox->y_min));
    auto const& view = rendered.screen.PixelAt(optViewValueBox->x_min, optViewValueBox->y_min);
    checkDefaultSurface(view);
    CHECK(view.bold);
  }

  TEST_CASE("Render - titled panel body padding is opt-in for popovers")
  {
    auto const unpadded = renderElement(style::titledPanel("Panel", ftxui::text("Body")), 16, 3);
    auto const padded = renderElement(style::popupPanel("Panel", ftxui::text("Body")), 16, 3);

    auto const optUnpaddedBody = findTextCells(unpadded.screen, "Body");
    auto const optPaddedBody = findTextCells(padded.screen, "Body");

    REQUIRE(optUnpaddedBody);
    REQUIRE(optPaddedBody);
    CHECK(optUnpaddedBody->x_min == 1);
    CHECK(optPaddedBody->x_min == 2);
  }

  TEST_CASE("Render - one effective keymap drives status, overlay, palette, and help hints")
  {
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({
      {"tui.shell.toggleListChooser", {"F2"}},
      {"tui.shell.toggleTrackDetail", {}},
      {"tui.shell.toggleAudioQuality", {"F5"}},
      {"tui.shell.toggleOutputDevices", {"F6"}},
      {"tui.shell.togglePresentationChooser", {"F7"}},
      {"tui.shell.toggleNotifications", {"F8"}},
      {"tui.playback.toggleMute", {"F9"}},
      {"tui.library.openQuickFilter", {"F3"}},
      {"tui.library.editQuickFilter", {"F10"}},
      {"tui.shell.openCommandPalette", {"F4"}},
    });
    auto const keymapPlan = KeymapPlan{model};
    auto shell = ShellInteractionModel{};

    auto const status =
      renderText(statusBar(StatusBarViewState{.terminalColumns = 140, .shell = &shell}, keymapPlan), 140);
    CHECK(status.contains("F3 Filter"));
    CHECK(status.contains("F4 command"));
    CHECK(status.contains("F2 lists"));
    CHECK_FALSE(status.contains("/ Filter"));
    CHECK_FALSE(status.contains(": command"));
    CHECK_FALSE(status.contains("d detail"));

    shell.focusNavigation();
    auto const listStatus = renderText(statusBar(StatusBarViewState{.shell = &shell}, keymapPlan), 140);
    CHECK(listStatus.contains("Enter open"));
    CHECK(listStatus.contains("Esc tracks"));
    shell.focusTracks();

    shell.toggleDetail();
    auto const detailStatus = renderText(statusBar(StatusBarViewState{.shell = &shell}, keymapPlan), 140);
    CHECK_FALSE(detailStatus.contains("Esc close"));
    CHECK(detailStatus.contains("F3 Filter"));
    CHECK_FALSE(detailStatus.contains("toggle"));

    auto const& textCatalog = ao::test::englishMessageCatalog();
    shell.beginInput(ShellInputMode::Command);
    shell.updateCommandCompletion(
      completeCommandDraft(textCatalog, shell.inputDraft(), shell.inputField().cursor(), {}));
    auto const palette = renderElement(commandPalettePanel(textCatalog, shell, keymapPlan, 72), 72, 18).text;
    REQUIRE(palette.contains("F2"));
    REQUIRE(palette.contains(":detail"));
    CHECK(lineIndexContaining(palette, "F2") == lineIndexContaining(palette, "choose list"));
    CHECK(lineIndexContaining(palette, ":detail") == lineIndexContaining(palette, "track detail"));
    CHECK_FALSE(palette.contains(" d "));

    auto const help = renderElement(helpPane(ao::test::englishMessageCatalog(), keymapPlan, 120), 120, 80).text;
    CHECK(help.contains("F2"));
    CHECK(help.contains("choose list"));
    CHECK(help.contains("F3"));
    CHECK(help.contains("quick filter"));
    CHECK(lineIndexContaining(help, "F2") == lineIndexContaining(help, "choose list"));
    CHECK(lineIndexContaining(help, "F3") == lineIndexContaining(help, "quick filter"));
    REQUIRE(help.contains("F10"));
    CHECK(lineIndexContaining(help, "F10") ==
          lineIndexContaining(help, i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellDetailEditQuickFilter)));
    REQUIRE(help.contains("F9"));
    CHECK(lineIndexContaining(help, "F9") ==
          lineIndexContaining(help, i18n::requiredText(textCatalog, i18n::SharedMessageId::PlaybackActionToggleMute)));
    CHECK_FALSE(help.contains("l  :lists"));
    CHECK_FALSE(help.contains("d  :detail"));
    CHECK_FALSE(help.contains("Enter run"));

    auto const quality =
      renderText(qualityPanel(textCatalog, rt::PlaybackTransportSnapshot{}, keymapPlan, 100).elementPtr, 100);
    auto const output =
      renderText(outputDevicePanel(textCatalog, uimodel::OutputDeviceViewState{}, -1, keymapPlan, nullptr, 100), 100);
    auto const presentation = renderText(presentationPanel(textCatalog, {}, {}, 0, keymapPlan, nullptr, 100), 100);
    auto panel = NotificationCenterPanel{};
    auto const notification = renderText(panel.render(textCatalog, uimodel::ActivityStatusViewState{}), 100);

    CHECK_FALSE(quality.contains("toggle"));
    CHECK_FALSE(output.contains("toggle"));
    CHECK_FALSE(presentation.contains("toggle"));
    CHECK_FALSE(notification.contains("toggle"));
    CHECK(notification.contains("No notifications"));
    CHECK(notification.contains("Esc close"));
    CHECK_FALSE(notification.contains("x hide"));
    CHECK_FALSE(notification.contains("j/k"));
  }

  TEST_CASE("Render - Help and palette distinguish filter actions when shortcuts are unavailable")
  {
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.library.openQuickFilter", {}}, {"tui.playback.toggleMute", {"Shift+F"}}});
    auto const plan = KeymapPlan{model};
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const checkCommands = [&](std::string_view rendered)
    {
      auto const quickFilter = i18n::requiredText(catalog, i18n::TuiMessageId::ShellDetailQuickFilter);
      auto const edit = i18n::requiredText(catalog, i18n::TuiMessageId::ShellDetailEditQuickFilter);
      REQUIRE(rendered.contains(":filter <text>"));
      CHECK(lineIndexContaining(rendered, ":filter <text>") == lineIndexContaining(rendered, quickFilter));
      CHECK(std::ranges::any_of(std::views::split(rendered, '\n'),
                                [&](auto row)
                                {
                                  auto const line = std::string_view{row};
                                  return line.contains(edit) && line.contains(":filter") && !line.contains("<text>");
                                }));
    };
    auto const help = renderElement(helpPane(catalog, plan, 120), 120, 80).text;
    checkCommands(help);

    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "fil"});
    shell.updateCommandCompletion(completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}));
    auto const palette = renderElement(commandPalettePanel(catalog, shell, plan, 72), 72, 12).text;
    checkCommands(palette);
  }

  TEST_CASE("Render - Help and the palette show the mute command when another action owns Shift+M")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"track.orderMoveToBottom", {"Shift+M"}}});
    auto const plan = KeymapPlan{model};
    auto const label = i18n::requiredText(catalog, i18n::SharedMessageId::PlaybackActionToggleMute);
    auto const help = renderElement(helpPane(catalog, plan, 120), 120, 80).text;
    REQUIRE(help.contains(":mute"));
    CHECK(lineIndexContaining(help, ":mute") == lineIndexContaining(help, label));

    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "mu"});
    shell.updateCommandCompletion(completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}));
    auto const palette = renderElement(commandPalettePanel(catalog, shell, plan, 72), 72, 9).text;
    REQUIRE(palette.contains(":mute"));
    CHECK(lineIndexContaining(palette, ":mute") == lineIndexContaining(palette, label));
  }

  TEST_CASE("Render - combined help rows omit ambiguous partial shortcut sets")
  {
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({
      {"tui.library.previousSection", {}},
      {"tui.library.nextSection", {"F12"}},
      {"tui.library.playSelection", {}},
    });
    auto const plan = KeymapPlan{model};
    REQUIRE(plan.shortcutFor(KeyAction::PreviousSection).empty());
    REQUIRE(plan.shortcutFor(KeyAction::NextSection) == "F12");
    auto const rendered = renderElement(helpPane(ao::test::englishMessageCatalog(), plan, 120), 120, 80).text;

    CHECK(rendered.contains("previous / next group"));
    CHECK_FALSE(rendered.contains("F12"));
    CHECK_FALSE(rendered.contains("{ / }"));
    CHECK(rendered.contains(":play :pause :stop"));
    CHECK(rendered.contains("playback"));
    CHECK_FALSE(rendered.contains("Enter / Space / s"));
    CHECK(textColumn(rendered, "previous / next group") == textColumn(rendered, "playback"));
  }

  TEST_CASE("Render - a color selection overrides nested colors without losing the mark")
  {
    auto const restore = usePalette(ftxui::Terminal::Color::TrueColor);
    auto const rendered =
      renderElement(ftxui::text("A") | ftxui::color(ftxui::Color::Cyan) | ftxui::bgcolor(ftxui::Color::Blue) |
                      style::markedSurface() | style::selected(),
                    1,
                    1);
    auto const& pixel = rendered.screen.PixelAt(0, 0);
    checkInteractiveSurface(pixel);
    CHECK(pixel.inverted);
  }

  TEST_CASE("Render - presentation panel renders selected and active views")
  {
    auto const items = std::vector<TrackPresentationNavEntry>{
      {.id = rt::BuiltinPreset::Songs, .label = "Songs", .detail = "General-purpose song list."},
      {.id = rt::BuiltinPreset::Albums, .label = "Albums", .detail = "Grouped by album."},
    };
    auto rowHitRegions = std::vector<PresentationRowHitRegion>{};

    auto const rendered = renderElement(presentationPanel(items, rt::BuiltinPreset::Albums, 1, &rowHitRegions), 48, 16);

    CHECK(rendered.text.contains("Views"));
    CHECK(lineIndexContaining(rendered.text, "Albums") == 0);
    CHECK_FALSE(rendered.text.contains("albums"));
    CHECK(rendered.text.contains("* Albums"));
    CHECK(rendered.text.contains("Grouped by album."));
    CHECK_FALSE(rendered.text.contains("songs"));
    REQUIRE(rowHitRegions.size() == 2);
    CHECK(rowHitRegions[1].rowIndex == 1);
    CHECK_FALSE(rendered.screen.PixelAt(rowHitRegions[1].box.x_min, rowHitRegions[1].box.y_min).inverted);
    checkInteractiveSurface(rendered.screen.PixelAt(rowHitRegions[1].box.x_min, rowHitRegions[1].box.y_min));
  }

  TEST_CASE("Render - presentation panel displays the active custom label and carries its ID for selection")
  {
    auto const customId = rt::TrackPresetId{rt::CustomPresetId{0xabc}};
    auto const items = std::vector<TrackPresentationNavEntry>{
      {.id = customId, .label = "Listening Queue"},
    };
    auto rowHitRegions = std::vector<PresentationRowHitRegion>{};
    auto const rendered = renderElement(presentationPanel(items, customId, 0, &rowHitRegions), 48, 16);

    CHECK(lineIndexContaining(rendered.text, "Listening Queue") == 0);
    CHECK(rendered.text.contains("* Listening Queue"));
    CHECK_FALSE(rendered.text.contains("0000000000000abc"));
    REQUIRE(rowHitRegions.size() == 1);
    CHECK(rowHitRegions.front().presentationId == customId);
  }

  TEST_CASE("Render - presentation panel width follows content and terminal bounds")
  {
    auto const items = std::vector<TrackPresentationNavEntry>{
      {
        .id = rt::BuiltinPreset::Albums,
        .label = "Wide View",
        .detail = "Detailed description long enough to widen the picker beyond the default.",
      },
    };

    auto const wideColumns = presentationPanelColumns(items, rt::BuiltinPreset::Albums, 120);

    CHECK(wideColumns > kPresentationPanelColumns);
    CHECK(wideColumns <= 120);
    CHECK(presentationPanelColumns(items, rt::BuiltinPreset::Albums, 60) == 60);
    auto const shortItems = std::vector{TrackPresentationNavEntry{.id = rt::BuiltinPreset::Songs, .label = "X"}};
    CHECK(presentationPanelColumns(shortItems, rt::BuiltinPreset::Songs, 120) < kPresentationPanelColumns);

    auto const rendered =
      renderElement(presentationPanel(items, rt::BuiltinPreset::Albums, 0, nullptr, wideColumns), wideColumns, 16);

    CHECK(rendered.text.contains("Wide View · Detailed description"));

    for (auto const columns : {32, 48, 60, 80})
    {
      CAPTURE(columns);
      auto rows = std::vector<PresentationRowHitRegion>{};
      auto const narrow =
        renderElement(presentationPanel(items, rt::BuiltinPreset::Albums, 0, &rows, columns), columns, 16);
      REQUIRE(rows.size() == 1);
      CHECK(rows.front().box.x_min == 2);
      CHECK(rows.front().box.x_max == columns - 3);
      checkDefaultSurface(narrow.screen.PixelAt(columns - 2, rows.front().box.y_min));

      // A long description must not squeeze a name that fits the row in full.
      auto const optName = findTextCells(narrow.screen, "* Wide View");
      auto const optDetail = findTextCells(narrow.screen, " · Detailed");
      REQUIRE(optName);
      REQUIRE(optDetail);
      CHECK(optName->y_min == rows.front().box.y_min);
      CHECK(optDetail->x_min == optName->x_max + 1);
      CHECK_FALSE(narrow.screen.PixelAt(optName->x_max, optName->y_min).dim);
      auto const& detail = narrow.screen.PixelAt(optDetail->x_min, optDetail->y_min);
      checkInteractiveSurface(detail);
      CHECK_FALSE(detail.dim);
      CHECK_FALSE(detail.inverted);
    }
  }

  TEST_CASE("Render - empty presentation panel clears stale row hit regions")
  {
    auto rowHitRegions = std::vector{
      PresentationRowHitRegion{.rowIndex = 7, .box = ftxui::Box{.x_min = 2, .x_max = 8, .y_min = 3, .y_max = 3}},
    };
    auto const emptyRendered =
      renderElement(presentationPanel({}, rt::BuiltinPreset::Library, 99, &rowHitRegions), 48, 16);

    CHECK(emptyRendered.text.contains("Library"));
    CHECK(emptyRendered.text.contains("No views available"));
    CHECK(rowHitRegions.empty());
  }

  TEST_CASE("Render - out-of-range presentation selection leaves its row unselected")
  {
    auto rowHitRegions = std::vector<PresentationRowHitRegion>{};
    auto const items = std::vector<TrackPresentationNavEntry>{
      {.id = rt::BuiltinPreset::Songs, .label = "Songs", .detail = "General-purpose song list."},
    };
    auto const rendered = renderElement(presentationPanel(items, rt::BuiltinPreset::Songs, 99, &rowHitRegions), 48, 16);

    REQUIRE(rowHitRegions.size() == 1);
    CHECK_FALSE(rendered.screen.PixelAt(rowHitRegions[0].box.x_min, rowHitRegions[0].box.y_min).inverted);
  }
} // namespace ao::tui::test
