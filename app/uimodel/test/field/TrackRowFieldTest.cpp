// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/field/TrackRowField.h>

#include "i18n/testing/MessageCatalogTestSupport.h"
#include <ao/AudioCodec.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackRow.h>
#include <ao/uimodel/field/TagText.h>
#include <ao/utility/Path.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <string>
#include <string_view>

namespace ao::uimodel::test
{
  TEST_CASE("TrackRowField - file path spelling is explicit and an absent title stays empty")
  {
    auto const path = std::filesystem::path{u8"Musik"} / u8"Fünf.flac";
    auto const row = rt::TrackRow{.optUriPath = path};
    auto const& catalog = ao::test::englishMessageCatalog();

    CHECK(formatTrackRowField(catalog, row, rt::TrackField::FilePath, TrackRowPathFormat::Native) ==
          utility::pathToUtf8(path));
    CHECK(formatTrackRowField(catalog, row, rt::TrackField::FilePath, TrackRowPathFormat::Generic) ==
          "Musik/Fünf.flac");
    CHECK(formatTrackRowField(catalog, row, rt::TrackField::Title, TrackRowPathFormat::Native).empty());
  }

  TEST_CASE("TrackRowField - technical summary and sample rate use the row's technical metadata")
  {
    auto const row = rt::TrackRow{.sampleRate = 96000, .bitDepth = 24, .codec = AudioCodec::Flac, .bitrate = 800000};
    auto const& catalog = ao::test::englishMessageCatalog();

    CHECK(formatTrackRowField(catalog, row, rt::TrackField::SampleRate, TrackRowPathFormat::Native) == "96000 Hz");
    CHECK(formatTrackRowField(catalog, row, rt::TrackField::TechnicalSummary, TrackRowPathFormat::Native) ==
          "FLAC · 96 kHz · 24-bit · 800 kbps");
  }

  TEST_CASE("TagText - distinguishes the empty label from literal names with the reserved prefix")
  {
    CHECK(formatTagName("现场 爵士") == "现场 爵士");
    CHECK(formatTagName("Jazz, Live") == "Jazz, Live");
    CHECK(formatTagName("") == R"(#"")");
    CHECK(formatTagName(R"(#"")") == R"(#"#\"\"")");
    CHECK(formatTagName(std::string_view{"#\"a\0b", 5}) == R"(#"#\"a\x00b")");
  }

  TEST_CASE("TrackRowField - joins ordinary and escaped tag labels in input order")
  {
    auto const tags =
      std::array{std::string{"Jazz, Live"}, std::string{}, std::string{R"(#"")"}, std::string{"#\"a\0b", 5}};

    CHECK(formatTagNames(tags) == R"(Jazz, Live, #"", #"#\"\"", #"#\"a\x00b")");
  }

  TEST_CASE("TrackRowField - shows no tag text only when the row has no tags")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto row = rt::TrackRow{};

    CHECK(formatTrackRowField(catalog, row, rt::TrackField::Tags, TrackRowPathFormat::Native).empty());

    row.tags = {""};
    CHECK(formatTrackRowField(catalog, row, rt::TrackField::Tags, TrackRowPathFormat::Native) == R"(#"")");

    row.tags = {"", R"(#"")", "Jazz, Live"};
    CHECK(formatTrackRowField(catalog, row, rt::TrackField::Tags, TrackRowPathFormat::Native) ==
          R"(#"", #"#\"\"", Jazz, Live)");
  }
} // namespace ao::uimodel::test
