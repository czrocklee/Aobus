// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/common/TextCell.h"
#include "tui/shell/Render.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/AudioCodec.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/library/Credits.h>
#include <ao/library/FileStatus.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackRow.h>
#include <ao/uimodel/library/detail/TrackCredits.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/utility/Path.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/screen/box.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("DetailFieldLayout - metadata audio and tags share a value column across locales")
  {
    auto const row = rt::TrackRow{
      .title = "Alpha\nOmega",
      .artist = "Bach",
      .album = "Goldberg",
      .tags = {"fav"},
      .duration = std::chrono::seconds{299},
      .year = 2019,
      .trackNumber = 7,
      .trackTotal = 12,
      .sampleRate = 48000,
      .bitDepth = 24,
      .codec = AudioCodec::Flac,
    };

    for (std::string_view const locale : {"en-US", "de-DE", "zh-Hans", "zh-Hant", "ja-JP"})
    {
      auto const catalog = ao::test::messageCatalog(locale);

      for (auto const columns : {24, 40, 56})
      {
        CAPTURE(locale, columns);
        auto const rendered = renderElement(
          detailPane(catalog, &row, {}, columns, nullptr, 0, {.sections = {.expanded = {true, true}}}), columns, 32);
        INFO(rendered.text);
        auto const optTitle = findTextCells(rendered.screen, "Alpha");
        REQUIRE(optTitle);
        CHECK(optTitle->x_min > 2);
        CHECK(rendered.screen.PixelAt(optTitle->x_min, optTitle->y_min).bold);

        for (std::string_view const value :
             {"Omega", "Bach", "Goldberg", "2019", "7 / 12", "4:59", "FLAC", "48000 Hz", "fav"})
        {
          CAPTURE(value);
          auto const optCells = findTextCells(rendered.screen, value);
          REQUIRE(optCells);
          CHECK(optCells->x_min == optTitle->x_min);
          CHECK(optCells->x_max <= columns - 3);
        }

        auto const titleLabel = uimodel::trackFieldLabel(catalog, rt::TrackField::Title);

        if (auto const labelColumns = optTitle->x_min - 2 - 2; cellWidth(titleLabel) <= labelColumns)
        {
          auto const optLabel = findTextCells(rendered.screen, titleLabel);
          REQUIRE(optLabel);
          CHECK(optLabel->x_min == 2);
          CHECK(optLabel->y_min == optTitle->y_min);
        }

        auto const& labelStart = rendered.screen.PixelAt(2, optTitle->y_min);
        CHECK_FALSE(labelStart.character.empty());
        CHECK(labelStart.character != " ");
        checkDefaultSurface(labelStart);
        checkSecondaryText(labelStart);
        CHECK(rendered.screen.PixelAt(optTitle->x_min - 1, optTitle->y_min).character == " ");
        CHECK(rendered.screen.PixelAt(optTitle->x_min - 2, optTitle->y_min).character == " ");
        CHECK_FALSE(rendered.text.contains("Title:"));
      }
    }
  }

  TEST_CASE("DetailFieldLayout - credit kind labels share the label column without shortening")
  {
    auto credits = uimodel::TrackCreditSections{};

    for (auto& section : credits)
    {
      section.optValue.emplace();
    }

    credits[static_cast<std::size_t>(library::CreditKind::DjMixer)].optValue->push_back(
      {"Mixmaster", library::CreditKind::DjMixer, ""});

    auto const track = rt::TrackRow{.title = "Alpha"};

    // "DJ 混音师" is wider than every Chinese field label.
    for (std::string_view const locale : {"en-US", "zh-Hans", "zh-Hant"})
    {
      CAPTURE(locale);
      auto const catalog = ao::test::messageCatalog(locale);
      auto const rendered = renderElement(
        detailPane(catalog, &track, {}, 40, nullptr, 0, {.sections = {.expanded = {true, true}}, .credits = &credits}),
        40,
        24);
      INFO(rendered.text);
      auto const optTitle = findTextCells(rendered.screen, "Alpha");
      auto const optName = findTextCells(rendered.screen, "Mixmaster");
      auto const optLabel =
        findTextCells(rendered.screen, uimodel::trackCreditKindLabel(catalog, library::CreditKind::DjMixer));
      REQUIRE(optTitle);
      REQUIRE(optName);
      REQUIRE(optLabel);
      CHECK(optName->x_min == optTitle->x_min);
      CHECK(optLabel->x_min == 2);
      CHECK(optLabel->y_min == optName->y_min);
    }
  }

  TEST_CASE("DetailFieldLayout - file issues remain readable above folded metadata in narrow panes")
  {
    for (auto const& locale : i18n::availableCatalogLocales())
    {
      CAPTURE(locale.tag);
      auto const catalog = ao::test::messageCatalog(locale.tag);
      auto const rowsAboveTitle = [&](library::FileStatus const status)
      {
        auto const track = rt::TrackRow{.title = "Fugue", .status = status};
        auto const rendered = renderElement(
          detailPane(catalog, &track, {}, 24, nullptr, 0, {.sections = {.expanded = {false, false}}}), 24, 8);
        INFO(rendered.text);
        auto const titleRow = lineIndexContaining(rendered.text, "Fugue");
        REQUIRE(titleRow >= 1);
        auto rows = std::vector<std::string>{};

        for (std::int32_t row = 1; row < titleRow; ++row)
        {
          auto& line = rows.emplace_back();

          for (std::int32_t column = 2; column < rendered.screen.dimx() - 2; ++column)
          {
            line += rendered.screen.PixelAt(column, row).character;
          }
        }

        return rows;
      };
      auto const expectedRows = [&](std::string_view const prefix, i18n::SharedMessageId const message)
      {
        auto rows = wrapCellText(i18n::requiredText(catalog, message), 18);
        REQUIRE_FALSE(rows.empty());
        rows.front().insert(0, prefix);
        return rows;
      };

      CHECK(rowsAboveTitle(library::FileStatus::Available).empty());
      CHECK(rowsAboveTitle(library::FileStatus::Missing) ==
            expectedRows("? ", i18n::SharedMessageId::TrackFileMissing));
      CHECK(rowsAboveTitle(library::FileStatus::Error) == expectedRows("! ", i18n::SharedMessageId::TrackFileError));
    }
  }

  TEST_CASE("DetailFieldLayout - revealing Metadata restores the file issue outside the header hit area")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const track =
      rt::TrackRow{.title = "Fugue", .composer = std::string(400, 'x'), .status = library::FileStatus::Missing};
    auto headers = std::array<ftxui::Box, 2>{};
    auto options = DetailPaneOptions{.headerBoxes = &headers, .focused = true};
    auto const render = [&] { return renderElement(detailPane(catalog, &track, {}, 40, nullptr, 5, options), 40, 10); };

    auto const missing = "? " + std::string{i18n::requiredText(catalog, i18n::SharedMessageId::TrackFileMissing)};
    auto const heading = i18n::requiredText(catalog, i18n::SharedMessageId::TrackMetadataHeading);
    auto const scrolled = render();
    REQUIRE_FALSE(scrolled.text.contains(missing));
    REQUIRE_FALSE(scrolled.text.contains(heading));

    options.sections.revealSelected = true;
    auto const revealed = render();
    auto const optIssue = findTextCells(revealed.screen, missing);
    auto const optHeading = findTextCells(revealed.screen, heading);
    REQUIRE(optHeading);
    REQUIRE(optIssue);
    CHECK(optIssue->y_max < headers[0].y_min);
    CHECK(headers[0].Contain(optHeading->x_min, optHeading->y_min));
  }

  TEST_CASE("DetailFieldLayout - missing title retains filename identity in both section states")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const track = rt::TrackRow{.optUriPath = "/music/untitled.flac"};
    auto const expanded = renderElement(detailPane(catalog, &track, {}, 40), 40, 12);
    CHECK_FALSE(expanded.text.contains("Title"));
    CHECK(expanded.text.contains("File Name"));
    CHECK(expanded.text.contains("untitled.flac"));
    CHECK_FALSE(expanded.text.contains("/music/"));
    auto const collapsed = renderElement(
      detailPane(catalog, &track, {}, 40, nullptr, 0, {.sections = {.expanded = {false, false}}}), 40, 12);
    CHECK(collapsed.text.contains("untitled.flac"));
  }

  TEST_CASE("DetailFieldLayout - filename fallback fits localized narrow panes without replacing metadata")
  {
    constexpr auto kLabels = std::array{
      std::pair{"en-US", "File Name"},
      std::pair{"de-DE", "Dateiname"},
      std::pair{"es-ES", "Nombre de archivo"},
      std::pair{"fr-FR", "Nom du fichier"},
      std::pair{"ja-JP", "ファイル名"},
      std::pair{"zh-Hans", "文件名"},
      std::pair{"zh-Hant", "檔案名稱"},
    };

    for (auto const& [locale, expectedLabel] : kLabels)
    {
      CAPTURE(locale);
      auto const catalog = ao::test::messageCatalog(locale);
      CHECK(i18n::requiredText(catalog, i18n::SharedMessageId::TrackFileName) == expectedLabel);

      for (auto const columns : {24, 40})
      {
        CAPTURE(locale, columns);
        auto track = rt::TrackRow{.optUriPath = "/music/song.flac"};
        auto const missing = renderElement(detailPane(catalog, &track, {}, columns), columns, 12);
        INFO("Missing title:\n" << missing.text);
        auto const optFilename = findTextCells(missing.screen, "song.flac");
        REQUIRE(optFilename);
        CHECK(optFilename->x_min > 4);
        CHECK(optFilename->x_max <= columns - 3);
        auto const& filename = missing.screen.PixelAt(optFilename->x_min, optFilename->y_min);
        checkDefaultSurface(filename);
        CHECK(filename.bold);
        // Labels may shorten to preserve value space; verify their visible text and column gap.
        auto const visibleLabel = ellipsizeToCellWidth(expectedLabel, optFilename->x_min - 2 - 2);
        auto const optLabel = findTextCells(missing.screen, visibleLabel);
        REQUIRE(optLabel);
        CHECK(optLabel->x_min == 2);
        CHECK(optLabel->y_min == optFilename->y_min);
        checkSecondaryText(missing.screen.PixelAt(optLabel->x_min, optLabel->y_min));
        CHECK(missing.screen.PixelAt(optFilename->x_min - 1, optFilename->y_min).character == " ");
        CHECK(missing.screen.PixelAt(optFilename->x_min - 2, optFilename->y_min).character == " ");
        CHECK_FALSE(missing.text.contains("/music/"));
        track.title = "Real title";
        auto const titled = renderElement(detailPane(catalog, &track, {}, columns), columns, 12);
        INFO("Metadata title:\n" << titled.text);
        auto const optTitle = findTextCells(titled.screen, "Real title");
        REQUIRE(optTitle);
        CHECK(optTitle->x_min == optFilename->x_min);
        auto const& title = titled.screen.PixelAt(optTitle->x_min, optTitle->y_min);
        checkDefaultSurface(title);
        CHECK(title.bold);
        CHECK_FALSE(titled.text.contains("song.flac"));
      }
    }
  }

  TEST_CASE("DetailFieldLayout - native Unicode filenames wrap within the value column")
  {
    auto const path = utility::pathFromUtf8("/音楽/演奏/夜空 旋律 月光 海辺 終曲.flac");
    auto const track = rt::TrackRow{.optUriPath = path};

    for (std::string_view const locale : {"en-US", "ja-JP", "zh-Hans"})
    {
      auto const catalog = ao::test::messageCatalog(locale);

      for (auto const columns : {24, 40})
      {
        CAPTURE(locale, columns);
        auto const rendered = renderElement(detailPane(catalog, &track, {}, columns), columns, 12);
        INFO(rendered.text);
        auto const optFirst = findTextCells(rendered.screen, "夜空");
        auto const optLast = findTextCells(rendered.screen, "終曲.flac");
        REQUIRE(optFirst);
        REQUIRE(optLast);
        CHECK(optFirst->x_min > 4);
        CHECK(optFirst->y_min < optLast->y_min);

        for (std::string_view const word : {"夜空", "旋律", "月光", "海辺", "終曲.flac"})
        {
          CAPTURE(word);
          auto const optCells = findTextCells(rendered.screen, word);
          REQUIRE(optCells);
          CHECK(optCells->x_min >= optFirst->x_min);
          CHECK(optCells->x_max <= columns - 3);
          CHECK(rendered.screen.PixelAt(optCells->x_min, optCells->y_min).bold);
        }

        for (auto line = optFirst->y_min; line <= optLast->y_min; ++line)
        {
          CHECK(rendered.screen.PixelAt(optFirst->x_min, line).character != " ");
          CHECK(rendered.screen.PixelAt(optFirst->x_min, line).bold);

          for (auto const offset : {1, 2})
          {
            auto const& gap = rendered.screen.PixelAt(optFirst->x_min - offset, line).character;
            CHECK((gap.empty() || gap == " "));
          }
        }

        CHECK_FALSE(rendered.text.contains("音楽"));
        CHECK_FALSE(rendered.text.contains("演奏"));
        CHECK(track.title.empty());
        CHECK(track.optUriPath == path);
      }
    }
  }

  TEST_CASE("DetailFieldLayout - display controls cannot corrupt wrapped Unicode metadata")
  {
    using namespace std::string_view_literals;
    // NOLINTNEXTLINE(misc-include-cleaner) -- MSVC include-cleaner cannot map sv to the included <string_view>.
    constexpr auto kWomanTechnologist = "\U0001F469\u200D\U0001F4BB"sv;
    auto const title = std::string{"\u0301a\t中\r\n\u0301\u0085文\x7F"
                                   "字"} +
                       std::string{kWomanTechnologist} + " Tail";
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const track = rt::TrackRow{.title = title};
    auto const rendered =
      renderElement(detailPane(catalog, &track, {}, 24, nullptr, 0, {.sections = {.expanded = {true, true}}}), 24, 20);
    INFO(rendered.text);
    auto const optFirst = findTextCells(rendered.screen, "a中");
    auto const optChinese = findTextCells(rendered.screen, "文字");
    auto const optEmoji = findTextCells(rendered.screen, kWomanTechnologist);
    auto const optTail = findTextCells(rendered.screen, "Tail");
    REQUIRE(optFirst);
    REQUIRE(optChinese);
    REQUIRE(optEmoji);
    REQUIRE(optTail);
    CHECK(optFirst->x_min == optChinese->x_min);
    CHECK(optFirst->x_min == optTail->x_min);
    CHECK(optFirst->y_min + 1 == optChinese->y_min);
    CHECK(optChinese->y_min == optEmoji->y_min);
    CHECK(optEmoji->y_min < optTail->y_min);
    auto const chineseOffset = rendered.text.find("文字");
    REQUIRE(chineseOffset != std::string::npos);
    CHECK(rendered.text.find("文字", chineseOffset + std::string_view{"文字"}.size()) == std::string::npos);
    CHECK(track.title == title);
  }
} // namespace ao::tui::test
