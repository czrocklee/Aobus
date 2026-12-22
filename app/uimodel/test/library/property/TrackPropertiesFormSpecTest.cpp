// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/property/TrackPropertiesFormSpec.h>

#include "i18n/testing/MessageCatalogTestSupport.h"
#include <ao/Error.h>
#include <ao/library/RecordingDate.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/uimodel/library/property/TrackPropertiesFormModel.h>

#include <catch2/catch_test_macros.hpp>

#include <vector>

namespace ao::uimodel::test
{
  TEST_CASE("TrackPropertiesFormSpec - projects editable metadata rows")
  {
    using E = TrackPropertiesFormEditorKind;
    using F = rt::TrackField;

    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto const expected = std::vector<TrackPropertiesFormRow>{
      {.field = F::Title, .label = "Title", .editorKind = E::Text},
      {.field = F::Artist, .label = "Artist", .editorKind = E::Text},
      {.field = F::Album, .label = "Album", .editorKind = E::Text},
      {.field = F::AlbumArtist, .label = "Album Artist", .editorKind = E::Text},
      {.field = F::Genre, .label = "Genre", .editorKind = E::Text},
      {.field = F::Composer, .label = "Composer", .editorKind = E::Text},
      {.field = F::Conductor, .label = "Conductor", .editorKind = E::ReadonlyText},
      {.field = F::Ensemble, .label = "Ensemble", .editorKind = E::ReadonlyText},
      {.field = F::Work, .label = "Work", .editorKind = E::Text},
      {.field = F::Movement, .label = "Movement", .editorKind = E::Text},
      {.field = F::Soloist, .label = "Soloist", .editorKind = E::ReadonlyText},
      {.field = F::Year, .label = "Year", .editorKind = E::Number},
      {.field = F::DiscNumber, .label = "Disc", .editorKind = E::Number},
      {.field = F::DiscTotal, .label = "Total Discs", .editorKind = E::Number},
      {.field = F::TrackNumber, .label = "Track", .editorKind = E::Number},
      {.field = F::TrackTotal, .label = "Total Tracks", .editorKind = E::Number},
      {.field = F::MovementNumber, .label = "Movement No.", .editorKind = E::Number},
      {.field = F::MovementTotal, .label = "Total Movements", .editorKind = E::Number},
      {.field = F::RecordingDate, .label = "Recording Date", .editorKind = E::Date},
    };

    CHECK(spec.metadataRows == expected);
    CHECK(spec.creditsLabel == "Credits");
  }

  TEST_CASE("TrackPropertiesFormSpec - projects readonly technical property rows")
  {
    using E = TrackPropertiesFormEditorKind;
    using F = rt::TrackField;

    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto const expected = std::vector<TrackPropertiesFormRow>{
      {.field = F::Duration, .label = "Duration", .editorKind = E::ReadonlyText},
      {.field = F::FilePath, .label = "File Path", .editorKind = E::ReadonlyText},
      {.field = F::Codec, .label = "Codec", .editorKind = E::ReadonlyText},
      {.field = F::SampleRate, .label = "Sample Rate", .editorKind = E::ReadonlyText},
      {.field = F::Channels, .label = "Channels", .editorKind = E::ReadonlyText},
      {.field = F::BitDepth, .label = "Bit Depth", .editorKind = E::ReadonlyText},
      {.field = F::Bitrate, .label = "Bitrate", .editorKind = E::ReadonlyText},
      {.field = F::FileSize, .label = "File Size", .editorKind = E::ReadonlyText},
      {.field = F::ModifiedTime, .label = "Modified", .editorKind = E::ReadonlyText},
    };

    CHECK(spec.propertyRows == expected);
  }

  TEST_CASE("TrackPropertiesFormSpec - rejects text input for read-only rows")
  {
    auto const res = parseTrackPropertiesFieldInput(TrackPropertiesFormEditorKind::ReadonlyText, "replacement");
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
  }

  TEST_CASE("TrackPropertiesFormSpec - invalid text withdraws only the edit for that field")
  {
    using F = rt::TrackField;
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 2};
    form.addField(F::Title, true);
    form.addField(F::Year, true);
    form.addField(F::RecordingDate, true);
    REQUIRE(applyTrackPropertiesFieldText(form, F::Title, "  Title  "));
    REQUIRE(applyTrackPropertiesFieldText(form, F::Year, " 02024 "));
    REQUIRE(applyTrackPropertiesFieldText(form, F::RecordingDate, "2000-02-29"));
    CHECK(form.buildPatch().optYear == 2024);
    CHECK(form.buildPatch().optRecordingDate == library::RecordingDate{2000, 2, 29});

    auto const numberRes = applyTrackPropertiesFieldText(form, F::Year, "65536");
    REQUIRE_FALSE(numberRes);
    CHECK(numberRes.error().code == Error::Code::FormatRejected);
    CHECK_FALSE(form.buildPatch().optYear);
    CHECK(form.buildPatch().optRecordingDate == library::RecordingDate{2000, 2, 29});

    auto const dateRes = applyTrackPropertiesFieldText(form, F::RecordingDate, "2001-02-29");
    REQUIRE_FALSE(dateRes);
    CHECK(dateRes.error().code == Error::Code::InvalidInput);
    CHECK_FALSE(form.buildPatch().optRecordingDate);
    CHECK(form.buildPatch().optTitle == "  Title  ");
    REQUIRE(applyTrackPropertiesFieldText(form, F::RecordingDate, "2001-02"));
    CHECK(form.buildPatch().optRecordingDate == library::RecordingDate{2001, 2, 0});
  }

  TEST_CASE("TrackPropertiesFormSpec - text validation is neither binding nor permission to edit a read-only field")
  {
    using F = rt::TrackField;
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    form.addField(F::Title, true);
    REQUIRE(applyTrackPropertiesFieldText(form, F::Title, "Valid text"));
    CHECK_FALSE(form.buildPatch().optTitle);

    for (auto const field : {F::FilePath, F::Conductor})
    {
      auto const res = applyTrackPropertiesFieldText(form, field, "Replacement");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }
  }

  TEST_CASE("TrackPropertiesFormSpec - owns labels from a temporary locale catalog")
  {
    auto const spec = buildTrackPropertiesFormSpec(ao::test::messageCatalog("de-DE"));

    REQUIRE_FALSE(spec.metadataRows.empty());
    CHECK(spec.metadataRows.front().label == "Titel");
  }
} // namespace ao::uimodel::test
