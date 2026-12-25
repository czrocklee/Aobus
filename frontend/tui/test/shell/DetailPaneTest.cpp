// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/image/CoverArt.h"
#include "tui/list/NavigationPanel.h"
#include "tui/shell/Render.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/AudioCodec.h>
#include <ao/CoreIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackRow.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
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

    /// The upper-half block a color preview paints its cells with.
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
  } // namespace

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
    auto const restore = usePalette(ftxui::Terminal::Color::TrueColor);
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
    CHECK(rendered.text.contains(kBlockArtworkGlyph));
    CHECK(boxColumns(artworkBox) == kCoverArtDefaultColumns);
    CHECK(boxRows(artworkBox) == kCoverArtRows);
  }

  TEST_CASE("Render - monochrome block artwork preserves shades and vertical edges without color")
  {
    auto const restore = usePalette(ftxui::Terminal::Color::Palette1);
    auto preview = solidPreview();
    auto& row = preview.front();
    row[1] = CoverArtCell{.topRed = 255, .bottomRed = 255};
    row[2] = CoverArtCell{.topGreen = 255, .bottomGreen = 255};
    row[3] = CoverArtCell{.topGreen = 255, .topBlue = 255, .bottomGreen = 255, .bottomBlue = 255};
    row[4] = CoverArtCell{255, 255, 255, 255, 255, 255};
    row[5] = CoverArtCell{.topRed = 255, .topGreen = 255, .topBlue = 255};
    row[6] = CoverArtCell{.bottomRed = 255, .bottomGreen = 255, .bottomBlue = 255};
    auto artworkBox = ftxui::Box{};
    auto coverPtr = detailCoverArt(ao::test::englishMessageCatalog(),
                                   CoverArtDeliveryMode::Blocks,
                                   preview,
                                   std::nullopt,
                                   kCoverArtDefaultColumns,
                                   &artworkBox);
    auto const rendered = renderElement(std::move(coverPtr), kCoverArtDefaultColumns, kCoverArtRows);
    REQUIRE(boxColumns(artworkBox) == kCoverArtDefaultColumns);
    REQUIRE(boxRows(artworkBox) == kCoverArtRows);
    CHECK(rendered.text.starts_with(" ░▒▓█▀▄"));

    for (std::int32_t column = 0; column < kCoverArtDefaultColumns; ++column)
    {
      checkDefaultSurface(rendered.screen.PixelAt(column, 0));
    }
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
    auto const restore = usePalette(ftxui::Terminal::Color::TrueColor);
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
} // namespace ao::tui::test
