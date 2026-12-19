// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/Render.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/tui/KeymapTestSupport.h"
#include "test/tui/RenderTestSupport.h"
#include "tui/AnchoredOverlay.h"
#include "tui/CommandCompletion.h"
#include "tui/CommandCompletionResult.h"
#include "tui/CommandPalettePanel.h"
#include "tui/CoverArt.h"
#include "tui/HitRegions.h"
#include "tui/Keymap.h"
#include "tui/MouseBindings.h"
#include "tui/NavigationPanel.h"
#include "tui/NotificationCenterPanel.h"
#include "tui/OutputDevicePanel.h"
#include "tui/PresentationPanel.h"
#include "tui/QualityPanel.h"
#include "tui/ShellInputDraft.h"
#include "tui/ShellInteractionModel.h"
#include "tui/ShellText.h"
#include "tui/StatusBar.h"
#include "tui/Style.h"
#include "tui/TextCell.h"
#include "tui/TrackPresentationNavigation.h"
#include "tui/TrackTable.h"
#include <ao/AudioCodec.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    std::int32_t englishDetailPaneColumns(std::int32_t const terminalColumns)
    {
      return detailPaneColumns(ao::test::englishMessageCatalog(), terminalColumns, kCoverArtDefaultColumns);
    }

    ftxui::Element englishDetailPane(rt::TrackRow const* const selectedTrack,
                                     ftxui::Element coverElementPtr,
                                     std::int32_t const columns)
    {
      return detailPane(ao::test::englishMessageCatalog(), selectedTrack, std::move(coverElementPtr), columns);
    }

    /// The upper-half block a Blocks-mode cover paints its cells with.
    constexpr std::string_view kBlockArtworkGlyph = "▀";
    /// The cap the pane puts on a field label, matching the GTK detail grid.
    constexpr std::int32_t kDetailLabelColumns = 12;
    constexpr std::int32_t kDetailValueColumns = 24;

    constexpr std::string_view kSynchronizedUpdateBegin = "\033[?2026h";
    constexpr std::string_view kSynchronizedUpdateEnd = "\033[?2026l";
    constexpr std::string_view kKittyDeletePrefix = "\033_Ga=d";
    constexpr std::string_view kKittyDrawPrefix = "\033[s";

    /// Delete then draw, both inside one synchronized update, in one write.
    void checkBracketedReplacement(std::string const& escape)
    {
      CHECK(escape.starts_with(kSynchronizedUpdateBegin));
      CHECK(escape.ends_with(kSynchronizedUpdateEnd));

      auto const deleteOffset = escape.find(kKittyDeletePrefix);
      auto const drawOffset = escape.find(kKittyDrawPrefix);

      REQUIRE(deleteOffset != std::string::npos);
      REQUIRE(drawOffset != std::string::npos);
      CHECK(deleteOffset < drawOffset);
    }

    std::int32_t boxColumns(ftxui::Box const& box)
    {
      return box.x_max - box.x_min + 1;
    }

    std::int32_t boxRows(ftxui::Box const& box)
    {
      return box.y_max - box.y_min + 1;
    }

    std::optional<std::int32_t> textColumn(std::string_view const rendered, std::string_view const text)
    {
      auto const position = rendered.find(text);

      if (position == std::string_view::npos)
      {
        return std::nullopt;
      }

      auto const previousNewline = rendered.rfind('\n', position);
      auto const lineStart = previousNewline == std::string_view::npos ? 0 : previousNewline + 1;
      return cellWidth(rendered.substr(lineStart, position - lineStart));
    }

    /**
     * @brief Renders @p panePtr where the shell puts it: beside a flexible
     *        workspace, which is what makes its declared width its real one.
     */
    RenderedElement renderBesideWorkspace(ftxui::Element panePtr,
                                          ftxui::Box& paneBox,
                                          std::int32_t const terminalColumns = 120,
                                          std::int32_t const terminalRows = 40)
    {
      return renderElement(ftxui::hbox({ftxui::filler() | ftxui::flex, std::move(panePtr) | ftxui::reflect(paneBox)}),
                           terminalColumns,
                           terminalRows);
    }

    rt::TrackRow sparseRow()
    {
      return rt::TrackRow{.id = TrackId{1}, .title = "Untagged"};
    }

    rt::TrackRow fullyPopulatedRow()
    {
      return rt::TrackRow{
        .id = TrackId{2},
        .title = "A very long title that would widen any pane sized from its own selection",
        .artist = "An equally long artist credit that keeps going well past the pane",
        .album = "Album",
        .albumArtist = "Album Artist",
        .genre = "Genre",
        .composer = "Composer",
        .conductor = "Conductor",
        .ensemble = "Ensemble",
        .soloist = "Soloist",
        .tags = {"one", "two", "three"},
        .duration = std::chrono::seconds{299},
        .conductorCount = 1,
        .ensembleCount = 1,
        .soloistCount = 1,
        .year = 2014,
        .trackNumber = 7,
        .trackTotal = 12,
        .sampleRate = 44100,
        .bitDepth = 16,
        .codec = AudioCodec::Flac,
      };
    }

    CoverArtRows solidPreview(std::int32_t const columns = kCoverArtDefaultColumns)
    {
      return CoverArtRows(static_cast<std::size_t>(kCoverArtRows),
                          std::vector<CoverArtCell>(static_cast<std::size_t>(columns), CoverArtCell{}));
    }

    ftxui::Element commandPalettePanel(ShellInteractionModel const& shell, std::int32_t const columns = 0)
    {
      return ao::tui::commandPalettePanel(ao::test::englishMessageCatalog(), shell, defaultKeymapPlan(), columns);
    }

    ftxui::Element quickFilterCompletionPanel(ShellInteractionModel const& shell,
                                              std::int32_t const columns = 0,
                                              std::string_view const filterError = {})
    {
      return ao::tui::quickFilterCompletionPanel(ao::test::englishMessageCatalog(),
                                                 shell,
                                                 defaultKeymapPlan(),
                                                 {.canSubmit = true, .filterError = filterError},
                                                 columns);
    }

    ftxui::Element helpPane(std::int32_t const columns = 0)
    {
      return ao::tui::helpPane(ao::test::englishMessageCatalog(), defaultKeymapPlan(), columns);
    }

    ftxui::Element statusBar(StatusBarViewState const& state, KeymapPlan const& keymapPlan = defaultKeymapPlan())
    {
      return ao::tui::statusBar(ao::test::englishMessageCatalog(), state, keymapPlan);
    }

    std::string notificationHints(i18n::MessageCatalog const& catalog, std::string_view const target)
    {
      return i18n::requiredFormat(catalog,
                                  i18n::MessageId::TuiShellNotificationFooter,
                                  {{"target", target}, {"hideKey", "x"}, {"closeKey", "Esc"}});
    }

    void checkNotificationHints(std::string_view const rendered, std::string_view const footer)
    {
      for (auto const hint : std::views::split(footer, std::string_view{"  "}))
      {
        CHECK(rendered.contains(std::string_view{hint}));
      }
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

  TEST_CASE("i18n::MessageCatalog - resolves German and pseudo shell copy")
  {
    auto const german = ao::test::messageCatalog("de-AT");
    CHECK(chromeText(german, i18n::MessageId::TuiShellCommandPaletteTitle) == "Befehlspalette");
    CHECK(chromeText(german, i18n::MessageId::TuiShellQuickFilterTitle) == "Schnellfilter");
    CHECK(chromeText(german, i18n::MessageId::TuiShellQuickFilterFooter).contains("Enter übernehmen"));
    CHECK(chromeText(german, i18n::MessageId::TuiShellOverlayViews) == "Ansichten");
    CHECK(chromeText(german, i18n::MessageId::TuiLibraryNoSections) == "Keine Abschnitte in dieser Ansicht");

    auto const pseudo = ao::test::messageCatalog("qps-ploc");
    CHECK(chromeText(pseudo, i18n::MessageId::TuiShellCommandPaletteTitle) != "Command Palette");
    CHECK(chromeText(pseudo, i18n::MessageId::TuiShellQuickFilterTitle) != "Quick Filter");
    CHECK(overlayHintText(pseudo, i18n::MessageId::TuiShellHintViews).contains("Enter"));
    CHECK(chromeText(pseudo, i18n::MessageId::TuiLibraryNoTracksFound) !=
          "This List has no tracks. Choose another List to browse.");

    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "view albums"});
    auto const narrow = renderElement(commandPalettePanel(pseudo, shell, defaultKeymapPlan(), 32), 32, 8);
    CHECK(narrow.text.contains(":view albums"));
    CHECK_FALSE(narrow.text.empty());
  }

  TEST_CASE("Render - help pane pairs effective shortcuts with actions and retains command-only entries")
  {
    auto const text = renderElement(helpPane(), 120, 80).text;

    CHECK(text.contains("reveal current track"));
    CHECK(text.contains(":view <id>"));
    REQUIRE(text.contains(":sort <column-id>"));
    CHECK(lineIndexContaining(text, ":sort <column-id>") == lineIndexContaining(text, "sort tracks by column"));
    CHECK(text.contains("choose output"));
    CHECK(text.contains("choose presentation"));
    CHECK(text.contains("show notification center"));
    CHECK(text.contains(":scan / :scan cancel"));
    CHECK(text.contains("m / v / A / u"));
    CHECK(text.contains("{ / }"));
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
        CHECK(top.text.contains(chromeText(catalog, i18n::MessageId::TuiShellHelpFooter)));
        CHECK(top.text.contains(i18n::requiredText(catalog, i18n::MessageId::TuiShellOverlayHelp)));
        CHECK(regions.navigationBox.y_min > originalBox.y_min);
        CHECK(regions.navigationBox.y_max < originalBox.y_max - 1);
        auto const bottom = renderHelp(1000);
        CHECK(bottom.text.contains(chromeText(catalog, i18n::MessageId::TuiShellHelpFooter)));
        CHECK(bottom.text.contains(i18n::requiredText(catalog, i18n::MessageId::TuiShellHelpQuit)));
        CHECK(bottom.text.contains(i18n::requiredText(catalog, i18n::MessageId::TuiShellOverlayHelp)));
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
        CHECK(pixel.background_color == (hovered ? Color{Color::Yellow} : Color{Color::Default}));
        CHECK(pixel.dim == !hovered);
      }

      CHECK(left.x_min == 25);
      CHECK(right.x_min == 114);
      auto collapsedPtr = collapsedDetailPane(workspace(), right, hovered);
      collapsedPtr = collapsedNavigationPanel(std::move(collapsedPtr), left, hovered);
      auto const hidden = renderElement(std::move(collapsedPtr), 140, 16);
      CHECK(left.x_min == 0);
      CHECK(right.x_min == 139);
      CHECK(hidden.screen.PixelAt(left.x_min, left.y_min).background_color ==
            (hovered ? Color{Color::Yellow} : Color{Color::Default}));
      CHECK(hidden.screen.PixelAt(right.x_min, right.y_min).background_color ==
            (hovered ? Color{Color::Yellow} : Color{Color::Default}));
    }
  }

  TEST_CASE("Render - detail sidebar shares its border and keeps controls outside its padding")
  {
    using namespace ftxui;
    auto const track = rt::TrackRow{.id = TrackId{1}, .title = "Example"};

    for (std::int32_t const columns : {80, 140})
    {
      for (bool const listsVisible : {false, true})
      {
        auto detailRegions = PanelMouseRegions{};
        auto toggleBox = Box{};
        auto trackBox = Box{};
        auto workspacePtr =
          style::titledPanel(
            "", text("Tracks") | flex | style::selected(), {.bodyPaddingColumns = style::kPanelBodyPaddingColumns}) |
          reflect(trackBox);
        auto rootPtr = dockDetailPane(std::move(workspacePtr),
                                      detailPane(ao::test::englishMessageCatalog(), &track, {}, 30, &detailRegions),
                                      30,
                                      &toggleBox);

        if (listsVisible)
        {
          rootPtr =
            dockNavigationPanel(style::popupPanel("", text("Lists")) | size(WIDTH, EQUAL, 26), std::move(rootPtr), 26);
        }

        auto const rendered = renderElement(std::move(rootPtr), columns, 16);
        auto const divider = columns - 30;
        CHECK(trackBox.x_max == divider);
        CHECK(detailRegions.box.x_min == divider);
        CHECK(detailRegions.box.x_max == columns - 1);
        CHECK(toggleBox.x_min == divider);
        CHECK(rendered.screen.PixelAt(divider, 0).character == "┬");
        CHECK(rendered.screen.PixelAt(divider, 15).character == "┴");
        CHECK(rendered.screen.PixelAt(divider, toggleBox.y_min).character == "›");
        CHECK(rendered.screen.PixelAt(divider + 1, 1).character == " ");
        CHECK(rendered.screen.PixelAt(divider - 1, 1).character == " ");
        checkDefaultSurface(rendered.screen.PixelAt(divider - 1, 1));
        checkInteractiveSurface(rendered.screen.PixelAt(divider - 2, 1));
        CHECK(rendered.screen.PixelAt(columns - 2, 1).character == " ");
        CHECK_FALSE(rendered.text.contains("×"));
        auto const optTitle = findTextCells(rendered.screen, "Example");
        REQUIRE(optTitle);
        CHECK(optTitle->x_min > divider + 2);
        auto const optLabel = findTextCells(rendered.screen, "Title");
        REQUIRE(optLabel);
        CHECK(optLabel->x_min == divider + 2);
      }
    }
  }

  TEST_CASE("Render - detail pane size follows terminal bounds")
  {
    CHECK(englishDetailPaneColumns(120) == 42);
    CHECK(englishDetailPaneColumns(40) == 40);
  }

  TEST_CASE("Render - detail pane width follows the locale, never the selection")
  {
    auto const columns = englishDetailPaneColumns(120);
    auto const sparse = sparseRow();
    auto const populated = fullyPopulatedRow();
    auto emptyBox = ftxui::Box{};
    auto sparseBox = ftxui::Box{};
    auto populatedBox = ftxui::Box{};

    renderBesideWorkspace(englishDetailPane(nullptr, {}, columns), emptyBox);
    renderBesideWorkspace(englishDetailPane(&sparse, {}, columns), sparseBox);
    renderBesideWorkspace(englishDetailPane(&populated, {}, columns), populatedBox);

    CHECK(boxColumns(emptyBox) == columns);
    CHECK(boxColumns(sparseBox) == columns);
    CHECK(boxColumns(populatedBox) == columns);
  }

  TEST_CASE("Render - detail rows keep labels and values inside their budgets")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const columns = englishDetailPaneColumns(120);
    auto populated = fullyPopulatedRow();
    populated.albumArtist = "Various performers";
    auto paneBox = ftxui::Box{};
    auto const rendered = renderBesideWorkspace(englishDetailPane(&populated, {}, columns), paneBox);

    CHECK(rendered.text.contains(uimodel::trackFieldLabel(textCatalog, rt::TrackField::AlbumArtist)));
    auto const optLabel = findTextCells(rendered.screen, "Album Artist");
    auto const optValue = findTextCells(rendered.screen, "Various performers");
    REQUIRE(optLabel);
    REQUIRE(optValue);
    CHECK(optLabel->y_min == optValue->y_min);
    CHECK(optLabel->x_min == paneBox.x_min + 2);
    CHECK(optValue->x_min == paneBox.x_min + 16);
    CHECK(optValue->x_max <= paneBox.x_max - 2);
    CHECK_FALSE(rendered.text.contains("Title:"));
    CHECK(rendered.text.contains("Title"));
  }

  TEST_CASE("Render - narrow detail keeps a readable value column")
  {
    // The 80x24 floor: the side pane takes half of it and no more.
    constexpr std::int32_t kMinimumTerminalColumns = 80;
    auto const columns = englishDetailPaneColumns(kMinimumTerminalColumns / 2);
    auto const populated = fullyPopulatedRow();
    auto paneBox = ftxui::Box{};
    auto const rendered =
      renderBesideWorkspace(englishDetailPane(&populated, {}, columns), paneBox, kMinimumTerminalColumns, 24);

    CHECK(columns == kMinimumTerminalColumns / 2);
    CHECK(boxColumns(paneBox) == columns);
    auto const optValue = findTextCells(rendered.screen, "A very long title");
    REQUIRE(optValue);
    CHECK(optValue->x_min == paneBox.x_min + 16);
    CHECK(paneBox.x_max - 2 - optValue->x_min + 1 >= 12);
    CHECK_FALSE(rendered.text.contains("Title:"));
  }

  TEST_CASE("Render - detail omits optional rows a track does not carry")
  {
    auto const columns = englishDetailPaneColumns(120);
    auto const sparse = sparseRow();
    auto paneBox = ftxui::Box{};
    auto const rendered = renderBesideWorkspace(englishDetailPane(&sparse, {}, columns), paneBox);

    CHECK(rendered.text.contains(sparse.title));
    CHECK_FALSE(rendered.text.contains("Title:"));
    CHECK_FALSE(rendered.text.contains("Duration:"));
    CHECK_FALSE(rendered.text.contains("Composer"));
    CHECK_FALSE(rendered.text.contains("Sample Rate"));
  }

  TEST_CASE("Render - detail wraps complete identity and scrolls text independently of artwork")
  {
    using namespace ftxui;
    auto track = fullyPopulatedRow();
    track.title = "第一楽章 夜空の旋律 夜空の旋律 é 👩‍👩‍👧‍👦 終曲";
    track.work = "Concerto for Harpsichord and Strings in G minor";
    track.movement = "Allegro, con brio";
    track.tags = {"Final tag"};
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const full = renderElement(detailPane(catalog, &track, {}, 24), 24, 60);
    CHECK(full.text.contains("第一楽章"));
    CHECK(full.text.contains("終曲"));
    CHECK(full.text.contains("é"));
    CHECK(full.text.contains("👩‍👩‍👧‍👦"));
    auto const optFirst = findTextCells(full.screen, "第一楽章");
    REQUIRE(optFirst);
    CHECK(optFirst->x_min > 2);
    CHECK(full.screen.PixelAt(optFirst->x_min, optFirst->y_min).bold);

    auto regions = PanelMouseRegions{};
    auto artwork = Box{};
    auto const render = [&](std::int32_t scroll)
    {
      auto coverPtr = text("ART") | size(WIDTH, EQUAL, 20) | size(HEIGHT, EQUAL, 5) | reflect(artwork);
      return renderElement(detailPane(catalog, &track, std::move(coverPtr), 40, &regions, scroll), 40, 12);
    };
    auto const top = render(0);
    auto const coverTop = artwork;
    CHECK(top.text.contains("第一楽章"));
    CHECK(regions.contentBox.y_max - regions.contentBox.y_min >
          regions.navigationBox.y_max - regions.navigationBox.y_min);
    auto const lastOffset = boxRows(regions.contentBox) - boxRows(regions.navigationBox);
    auto const next = render(1);
    CHECK(regions.navigationBox.y_min - regions.contentBox.y_min == 1);
    CHECK(next.text.contains("ART"));
    auto const bottom = render(lastOffset);
    CHECK(bottom.text.contains("Final tag"));
    CHECK(regions.contentBox.y_max == regions.navigationBox.y_max);
    CHECK(artwork.x_min == coverTop.x_min);
    CHECK(artwork.y_min == coverTop.y_min);
    CHECK(artwork.y_max == coverTop.y_max);
    CHECK(bottom.text.contains("ART"));
    auto const shortTrack = sparseRow();
    auto const shortView = renderElement(detailPane(catalog, &shortTrack, {}, 40, &regions, 999), 40, 12);
    CHECK(shortView.text.contains("Untagged"));
  }

  TEST_CASE("Render - detail artwork carries no frame of its own")
  {
    auto const columns = englishDetailPaneColumns(120);
    auto const populated = fullyPopulatedRow();
    auto artworkBox = ftxui::Box{};
    auto paneBox = ftxui::Box{};
    auto const optPreview = std::optional{solidPreview()};
    auto coverPtr = detailCoverArt(ao::test::englishMessageCatalog(),
                                   CoverArtDeliveryMode::Blocks,
                                   optPreview,
                                   std::nullopt,
                                   kCoverArtDefaultColumns,
                                   &artworkBox);

    REQUIRE(coverPtr != nullptr);

    auto const rendered = renderBesideWorkspace(englishDetailPane(&populated, std::move(coverPtr), columns), paneBox);

    CHECK_FALSE(rendered.text.contains("Track Detail"));
    CHECK_FALSE(rendered.text.contains("Cover Art"));
    CHECK(boxColumns(artworkBox) == kCoverArtDefaultColumns);
    CHECK(boxRows(artworkBox) == kCoverArtRows);
  }

  TEST_CASE("Render - block and Kitty artwork claim the same cells")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const populated = fullyPopulatedRow();
    auto const optPng = std::optional{std::vector{std::byte{0x89}}};

    // The width is whatever the terminal measured, so parity has to hold across
    // the range coverArtColumns can produce, not just at the fallback.
    for (auto const coverColumns : {kMinimumCoverArtColumns, kCoverArtDefaultColumns, kMaximumCoverArtColumns})
    {
      CAPTURE(coverColumns);

      auto const columns = detailPaneColumns(textCatalog, 120, coverColumns);
      auto const optPreview = std::optional{solidPreview(coverColumns)};
      auto blockBox = ftxui::Box{};
      auto kittyBox = ftxui::Box{};
      auto paneBox = ftxui::Box{};

      renderBesideWorkspace(
        englishDetailPane(
          &populated,
          detailCoverArt(textCatalog, CoverArtDeliveryMode::Blocks, optPreview, std::nullopt, coverColumns, &blockBox),
          columns),
        paneBox);
      renderBesideWorkspace(
        englishDetailPane(
          &populated,
          detailCoverArt(textCatalog, CoverArtDeliveryMode::Kitty, std::nullopt, optPng, coverColumns, &kittyBox),
          columns),
        paneBox);

      CHECK(boxColumns(blockBox) == coverColumns);
      CHECK(blockBox.x_min == kittyBox.x_min);
      CHECK(blockBox.x_max == kittyBox.x_max);
      CHECK(blockBox.y_min == kittyBox.y_min);
      CHECK(blockBox.y_max == kittyBox.y_max);
    }
  }

  TEST_CASE("Render - artwork the loader has not published costs one line")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const columns = englishDetailPaneColumns(120);
    auto const populated = fullyPopulatedRow();
    auto artworkBox = ftxui::Box{.x_min = 1, .x_max = 24, .y_min = 1, .y_max = 12};
    auto paneBox = ftxui::Box{};
    auto coverPtr = detailCoverArt(
      textCatalog, CoverArtDeliveryMode::Kitty, std::nullopt, std::nullopt, kCoverArtDefaultColumns, &artworkBox);

    REQUIRE(coverPtr != nullptr);

    auto const rendered = renderBesideWorkspace(englishDetailPane(&populated, std::move(coverPtr), columns), paneBox);

    CHECK(rendered.text.contains("No cover art"));
    CHECK_FALSE(rendered.text.contains(kBlockArtworkGlyph));
    CHECK(artworkBox.x_max <= artworkBox.x_min);
    auto noCoverBox = ftxui::Box{};
    auto const noCover = renderBesideWorkspace(englishDetailPane(&populated, {}, columns), noCoverBox);
    auto const optTitle = findTextCells(rendered.screen, "Title");
    auto const optTitleWithoutCover = findTextCells(noCover.screen, "Title");
    REQUIRE(optTitle);
    REQUIRE(optTitleWithoutCover);
    // One fallback row and its separator replace the normal artwork reservation.
    CHECK(optTitle->y_min == optTitleWithoutCover->y_min + 2);
  }

  TEST_CASE("Render - artwork reserves a stable first page of metadata")
  {
    CHECK_FALSE(isDetailPaneShowingCoverArt(24));
    CHECK(isDetailPaneShowingCoverArt(25));
    CHECK_FALSE(isDetailPaneShowingCoverArt(24 - 2));
  }

  TEST_CASE("Render - Kitty paint state prevents redundant repaint and updates on change")
  {
    auto state = KittyPaintState{};
    auto const resourceId1 = ResourceId{101};
    auto const resourceId2 = ResourceId{202};
    auto const box1 = ftxui::Box{.x_min = 10, .x_max = 34, .y_min = 5, .y_max = 17};
    auto const box2 = ftxui::Box{.x_min = 12, .x_max = 36, .y_min = 6, .y_max = 18};
    auto const invalidBox = ftxui::Box{.x_min = 0, .x_max = 0, .y_min = 0, .y_max = 0};
    auto const negativeXBox = ftxui::Box{.x_min = -1, .x_max = 4, .y_min = 1, .y_max = 3};
    auto const negativeYBox = ftxui::Box{.x_min = 1, .x_max = 4, .y_min = -1, .y_max = 3};
    auto const optPngBytes =
      std::optional{std::vector{std::byte{0x89}, std::byte{0x50}, std::byte{0x4E}, std::byte{0x47}}};

    auto emitted = std::vector<std::string>{};
    auto const sink = [&emitted](std::string_view const s) { emitted.emplace_back(s); };

    CHECK(isValidBox(box1));
    CHECK_FALSE(isValidBox(invalidBox));
    CHECK_FALSE(isValidBox(negativeXBox));
    CHECK_FALSE(isValidBox(negativeYBox));
    CHECK(kittyCoverArtPaintEscape(negativeXBox, *optPngBytes).empty());
    CHECK(kittyCoverArtPaintEscape(negativeYBox, *optPngBytes).empty());
    CHECK(isSameBox(box1, box1));
    CHECK_FALSE(isSameBox(box1, box2));

    CHECK_FALSE(state.visible);
    CHECK(state.paintedCoverArtId == kInvalidResourceId);

    // A first paint is one operation, so it needs no synchronized update
    updateKittyCoverArt(state, resourceId1, box1, optPngBytes, sink);
    CHECK(state.visible);
    CHECK(state.paintedCoverArtId == resourceId1);
    CHECK(isSameBox(state.paintedCoverBox, box1));
    CHECK(isSameKittyImage(state, resourceId1, box1));
    REQUIRE(emitted.size() == 1);
    CHECK(emitted.front().starts_with("\033[s"));
    CHECK_FALSE(emitted.front().contains(kSynchronizedUpdateBegin));

    emitted.clear();
    updateKittyCoverArt(state, resourceId1, box1, optPngBytes, sink);
    CHECK(state.visible);
    CHECK(state.paintedCoverArtId == resourceId1);
    CHECK(isSameBox(state.paintedCoverBox, box1));
    CHECK(emitted.empty());

    // Changing the box replaces the image: one write, delete before draw, and
    // bracketed so a terminal honoring mode 2026 cannot render between them.
    emitted.clear();
    updateKittyCoverArt(state, resourceId1, box2, optPngBytes, sink);
    CHECK(state.visible);
    CHECK(state.paintedCoverArtId == resourceId1);
    CHECK(isSameBox(state.paintedCoverBox, box2));
    REQUIRE(emitted.size() == 1);
    checkBracketedReplacement(emitted.front());

    emitted.clear();
    updateKittyCoverArt(state, resourceId2, box2, optPngBytes, sink);
    CHECK(state.visible);
    CHECK(state.paintedCoverArtId == resourceId2);
    CHECK(isSameBox(state.paintedCoverBox, box2));
    REQUIRE(emitted.size() == 1);
    checkBracketedReplacement(emitted.front());

    // Removing the PNG clears state; a lone delete is already one operation
    emitted.clear();
    updateKittyCoverArt(state, resourceId2, box2, std::nullopt, sink);
    CHECK_FALSE(state.visible);
    CHECK(state.paintedCoverArtId == kInvalidResourceId);
    CHECK_FALSE(isValidBox(state.paintedCoverBox));
    REQUIRE(emitted.size() == 1);
    CHECK(emitted.front().starts_with("\033_Ga=d"));
    CHECK_FALSE(emitted.front().contains(kSynchronizedUpdateBegin));

    emitted.clear();
    updateKittyCoverArt(state, resourceId1, box1, optPngBytes, sink);
    CHECK(state.visible);
    emitted.clear();
    updateKittyCoverArt(state, resourceId1, invalidBox, optPngBytes, sink);
    CHECK_FALSE(state.visible);
    CHECK(state.paintedCoverArtId == kInvalidResourceId);
    REQUIRE(emitted.size() == 1);
    CHECK(emitted.front().starts_with("\033_Ga=d"));
  }

  TEST_CASE("Render - detail without a selection says so and shows nothing else")
  {
    auto const columns = englishDetailPaneColumns(120);
    auto paneBox = ftxui::Box{};
    auto const rendered = renderBesideWorkspace(englishDetailPane(nullptr,
                                                                  detailCoverArt(ao::test::englishMessageCatalog(),
                                                                                 CoverArtDeliveryMode::Blocks,
                                                                                 std::optional{solidPreview()},
                                                                                 std::nullopt,
                                                                                 kCoverArtDefaultColumns),
                                                                  columns),
                                                paneBox);

    CHECK(rendered.text.contains("No track selected"));
    CHECK_FALSE(rendered.text.contains("Title"));
    CHECK_FALSE(rendered.text.contains(kBlockArtworkGlyph));
  }

  TEST_CASE("Render - detail pane width holds in every supported locale")
  {
    constexpr std::int32_t kTerminalColumns = 120;

    for (auto const* const locale : {"de-DE", "es-ES", "fr-FR", "ja-JP", "zh-Hans-CN", "zh-Hant-TW", "qps-ploc"})
    {
      auto const textCatalog = ao::test::messageCatalog(locale);
      auto const columns = detailPaneColumns(textCatalog, kTerminalColumns / 2, kCoverArtDefaultColumns);
      auto const sparse = sparseRow();
      auto const populated = fullyPopulatedRow();
      auto sparseBox = ftxui::Box{};
      auto populatedBox = ftxui::Box{};

      renderBesideWorkspace(detailPane(textCatalog, &sparse, {}, columns), sparseBox, kTerminalColumns, 40);
      renderBesideWorkspace(detailPane(textCatalog, &populated, {}, columns), populatedBox, kTerminalColumns, 40);

      // A locale whose field names are long shortens them rather than spending
      // the workspace's width on naming fields.
      auto const cappedColumns = style::popupPanelColumnsForContent(
        kDetailLabelColumns + cellWidth(": ") + kDetailValueColumns, kTerminalColumns / 2);

      INFO("locale " << locale);
      CHECK(boxColumns(sparseBox) == columns);
      CHECK(boxColumns(populatedBox) == columns);
      CHECK(columns <= cappedColumns);
      CHECK(columns <= kTerminalColumns / 2);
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
    CHECK(rendered.screen.PixelAt(optListLabelBox->x_min, 4).dim);
    CHECK(rendered.screen.PixelAt(optViewLabelBox->x_min, 4).dim);
    CHECK(rendered.screen.PixelAt(optListValueBox->x_min, 4).foreground_color == ftxui::Color::Cyan);
    CHECK(rendered.screen.PixelAt(optViewValueBox->x_min, 4).foreground_color == ftxui::Color::Cyan);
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
    CHECK(rendered.screen.PixelAt(optListValueBox->x_min, optListValueBox->y_min).background_color ==
          ftxui::Color::Yellow);
    CHECK(rendered.screen.PixelAt(optListValueBox->x_max + 2, optListValueBox->y_min).foreground_color ==
          ftxui::Color::Default);
    CHECK(rendered.screen.PixelAt(optListValueBox->x_max + 2, optListValueBox->y_min).background_color ==
          ftxui::Color::Default);
    CHECK(rendered.screen.PixelAt(optViewValueBox->x_min, optViewValueBox->y_min).foreground_color ==
          ftxui::Color::Cyan);
    CHECK(rendered.screen.PixelAt(optViewValueBox->x_min, optViewValueBox->y_min).background_color ==
          ftxui::Color::Default);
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

  TEST_CASE("Render - expanded status bar advertises frequent workspace actions")
  {
    auto const shell = ShellInteractionModel{};
    auto const rendered = renderElement(statusBar(StatusBarViewState{.shell = &shell}), 140, 1);

    CHECK_FALSE(rendered.text.contains("Ready"));
    CHECK_FALSE(rendered.text.contains("3 / 8 tracks"));
    CHECK(lineIndexContaining(rendered.text, "/ Filter") == 0);
    CHECK(rendered.text.contains("/ Filter"));
    CHECK(rendered.text.contains(": command"));
    CHECK(rendered.text.contains("l lists"));
    CHECK(rendered.text.contains("p view"));
    CHECK(rendered.text.contains("d detail"));
    CHECK(rendered.text.contains("? help"));
    CHECK_FALSE(rendered.text.contains("n notif"));
    CHECK_FALSE(rendered.text.contains("a pipeline"));
    CHECK_FALSE(rendered.text.contains("o output"));
    CHECK_FALSE(rendered.text.contains("groups"));
    CHECK_FALSE(rendered.text.contains("Ctrl+L current"));
    CHECK_FALSE(rendered.text.contains("Q quit"));
    CHECK_FALSE(rendered.text.contains("C clear filter"));
    CHECK_FALSE(rendered.text.contains("Mode:"));
    CHECK_FALSE(rendered.text.contains("Filter:"));
    CHECK_FALSE(rendered.text.contains("view:"));

    auto const optShortcutBox = findTextCells(rendered.screen, "/ Filter");
    REQUIRE(optShortcutBox);
    CHECK(optShortcutBox->x_min > 0);
    CHECK_FALSE(rendered.text.contains("│"));

    auto const shortcutPixel = rendered.screen.PixelAt(optShortcutBox->x_min, optShortcutBox->y_min);
    CHECK(shortcutPixel.foreground_color == ftxui::Color::Cyan);
    CHECK(shortcutPixel.bold);
  }

  TEST_CASE("Render - compact status bar keeps input, Settings, and help entry points")
  {
    auto const shell = ShellInteractionModel{};
    auto const rendered = renderElement(statusBar(StatusBarViewState{.terminalColumns = 80, .shell = &shell}), 80, 1);

    CHECK_FALSE(rendered.text.contains("Ready"));
    CHECK_FALSE(rendered.text.contains("3 / 8 tracks"));
    CHECK(lineIndexContaining(rendered.text, "/ Filter") == 0);
    CHECK(rendered.text.contains(": command"));
    CHECK(rendered.text.contains("? help"));
    CHECK(rendered.text.contains("l lists"));
    CHECK_FALSE(rendered.text.contains("v view"));
    CHECK_FALSE(rendered.text.contains("d detail"));
    CHECK_FALSE(rendered.text.contains("Q quit"));
  }

  TEST_CASE("Render - Settings and help survive long workspace text in narrow terminals")
  {
    for (auto const* locale : {"en", "de", "zh-Hans"})
    {
      auto const catalog = ao::test::messageCatalog(locale);

      for (auto const columns : {36, 80, 140})
      {
        INFO(locale);
        INFO(columns);
        auto box = ftxui::Box{};
        auto const activity = uimodel::ActivityStatusViewState{
          .compact = {.kind = uimodel::ActivityStatusKind::Warning, .text = std::string(200, 'w')},
        };
        auto const rendered = renderElement(statusBar(catalog,
                                                      StatusBarViewState{
                                                        .activityStatus = &activity,
                                                        .terminalColumns = columns,
                                                        .filterDraft = std::string(200, 'f'),
                                                        .settingsButtonBox = &box,
                                                      },
                                                      defaultKeymapPlan()),
                                            columns,
                                            1);
        CHECK(rendered.text.contains(i18n::requiredText(catalog, i18n::MessageId::SettingsTitle)));
        CHECK(rendered.text.contains(i18n::requiredText(catalog, i18n::MessageId::TuiShellStatusHelp)));
        REQUIRE(hasHitArea(box));
        CHECK(box.x_min >= 0);
        CHECK(box.x_max < columns);
      }
    }
  }

  TEST_CASE("Render - Settings hints follow rebinding and hidden entry clears its hit box")
  {
    auto shell = ShellInteractionModel{};
    auto box = ftxui::Box{};
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.shell.openSettings", {"F12"}}});
    auto plan = KeymapPlan{model};
    auto const state = StatusBarViewState{.terminalColumns = 80, .shell = &shell, .settingsButtonBox = &box};
    auto rendered = renderElement(statusBar(state, plan), 80, 1);
    CHECK(rendered.text.contains("F12 Settings"));
    auto const help = renderElement(helpPane(ao::test::englishMessageCatalog(), plan, 120), 120, 80).text;
    CHECK(help.contains("F12"));
    CHECK_FALSE(help.contains(":settings"));
    CHECK(help.contains("Settings"));
    model.applyOverrides({{"tui.shell.openSettings", {}}});
    plan = KeymapPlan{model};
    rendered = renderElement(statusBar(state, plan), 80, 1);
    CHECK(rendered.text.contains("Settings"));
    CHECK_FALSE(rendered.text.contains("F12"));
    REQUIRE(hasHitArea(box));
    shell.beginInput(ShellInputMode::QuickFilter);
    rendered = renderElement(statusBar(state, plan), 80, 1);
    CHECK_FALSE(hasHitArea(box));
    shell.closeInput();
    rendered = renderElement(statusBar(state, plan), 80, 1);
    REQUIRE(hasHitArea(box));
    shell.openOverlay(Overlay::Help);
    rendered = renderElement(statusBar(state, plan), 80, 1);
    CHECK_FALSE(hasHitArea(box));
  }

  TEST_CASE("Render - status bar shows filter only when applied")
  {
    auto const shell = ShellInteractionModel{};
    auto const rendered = renderText(statusBar(StatusBarViewState{.filterDraft = "Aimer", .shell = &shell}), 140);

    CHECK(rendered.contains("F Aimer"));
    CHECK(rendered.contains("C clear filter"));
    CHECK_FALSE(rendered.contains("/ Filter"));
    CHECK_FALSE(rendered.contains("Filter:"));
  }

  TEST_CASE("Render - an applied filter remains visible when its entry shortcut is unbound")
  {
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.library.editQuickFilter", {}}});
    auto const plan = KeymapPlan{model};
    auto const shell = ShellInteractionModel{};
    auto const rendered = renderText(statusBar(StatusBarViewState{.filterDraft = "Aimer", .shell = &shell}, plan), 140);

    CHECK(rendered.contains("Filter Aimer"));
    CHECK_FALSE(rendered.contains("F Aimer"));
  }

  TEST_CASE("Render - overlay status retains activity without repeating panel chrome")
  {
    struct Case final
    {
      Overlay overlay = Overlay::None;
      std::string_view label{};
      std::string_view hint{};
    };

    auto const cases = std::vector<Case>{
      {.overlay = Overlay::QualityPanel, .label = "Pipeline", .hint = "Esc close"},
      {.overlay = Overlay::OutputDevices, .label = "Output", .hint = "Enter select  Esc close"},
      {.overlay = Overlay::PresentationPanel, .label = "Views", .hint = "Enter select  Esc close"},
      {.overlay = Overlay::Notifications, .label = "Notifications", .hint = "Esc close"},
      {.overlay = Overlay::Help, .label = "Help", .hint = "Esc close"},
      {.overlay = Overlay::ListChooser, .label = "Lists", .hint = "L sidebar  Enter open  Esc close"},
    };
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .dismissible = true,
        },
    };

    for (auto const& item : cases)
    {
      auto shell = ShellInteractionModel{};
      shell.openOverlay(item.overlay);

      auto const rendered = renderText(statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell}));

      CHECK(rendered.contains("Partial import"));
      CHECK_FALSE(rendered.contains(item.label));
      CHECK_FALSE(rendered.contains(item.hint));
      CHECK_FALSE(rendered.contains("/ command"));
    }
  }

  TEST_CASE("Render - overlay activity leaves empty status cells non-interactive")
  {
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .hasDetails = true,
        },
    };

    for (auto const overlay : {Overlay::QualityPanel, Overlay::Help, Overlay::Notifications})
    {
      auto shell = ShellInteractionModel{};
      shell.openOverlay(overlay);

      for (std::int32_t const columns : {48, 100, 180})
      {
        auto hitRegions = HitRegions{};
        auto const rendered = renderElement(statusBar(StatusBarViewState{
                                              .activityStatus = &activity,
                                              .terminalColumns = columns,
                                              .shell = &shell,
                                              .activityStatusBox = &hitRegions.activityStatusBox,
                                            }),
                                            columns,
                                            1);
        CAPTURE(overlay, columns);
        CHECK(rendered.text.contains("Partial import"));
        CHECK(hasHitArea(hitRegions.activityStatusBox));
        CHECK(hitRegions.activityStatusBox.x_max < columns - 1);
        CHECK(hitRegions.hitTestButton(1, 0, {.isOverlayActive = true}).hoveredButton == HoveredButton::ActivityStatus);
        CHECK(hitRegions.hitTestButton(columns - 1, 0, {.isOverlayActive = true}).hoveredButton == HoveredButton::None);
      }
    }
  }

  TEST_CASE("Render - audio pipeline interaction hint appears once with the status row")
  {
    struct LocaleCase final
    {
      std::string_view locale;
      std::string_view hint;
    };
    auto const cases = std::to_array<LocaleCase>({
      {.locale = "en", .hint = "Esc close"},
      {.locale = "zh-Hans", .hint = "Esc 关闭"},
      {.locale = "fr", .hint = "Esc fermer"},
    });
    auto const& keymapPlan = defaultKeymapPlan();
    auto shell = ShellInteractionModel{};
    shell.openOverlay(Overlay::QualityPanel);
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .dismissible = true,
        },
    };

    for (auto const& item : cases)
    {
      auto const textCatalog = ao::test::messageCatalog(item.locale);

      for (std::int32_t const columns : {100, 48})
      {
        auto const rendered = renderElement(
          ftxui::vbox({
            qualityPanel(textCatalog, rt::PlaybackTransportSnapshot{}, keymapPlan, columns).elementPtr,
            statusBar(textCatalog,
                      StatusBarViewState{.activityStatus = &activity, .terminalColumns = columns, .shell = &shell},
                      keymapPlan),
          }),
          columns,
          20);
        CAPTURE(item.locale, columns);
        INFO(rendered.text);
        REQUIRE(rendered.text.contains(item.hint));
        CHECK(rendered.text.find(item.hint) == rendered.text.rfind(item.hint));
        CHECK(rendered.text.contains("Partial import"));
      }
    }
  }

  TEST_CASE("Render - notification hints keep each shortcut with its action and show close once")
  {
    auto shell = ShellInteractionModel{};
    shell.openOverlay(Overlay::Notifications);
    auto const& keymapPlan = defaultKeymapPlan();

    for (auto const& locale : i18n::availableCatalogLocales())
    {
      auto const textCatalog = ao::test::messageCatalog(locale.tag);
      auto const closeHint = notificationHints(textCatalog, "none");

      for (auto const hasActivity : {false, true})
      {
        auto activity = uimodel::ActivityStatusViewState{};

        if (hasActivity)
        {
          activity.compact = uimodel::ActivityCompactState{
            .kind = uimodel::ActivityStatusKind::Warning,
            .text = "Partial import",
            .dismissible = true,
          };
        }

        auto const footer = hasActivity ? notificationHints(textCatalog, "compact") : closeHint;

        for (std::int32_t const columns : {30, 48, 51, 100})
        {
          auto panel = NotificationCenterPanel{};
          auto const panelColumns =
            notificationCenterPanelColumns(textCatalog, activity, columns - kAnchoredOverlayHaloColumns);
          auto const rendered = renderElement(
            ftxui::vbox({
              panel.render(textCatalog, activity, panelColumns),
              statusBar(textCatalog,
                        StatusBarViewState{.activityStatus = &activity, .terminalColumns = columns, .shell = &shell},
                        keymapPlan),
            }),
            columns,
            20);
          CAPTURE(locale.tag, columns, hasActivity);
          INFO(rendered.text);

          checkNotificationHints(rendered.text, footer);

          if (columns == 100)
          {
            CHECK(rendered.text.contains(footer));
          }

          CHECK(rendered.text.find(closeHint) == rendered.text.rfind(closeHint));
          CHECK(rendered.text.contains("Partial import") == hasActivity);
        }
      }
    }
  }

  TEST_CASE("Render - narrow notification panels keep their body height when the highlighted detail scrolls away")
  {
    auto state = uimodel::ActivityStatusViewState{};
    state.detail.items = {
      {.id = rt::NotificationId{2}, .message = "Target", .dismissible = true},
      {.id = rt::NotificationId{1}, .message = "First\nSecond\nThird\nFourth\nFifth\nSixth\nLast"},
    };

    for (auto const& locale : i18n::availableCatalogLocales())
    {
      CAPTURE(locale.tag);
      auto const catalog = ao::test::messageCatalog(locale.tag);
      auto panel = NotificationCenterPanel{};
      auto const render = [&] { return renderElement(panel.render(catalog, state, 30), 30, 9); };
      auto const focused = render();
      INFO(focused.text);
      auto const optRow = findTextCells(focused.screen, "Target");
      REQUIRE(optRow);
      checkInteractiveSurface(focused.screen.PixelAt(optRow->x_min, optRow->y_min));
      auto const bodyRows = boxRows(panel.viewport());
      checkNotificationHints(focused.text, notificationHints(catalog, "detail"));

      panel.scroll(1);
      auto const scrolled = render();
      INFO(scrolled.text);
      CHECK_FALSE(scrolled.text.contains("Target"));
      CHECK_FALSE(scrolled.text.contains("x "));
      checkNotificationHints(scrolled.text, notificationHints(catalog, "offscreen"));
      CHECK(boxRows(panel.viewport()) == bodyRows);
    }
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
          lineIndexContaining(help, i18n::requiredText(textCatalog, i18n::MessageId::TuiShellDetailEditQuickFilter)));
    REQUIRE(help.contains("F9"));
    CHECK(lineIndexContaining(help, "F9") ==
          lineIndexContaining(help, i18n::requiredText(textCatalog, i18n::MessageId::PlaybackActionToggleMute)));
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
    auto const checkCommands = [&](std::string_view rendered, i18n::MessageId quickFilter)
    {
      auto const edit = i18n::requiredText(catalog, i18n::MessageId::TuiShellDetailEditQuickFilter);
      REQUIRE(rendered.contains(":filter <text>"));
      CHECK(lineIndexContaining(rendered, ":filter <text>") ==
            lineIndexContaining(rendered, i18n::requiredText(catalog, quickFilter)));
      CHECK(std::ranges::any_of(std::views::split(rendered, '\n'),
                                [&](auto row)
                                {
                                  auto const line = std::string_view{row};
                                  return line.contains(edit) && line.contains(":filter") && !line.contains("<text>");
                                }));
    };
    auto const help = renderElement(helpPane(catalog, plan, 120), 120, 80).text;
    checkCommands(help, i18n::MessageId::TuiShellHelpQuickFilter);

    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "fil"});
    shell.updateCommandCompletion(completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}));
    auto const palette = renderElement(commandPalettePanel(catalog, shell, plan, 72), 72, 12).text;
    checkCommands(palette, i18n::MessageId::TuiShellDetailQuickFilter);
  }

  TEST_CASE("Render - Help and the palette show the mute command when another action owns Shift+M")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"track.orderMoveToBottom", {"Shift+M"}}});
    auto const plan = KeymapPlan{model};
    auto const label = i18n::requiredText(catalog, i18n::MessageId::PlaybackActionToggleMute);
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
      {"tui.library.playSelection", {}},
    });
    auto const plan = KeymapPlan{model};
    auto const rendered = renderElement(helpPane(ao::test::englishMessageCatalog(), plan, 120), 120, 80).text;

    CHECK(rendered.contains("previous / next group"));
    CHECK_FALSE(rendered.contains("{ / }"));
    CHECK(rendered.contains(":play :pause :stop"));
    CHECK(rendered.contains("playback"));
    CHECK_FALSE(rendered.contains("Enter / Space / s"));
    CHECK(textColumn(rendered, "previous / next group") == textColumn(rendered, "playback"));
  }

  TEST_CASE("Render - status slot shows activity compact state")
  {
    auto const shell = ShellInteractionModel{};
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .dismissible = true,
          .hasDetails = true,
        },
    };
    auto activityBox = ftxui::Box{};

    auto const rendered = renderElement(
      statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell, .activityStatusBox = &activityBox}),
      180,
      1);

    CHECK(rendered.text.contains("warn"));
    CHECK(rendered.text.contains("Partial import"));
    CHECK_FALSE(rendered.text.contains("Ready"));
    CHECK(activityBox.x_min == 0);
    CHECK(activityBox.y_min == 0);
  }

  TEST_CASE("Render - activity progress rail rejects non-positive widths")
  {
    CHECK(activityProgressRail(0.5, 4) == "[==--]");
    CHECK(activityProgressRail(0.5, 0).empty());
    CHECK(activityProgressRail(0.5, -1).empty());
  }

  TEST_CASE("Render - idle status bar clears stale activity hit box")
  {
    auto const shell = ShellInteractionModel{};
    auto activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Info,
          .text = "Ready",
          .dismissible = true,
        },
    };
    auto activityBox = ftxui::Box{};

    renderElement(
      statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell, .activityStatusBox = &activityBox}),
      180,
      1);
    REQUIRE(hasHitArea(activityBox));

    activity = uimodel::ActivityStatusViewState{};
    renderElement(
      statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell, .activityStatusBox = &activityBox}),
      180,
      1);

    CHECK_FALSE(hasHitArea(activityBox));
  }

  TEST_CASE("Render - hovered status slot uses a readable interactive surface")
  {
    auto const shell = ShellInteractionModel{};
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .dismissible = true,
          .hasDetails = true,
        },
    };

    auto const rendered = renderElement(
      statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell, .activityStatusHovered = true}),
      180,
      1);

    auto const optWarnBox = findTextCells(rendered.screen, "warn");
    REQUIRE(optWarnBox);
    auto const pixel = rendered.screen.PixelAt(optWarnBox->x_min, optWarnBox->y_min);
    checkInteractiveSurface(pixel);
  }

  TEST_CASE("Render - notification focus skips pinned rows and updates the hide hint")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const state = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Error,
          .text = "Scan failed: " + std::string(60, 'a'),
          .dismissible = true,
          .hasDetails = true,
        },
      .detail =
        uimodel::ActivityDetailState{
          .items =
            {
              uimodel::ActivityDetailItem{.id = rt::NotificationId{8}, .message = "Scan in progress"},
              uimodel::ActivityDetailItem{
                .id = rt::NotificationId{9},
                .severity = rt::NotificationSeverity::Error,
                .message = "Permission denied",
                .dismissible = true,
              },
            },
        },
    };
    auto panel = NotificationCenterPanel{};
    auto const compact = renderElement(panel.render(textCatalog, state, 64), 64, 12);
    CHECK(compact.text.contains("Notifications"));
    CHECK(compact.text.contains("error Scan failed"));
    CHECK(compact.text.contains(" …"));
    CHECK(compact.text.contains("Scan in progress"));
    auto const compactHints = notificationHints(textCatalog, "compact");
    auto const detailHints = notificationHints(textCatalog, "detail");
    CHECK(compact.text.contains(compactHints));
    CHECK_FALSE(compact.text.contains(detailHints));
    auto const optCompact = findTextCells(compact.screen, "Scan failed");
    REQUIRE(optCompact);
    checkInteractiveSurface(compact.screen.PixelAt(optCompact->x_min, optCompact->y_min));

    panel.moveFocus(1);
    auto const detail = renderElement(panel.render(textCatalog, state, 64), 64, 12);
    CHECK(detail.text.contains(detailHints));
    CHECK_FALSE(detail.text.contains(compactHints));
    auto const optDetail = findTextCells(detail.screen, "Permission denied");
    REQUIRE(optDetail);
    checkInteractiveSurface(detail.screen.PixelAt(optDetail->x_min, optDetail->y_min));
    checkDefaultSurface(compact.screen.PixelAt(optDetail->x_min, optDetail->y_min));
    REQUIRE(detail.text.contains("error Permission denied"));
    CHECK(textColumn(detail.text, "error Permission denied") == textColumn(detail.text, "info Scan in progress"));

    panel.moveFocus(-1);
    CHECK(renderText(panel.render(textCatalog, state, 64), 64).contains(compactHints));
  }

  TEST_CASE("Render - notification center wraps a long message beside its row chrome")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const message = std::string{i18n::requiredText(textCatalog, i18n::MessageId::TuiConfigNewerSettings)};
    auto const state = uimodel::ActivityStatusViewState{
      .detail =
        uimodel::ActivityDetailState{
          .items =
            {
              uimodel::ActivityDetailItem{
                .id = rt::NotificationId{3},
                .severity = rt::NotificationSeverity::Warning,
                .message = message,
                .dismissible = true,
              },
            },
        },
    };
    auto panel = NotificationCenterPanel{};
    auto const columns = GENERATE(std::int32_t{80}, std::int32_t{40});
    auto const panelColumns = notificationCenterPanelColumns(textCatalog, state, columns);
    auto const rendered = renderElement(panel.render(textCatalog, state, panelColumns), columns, 24);

    INFO(rendered.text);

    for (auto const word : std::views::split(std::string_view{message}, ' '))
    {
      CHECK(rendered.text.contains(std::string_view{word.begin(), word.end()}));
    }

    auto const startLine = lineIndexContaining(rendered.text, "Settings");
    REQUIRE(startLine >= 0);
    CHECK(startLine < lineIndexContaining(rendered.text, "them."));
  }

  TEST_CASE("Render - anchored notification popover keeps its body readable within the terminal")
  {
    auto panel = NotificationCenterPanel{};
    auto state = uimodel::ActivityStatusViewState{};
    auto regions = HitRegions{};
    auto const render = [&](std::int32_t columns, std::int32_t rows)
    {
      regions.activityStatusBox = {.x_min = 0, .x_max = columns - 1, .y_min = rows - 1, .y_max = rows - 1};
      auto overlayPtr =
        panel.renderPopover(ao::test::englishMessageCatalog(), state, regions, {.columns = columns, .rows = rows});
      return renderElement(std::move(overlayPtr), columns, rows);
    };

    SECTION("the summary takes one line and End reaches the final scan diagnostic")
    {
      auto const message =
        std::string{"Scan finished\na.cue: No matching audio\nb.cue: No matching audio\nc.cue: No matching audio"};
      state.compact = {
        .kind = uimodel::ActivityStatusKind::Warning,
        .text = message,
        .dismissible = true,
        .hasDetails = true,
      };
      state.detail.items = {
        {
          .id = rt::NotificationId{1},
          .severity = rt::NotificationSeverity::Warning,
          .message = message,
          .dismissible = true,
        },
      };
      auto const initial = render(70, 18);
      INFO(initial.text);
      REQUIRE(initial.text.contains("warn Scan finished"));
      CHECK(initial.text.contains("c.cue: No matching audio"));

      state.detail.items.insert(
        state.detail.items.begin(), {.id = rt::NotificationId{2}, .message = "One\nTwo\nThree\nFour"});
      REQUIRE_FALSE(render(70, 18).text.contains("c.cue:"));
      panel.scroll(std::numeric_limits<std::int32_t>::max());
      auto const last = render(70, 18);
      INFO(last.text);
      REQUIRE(last.text.contains("b.cue: No matching audio"));
      CHECK(lineIndexContaining(last.text, "c.cue: No matching audio") ==
            lineIndexContaining(last.text, "b.cue: No matching audio") + 1);
    }

    SECTION("library progress has one complete rail and single-line labels")
    {
      state.compact = {
        .kind = uimodel::ActivityStatusKind::Processing,
        .text = "Importing: Library",
        .optProgressFraction = 0.5,
      };
      state.detail.optLibraryTask =
        uimodel::ActivityTaskDetail{.message = "Importing: Library", .progressFraction = 0.5};
      auto const progress = render(100, 18);
      INFO(progress.text);
      CHECK(progress.text.contains("work Importing: Library"));
      CHECK(progress.text.contains("[=====-----]"));
      CHECK(progress.text.find('[') == progress.text.rfind('['));

      state.detail.optLibraryTask->message = "Importing: My\nLibrary";
      auto const multiline = render(100, 18);
      INFO(multiline.text);
      CHECK(multiline.text.contains("Importing: My Library"));
      CHECK(multiline.text.contains("[=====-----]"));
    }

    SECTION("a short terminal keeps the close hint and scrollable body")
    {
      state.detail.items = {
        {.id = rt::NotificationId{2}, .message = "First", .dismissible = true},
        {.id = rt::NotificationId{1}, .message = "Two\nThree\nFour\nLast"},
      };
      auto const initial = render(20, 8);
      INFO(initial.text);
      CHECK(initial.text.contains("First"));
      CHECK(initial.text.contains("Esc close"));
      panel.scroll(std::numeric_limits<std::int32_t>::max());
      auto const last = render(20, 8);
      INFO(last.text);
      CHECK(last.text.contains("Last"));
      CHECK(last.text.contains("Esc close"));
      CHECK_FALSE(last.text.contains("x hide"));
    }
  }

  TEST_CASE("Render - notification focus replacement respects pending navigation and manual scrolling")
  {
    auto state = uimodel::ActivityStatusViewState{};
    state.detail.items = {
      {.id = rt::NotificationId{4}, .message = "First", .dismissible = true},
      {.id = rt::NotificationId{3}, .message = "One\nTwo\nThree\nFour\nFive\nSix"},
      {.id = rt::NotificationId{2}, .message = "Pending", .dismissible = true},
      {.id = rt::NotificationId{1}, .message = "Next", .dismissible = true},
    };
    auto panel = NotificationCenterPanel{};
    auto const render = [&]
    { return renderElement(panel.render(ao::test::englishMessageCatalog(), state, 64), 64, 8); };
    REQUIRE_FALSE(render().text.contains("Pending"));
    panel.moveFocus(1);
    state.detail.items[2].dismissible = false;

    SECTION("a pending reveal follows the surviving neighbor")
    {
      auto const replaced = render();
      auto const optNext = findTextCells(replaced.screen, "Next");
      REQUIRE(optNext);
      checkInteractiveSurface(replaced.screen.PixelAt(optNext->x_min, optNext->y_min));
    }

    SECTION("explicit scrolling cancels the pending reveal")
    {
      panel.scroll(1);
      auto const scrolled = render();
      CHECK(scrolled.text.contains("One"));
      CHECK_FALSE(scrolled.text.contains("Next"));
      CHECK_FALSE(scrolled.text.contains("x hide"));
    }
  }

  TEST_CASE("Render - notification center scrolls wrapped lines and reveals the last focused row above the footer")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const message = "Start " + std::string(270, 'a') + " Middle " + std::string(270, 'b') + " End";
    auto const state = uimodel::ActivityStatusViewState{
      .detail =
        {
          .items =
            {
              {.id = rt::NotificationId{1}, .message = message, .dismissible = true},
              {.id = rt::NotificationId{2}, .message = "Last notification", .dismissible = true},
            },
        },
    };
    auto panel = NotificationCenterPanel{};
    auto const render = [&] { return renderElement(panel.render(textCatalog, state, 64), 64, 8); };
    auto const initial = render();
    REQUIRE(initial.text.contains("Start"));
    REQUIRE_FALSE(initial.text.contains("Middle"));
    REQUIRE_FALSE(initial.text.contains("Last notification"));
    CHECK(initial.text.contains("Esc close"));

    panel.scroll(4);
    auto const scrolled = render();
    CHECK_FALSE(scrolled.text.contains("Start"));
    CHECK(scrolled.text.contains("Middle"));
    CHECK_FALSE(scrolled.text.contains("End"));
    CHECK(scrolled.text.contains("Esc close"));

    panel.moveFocus(1);
    auto const last = render();
    auto const optLast = findTextCells(last.screen, "Last notification");
    REQUIRE(optLast);
    checkInteractiveSurface(last.screen.PixelAt(optLast->x_min, optLast->y_min));
    CHECK(last.text.contains("x hide row"));
    CHECK(lineIndexContaining(last.text, "Esc close") > optLast->y_min);
  }

  TEST_CASE("Render - notification focus follows surviving neighbors across multiple removals")
  {
    auto state = uimodel::ActivityStatusViewState{};
    auto& items = state.detail.items;

    for (std::uint64_t id = 8; id > 0; --id)
    {
      items.push_back({.id = rt::NotificationId{id}, .message = std::format("Notice {}", id), .dismissible = true});
    }

    auto panel = NotificationCenterPanel{};
    auto const checkFocus = [&](std::string_view message)
    {
      auto const rendered = renderElement(panel.render(ao::test::englishMessageCatalog(), state, 64), 64, 12);
      auto const optRow = findTextCells(rendered.screen, message);
      REQUIRE(optRow);
      checkInteractiveSurface(rendered.screen.PixelAt(optRow->x_min, optRow->y_min));
    };
    checkFocus("Notice 8");
    panel.moveFocus(1);
    checkFocus("Notice 7");
    items.erase(items.begin() + 1, items.begin() + 4);
    checkFocus("Notice 4");
    items.erase(items.begin() + 1, items.end());
    checkFocus("Notice 8");
  }

  TEST_CASE("Render - notification focus defaults to the first clearable replacement with or without an empty frame")
  {
    auto const emptyFrame = GENERATE(false, true);
    CAPTURE(emptyFrame);
    auto panel = NotificationCenterPanel{};
    auto state = uimodel::ActivityStatusViewState{};
    auto const render = [&]
    { return renderElement(panel.render(ao::test::englishMessageCatalog(), state, 64), 64, 12); };
    state.detail.items = {{.id = rt::NotificationId{1}, .message = "Original", .dismissible = true}};
    REQUIRE(render().text.contains("x hide row"));

    if (emptyFrame)
    {
      state.detail.items.clear();
      REQUIRE_FALSE(render().text.contains("x hide"));
    }

    state.detail.items = {
      {.id = rt::NotificationId{4}, .message = "Pinned"},
      {.id = rt::NotificationId{3}, .message = "Replacement", .dismissible = true},
      {.id = rt::NotificationId{2}, .message = "Other", .dismissible = true},
    };

    for (std::int32_t frame = 0; frame < 2; ++frame)
    {
      CAPTURE(frame);
      auto const rendered = render();
      auto const optRow = findTextCells(rendered.screen, "Replacement");
      REQUIRE(optRow);
      checkInteractiveSurface(rendered.screen.PixelAt(optRow->x_min, optRow->y_min));
      CHECK(rendered.text.contains("x hide row"));
    }
  }

  TEST_CASE("Render - scrolling past the last target keeps a pinned message anchored across insertions")
  {
    auto state = uimodel::ActivityStatusViewState{};
    state.detail.items = {
      {.id = rt::NotificationId{2}, .message = "Dismissible", .dismissible = true},
      {.id = rt::NotificationId{1}, .message = "First\nSecond\nThird\nFourth\nFifth\nSixth\nLast"},
    };
    auto panel = NotificationCenterPanel{};
    auto const render = [&]
    { return renderElement(panel.render(ao::test::englishMessageCatalog(), state, 64), 64, 8); };
    REQUIRE(render().text.contains("Dismissible"));
    panel.moveFocus(1);
    auto const first = render();
    CHECK_FALSE(first.text.contains("Dismissible"));
    CHECK(first.text.contains("j/k"));
    CHECK_FALSE(first.text.contains("x hide"));
    panel.moveFocus(1);
    auto const second = render();
    REQUIRE_FALSE(second.text.contains("First"));
    REQUIRE(second.text.contains("Second"));
    state.detail.items.insert(
      state.detail.items.begin(), {.id = rt::NotificationId{3}, .message = "Inserted", .dismissible = true});
    CHECK(render().text == second.text);
    panel.moveFocus(-1);
    CHECK(render().text.contains("Inserted"));
  }

  TEST_CASE("Render - notification center width includes complete row chrome")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();

    SECTION("library task progress rail")
    {
      auto const message = std::string(64, 't');
      auto const state = uimodel::ActivityStatusViewState{
        .detail =
          uimodel::ActivityDetailState{
            .optLibraryTask = uimodel::ActivityTaskDetail{.message = message, .progressFraction = 0.5},
          },
      };
      CHECK(notificationCenterPanelColumns(textCatalog, state, 0) == 81);
    }

    SECTION("dismissible notification severity and affordance")
    {
      auto const message = std::string(64, 'n');
      auto const state = uimodel::ActivityStatusViewState{
        .detail =
          uimodel::ActivityDetailState{
            .items =
              {
                uimodel::ActivityDetailItem{
                  .severity = rt::NotificationSeverity::Error,
                  .message = message,
                  .dismissible = true,
                },
              },
          },
      };
      CHECK(notificationCenterPanelColumns(textCatalog, state, 0) == 76);
    }
  }

  TEST_CASE("Render - text input leaves bottom status bar in workspace layout")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "view albums"});

    auto const rendered = renderText(statusBar(StatusBarViewState{.terminalColumns = 100, .shell = &shell}));

    CHECK_FALSE(rendered.contains("Command"));
    CHECK_FALSE(rendered.contains(":view albums"));
    CHECK_FALSE(rendered.contains("Tab complete"));
    CHECK(rendered.contains("/ Filter"));
    CHECK(rendered.contains(": command"));
  }

  TEST_CASE("Render - command palette keeps ratio-sized dimensions stable across completion content")
  {
    auto const wideColumns = commandPalettePanelColumns(180);
    CHECK(commandPalettePanelColumns(0) == 72);
    CHECK(wideColumns == 72);
    CHECK(commandPalettePanelColumns(100) == 56);
    CHECK(commandPalettePanelColumns(40) == 40);
    CHECK(commandPalettePanelRows(0) == 18);
    CHECK(commandPalettePanelRows(30) == 12);
    CHECK(commandPalettePanelRows(50) == 18);
    CHECK(commandPalettePanelRows(80) == 20);
    CHECK(commandPalettePanelRows(8) == 8);

    auto emptyBox = ftxui::Box{};
    auto const emptyShell = ShellInteractionModel{};
    std::ignore = renderBesideWorkspace(commandPalettePanel(emptyShell, wideColumns), emptyBox, 180);

    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "a"});
    auto result = CommandCompletionResult{.replaceEnd = 1};
    result.items.push_back({
      .completion =
        {
          .displayText = "a very long completion label that should not resize the panel",
          .insertText = "a very long completion label that should not resize the panel",
          .detail =
            rt::CompletionDetail::makeResolvedText("a long detail that should also stay inside the fixed ratio frame"),
        },
    });
    shell.updateCommandCompletion({.optResult = std::move(result)});

    auto populatedBox = ftxui::Box{};
    auto const rendered = renderBesideWorkspace(commandPalettePanel(shell, wideColumns), populatedBox, 180);

    CHECK(boxColumns(emptyBox) == wideColumns);
    CHECK(boxColumns(populatedBox) == wideColumns);
    CHECK(rendered.text.contains("a very long completion label"));
  }

  TEST_CASE("Render - command palette keeps selected completion visible in constrained height")
  {
    auto shell = ShellInteractionModel{};
    auto result = CommandCompletionResult{.replaceEnd = 1};

    for (std::int32_t index = 0; index < 8; ++index)
    {
      auto const value = std::format("Option {}", index);
      result.items.push_back({
        .completion =
          {
            .displayText = value,
            .insertText = value,
            .detail = rt::CompletionDetail::makeResolvedText("item"),
          },
      });
    }

    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "o"});
    shell.updateCommandCompletion({.optResult = std::move(result)});

    for (std::int32_t index = 0; index < 7; ++index)
    {
      REQUIRE(shell.tryMoveCommandCompletion(1));
    }

    auto const rendered =
      renderElement(commandPalettePanel(shell, 48) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, 12), 48, 12);

    CHECK(rendered.text.contains("Option 7"));
    CHECK(rendered.text.contains("Tab complete"));
  }

  TEST_CASE("Render - Quick Filter moves input to the status bar and keeps completions in its popup")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter);
    REQUIRE(shell.tryEditInput(ftxui::Event::Character("A")));
    auto result = CommandCompletionResult{.replaceEnd = 1};
    result.items.push_back({
      .completion =
        {
          .displayText = "Aimer",
          .insertText = "Aimer",
          .detail = rt::CompletionDetail::makeResolvedText("artist"),
        },
    });
    shell.updateCommandCompletion({.optResult = std::move(result), .source = CommandCompletionSource::Quick});

    auto const status = renderText(statusBar(StatusBarViewState{.shell = &shell}));
    auto const popup = renderText(quickFilterCompletionPanel(shell));

    CHECK(status.contains("/ A "));
    CHECK_FALSE(status.contains("/ Filter"));
    CHECK_FALSE(status.contains(": command"));
    CHECK(popup.contains("Quick Filter"));
    CHECK(popup.contains("Aimer"));
    CHECK(popup.contains("Enter accept"));
    CHECK(popup.contains("Esc keep typed"));
  }

  TEST_CASE("Render - an incomplete empty Quick result never claims a definitive miss")
  {
    auto shell = ShellInteractionModel{};
    auto response = CommandCompletionResponse{.source = CommandCompletionSource::Quick};

    SECTION("Pending preparation")
    {
      response.status = rt::CompletionStatus::pending();
    }

    SECTION("Alias preparation failed")
    {
      response.status = rt::CompletionStatus::aliasFailed(Error::Code::InitFailed);
    }

    shell.beginInput(ShellInputMode::QuickFilter);
    REQUIRE(shell.tryEditInput(ftxui::Event::Character("zhou")));
    shell.updateCommandCompletion(response);
    auto const popup = renderText(quickFilterCompletionPanel(shell));
    CHECK_FALSE(popup.contains("No suggestions"));
    CHECK(popup.contains("Enter apply text"));

    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "filter zhou"});
    shell.updateCommandCompletion(response);
    auto const palette = renderText(commandPalettePanel(shell));
    CHECK_FALSE(palette.contains("No matches"));
    CHECK(palette.contains(":filter zhou"));
  }

  TEST_CASE("Render - Quick Filter popup shows the current expression error")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter);
    REQUIRE(shell.tryEditInput(ftxui::Event::Character("$artist =")));

    auto const rendered = renderText(quickFilterCompletionPanel(shell, 56, "Filter error: expected value"));

    CHECK(rendered.contains(
      i18n::requiredText(ao::test::englishMessageCatalog(), i18n::MessageId::TuiShellQuickFilterExpressionTitle)));
    CHECK(rendered.contains("Filter error: expected value"));
    CHECK(rendered.contains("Esc keep text"));
  }

  TEST_CASE("Render - Quick Filter announces clearing only when the edited text has no terms")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const cleared = i18n::requiredFormat(
      catalog, i18n::MessageId::TuiQuickFilterClearedFooter, {{"acceptKey", "Enter"}, {"keepKey", "Esc"}});
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter);
    auto const* const draft = GENERATE("   ", "''", "\"\"", " '' \"\" ");
    CAPTURE(draft);
    REQUIRE(shell.tryEditInput(ftxui::Event::Character(draft)));
    CHECK(renderText(quickFilterCompletionPanel(shell)).contains(cleared));
    REQUIRE(shell.tryEditInput(ftxui::Event::Character("Bach")));
    CHECK_FALSE(renderText(quickFilterCompletionPanel(shell)).contains(cleared));
  }

  TEST_CASE("Render - Quick Filter popup height follows results and leaves the status row visible")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter, ShellInputDraft{.text = "a"});
    auto result = CommandCompletionResult{
      .replaceEnd = 1,
      .items =
        {
          {.completion = {.displayText = "Aimer", .insertText = "Aimer"}},
          {.completion = {.displayText = "Adele", .insertText = "Adele"}},
        },
    };
    shell.updateCommandCompletion({.optResult = std::move(result), .source = CommandCompletionSource::Quick});

    auto const error = QuickFilterPanelState{.canSubmit = true, .filterError = "Filter error: expected value"};
    CHECK(quickFilterPanelRows(shell, {.canSubmit = true}, 24) == 7);
    CHECK(quickFilterPanelRows(shell, error, 24) == 9);
    CHECK(quickFilterPanelRows(shell, error, 5) == 4);

    shell.clearCommandCompletion();
    auto const stale = QuickFilterPanelState{.canSubmit = false};
    CHECK(quickFilterPanelRows(shell, stale, 24) == 5);
    CHECK(quickFilterPanelRows(shell, stale, 5) == 4);
  }

  TEST_CASE("Render - command palette shows no matches only for a final empty response")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "view albums"});
    shell.updateCommandCompletion({});
    auto const rendered = renderText(commandPalettePanel(shell));
    CHECK(rendered.contains(":view albums"));
    CHECK(rendered.contains("No matches"));
    CHECK(rendered.contains("Enter run"));

    shell.clearCommandCompletion();
    CHECK_FALSE(renderText(commandPalettePanel(shell)).contains("No matches"));
  }

  TEST_CASE("Render - command palette keeps empty input separate from suggestions")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command);
    shell.updateCommandCompletion(
      completeCommandDraft(ao::test::englishMessageCatalog(), shell.inputDraft(), shell.inputField().cursor(), {}, 1));

    auto const rendered = renderText(commandPalettePanel(shell));

    auto const inputLine = lineIndexContaining(rendered, "> : ");
    REQUIRE(inputLine >= 0);
    CHECK(lineIndexContaining(rendered, "quick filter") > inputLine);
    CHECK(rendered.contains("Tab complete"));
  }

  TEST_CASE("Render - command palette shows the rebound shortcut on the canonical presentation row")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.shell.togglePresentationChooser", {"F7"}}});
    auto const keymapPlan = KeymapPlan{model};
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "preset"});
    shell.updateCommandCompletion(completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}));
    auto const& optCompletion = shell.commandCompletion();
    REQUIRE(optCompletion);
    REQUIRE(optCompletion->items.size() == 1);
    CHECK(optCompletion->items.front().completion.insertText == "presentation ");

    auto const rendered = renderElement(commandPalettePanel(catalog, shell, keymapPlan, 72), 72, 9);
    auto const optRow = findTextCells(rendered.screen, "track view");
    auto const optShortcut = findTextCells(rendered.screen, "F7");
    REQUIRE(optRow);
    REQUIRE(optShortcut);
    CHECK(optRow->y_min == optShortcut->y_min);
    CHECK(optRow->x_max < optShortcut->x_min);
    CHECK_FALSE(rendered.text.contains(":presentation"));
  }

  TEST_CASE("Render - command palette shows the Go to path for an alias without a direct shortcut")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.navigation.openGoTo", {"Z"}}});
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "artist"});
    shell.updateCommandCompletion(
      completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}, 1));

    auto const rendered = renderText(commandPalettePanel(catalog, shell, KeymapPlan{model}, 72), 72);
    CHECK(rendered.contains("z a"));
  }

  TEST_CASE("Render - command palette keeps fallback details on the selected non-command row")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command);
    auto result = CommandCompletionResult{};
    result.items.push_back({
      .completion =
        {
          .displayText = "Aimer",
          .insertText = "Aimer",
          .detail = rt::CompletionDetail::makeResolvedText("artist"),
        },
    });
    shell.updateCommandCompletion({.optResult = std::move(result)});

    auto const rendered = renderElement(commandPalettePanel(shell, 48), 48, 9);

    CHECK(rendered.text.contains("Command Palette"));
    CHECK(rendered.text.contains("Aimer"));
    CHECK(rendered.text.contains("artist"));
    auto const optSelected = findTextCells(rendered.screen, "Aimer");
    REQUIRE(optSelected);
    CHECK_FALSE(rendered.screen.PixelAt(optSelected->x_min, optSelected->y_min).inverted);
    checkInteractiveSurface(rendered.screen.PixelAt(optSelected->x_min, optSelected->y_min));
    CHECK(rendered.screen.PixelAt(1, optSelected->y_min).background_color == ftxui::Color::Default);
    checkInteractiveSurface(rendered.screen.PixelAt(2, optSelected->y_min));
    checkInteractiveSurface(rendered.screen.PixelAt(45, optSelected->y_min));
    CHECK(rendered.screen.PixelAt(46, optSelected->y_min).background_color == ftxui::Color::Default);
  }

  TEST_CASE("Render - command palette does not infer metadata for non-command items")
  {
    auto const catalog = ao::test::messageCatalog("de-AT");
    auto const label = chromeText(catalog, i18n::MessageId::TuiShellDetailChooseList);
    auto const category = chromeText(catalog, i18n::MessageId::TuiShellCategoryLibrary);
    auto const genericDetail = std::string{"filter value"};
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.shell.toggleListChooser", {"F2"}}});
    auto const keymapPlan = KeymapPlan{model};
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "lists"});

    shell.updateCommandCompletion(
      completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}, 1));
    auto const& optCompletion = shell.commandCompletion();
    REQUIRE(optCompletion);
    REQUIRE(optCompletion->items.size() == 1);
    REQUIRE(optCompletion->items.front().completion.insertText == "lists");
    REQUIRE(optCompletion->items.front().completion.displayText == label);
    auto const replaceBegin = optCompletion->replaceBegin;
    auto const replaceEnd = optCompletion->replaceEnd;

    auto const command = renderElement(commandPalettePanel(catalog, shell, keymapPlan, 72), 72, 9);
    auto const optCommandLabel = findTextCells(command.screen, label);
    auto const optCategory = findTextCells(command.screen, category);
    auto const optShortcut = findTextCells(command.screen, "F2");
    REQUIRE(optCommandLabel);
    REQUIRE(optCategory);
    REQUIRE(optShortcut);
    CHECK(optCategory->y_min == optCommandLabel->y_min);
    CHECK(optShortcut->y_min == optCommandLabel->y_min);

    auto result = CommandCompletionResult{.replaceBegin = replaceBegin, .replaceEnd = replaceEnd};
    result.items.push_back({
      .completion =
        {
          .displayText = label,
          .insertText = "lists",
          .detail = rt::CompletionDetail::makeResolvedText(genericDetail),
        },
    });
    shell.updateCommandCompletion({.optResult = std::move(result)});

    auto const generic = renderElement(commandPalettePanel(catalog, shell, keymapPlan, 72), 72, 9);
    auto const optGenericLabel = findTextCells(generic.screen, label);
    auto const optDetail = findTextCells(generic.screen, genericDetail);
    REQUIRE(optGenericLabel);
    REQUIRE(optDetail);
    CHECK(optDetail->y_min == optGenericLabel->y_min);
    CHECK(optGenericLabel->x_max < optDetail->x_min);
    CHECK_FALSE(generic.text.contains(category));
    CHECK_FALSE(generic.text.contains("F2"));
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
    CHECK(rendered.screen.PixelAt(rowHitRegions[1].box.x_min, rowHitRegions[1].box.y_min).foreground_color ==
          ftxui::Color::Black);
    CHECK(rendered.screen.PixelAt(rowHitRegions[1].box.x_min, rowHitRegions[1].box.y_min).background_color ==
          ftxui::Color::Yellow);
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
      CHECK(narrow.screen.PixelAt(columns - 2, rows.front().box.y_min).background_color == ftxui::Color::Default);

      // A long description must not squeeze a name that fits the row in full.
      auto const optName = findTextCells(narrow.screen, "* Wide View");
      auto const optDetail = findTextCells(narrow.screen, " · Detailed");
      REQUIRE(optName);
      REQUIRE(optDetail);
      CHECK(optName->y_min == rows.front().box.y_min);
      CHECK(optDetail->x_min == optName->x_max + 1);
      CHECK_FALSE(narrow.screen.PixelAt(optName->x_max, optName->y_min).dim);
      CHECK(narrow.screen.PixelAt(optDetail->x_min, optDetail->y_min).dim);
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
