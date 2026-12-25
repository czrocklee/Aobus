// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/property/TrackPropertiesFormModel.h>

#include "i18n/testing/MessageCatalogTestSupport.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/library/RecordingDate.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackFieldValue.h>
#include <ao/rt/TrackMutation.h>
#include <ao/uimodel/library/track/TrackAuthoring.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <utility>

namespace ao::uimodel::test
{
  namespace
  {
    rt::TrackFieldRawValue textRaw(std::string value)
    {
      return rt::TrackFieldRawValue{std::in_place_type<std::string>, std::move(value)};
    }

    rt::TrackFieldRawValue numberRaw(std::uint16_t value)
    {
      return rt::TrackFieldRawValue{std::in_place_type<std::uint16_t>, value};
    }

    TrackFieldEditValue textEdit(std::string value)
    {
      return TrackFieldEditValue{std::in_place_type<std::string>, std::move(value)};
    }

    TrackFieldEditValue numberEdit(std::uint16_t value)
    {
      return TrackFieldEditValue{std::in_place_type<std::uint16_t>, value};
    }
  } // namespace

  TEST_CASE("Track segment properties - an unloaded form has no CUE rows")
  {
    auto const form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    CHECK(form.segmentRows().empty());
  }

  TEST_CASE("Track segment properties - sparse ordinals retain frame-derived exclusive boundaries")
  {
    auto const rows = formatTrackSegmentRows(ao::test::englishMessageCatalog(), 7, 588, 588, 44100);
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].label == "CUE Track Number");
    CHECK(rows[0].text == "7");
    CHECK(rows[1].text == "0:00.013");
    CHECK(rows[2].label == "End Time (exclusive)");
    CHECK(rows[2].text == "0:00.026");
  }

  TEST_CASE("Track segment properties - positions floor to whole milliseconds")
  {
    auto const rows = formatTrackSegmentRows(ao::test::englishMessageCatalog(), 99, 191, 1, 192000);
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].text == "99");
    CHECK(rows[1].text == "0:00.000");
    CHECK(rows[2].text == "0:00.001");
    // One CUE frame at 44.1 kHz is 588 PCM frames; the 75th lands on a second.
    auto const cueFrames =
      formatTrackSegmentRows(ao::test::englishMessageCatalog(), 1, std::uint64_t{588} * 74, 588, 44100);
    REQUIRE(cueFrames.size() == 3);
    CHECK(cueFrames[1].text == "0:00.986");
    CHECK(cueFrames[2].text == "0:01.000");
  }

  TEST_CASE("Track segment properties - integer formatting retains large coordinates and high rates")
  {
    auto const large =
      formatTrackSegmentRows(ao::test::englishMessageCatalog(), 2, std::numeric_limits<std::uint64_t>::max() - 1, 1, 1);
    REQUIRE(large.size() == 3);
    CHECK(large[1].text == "307445734561825860:14.000");
    CHECK(large[2].text == "307445734561825860:15.000");
    auto const fast =
      formatTrackSegmentRows(ao::test::englishMessageCatalog(), 2, 1, 1, std::numeric_limits<std::uint32_t>::max());
    REQUIRE(fast.size() == 3);
    CHECK(fast[1].text == "0:00.000");
    CHECK(fast[2].text == "0:00.000");
  }

  TEST_CASE("Track segment properties - invalid rate and overflowing range render no invented times")
  {
    CHECK(formatTrackSegmentRows(ao::test::englishMessageCatalog(), 2, 1, 1, 0).empty());
    CHECK(
      formatTrackSegmentRows(ao::test::englishMessageCatalog(), 2, std::numeric_limits<std::uint64_t>::max(), 1, 44100)
        .empty());
  }

  TEST_CASE("TrackPropertiesFormModel - merges multi-track field state")
  {
    auto model = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 4};
    model.addField(rt::TrackField::Title, true);
    model.loadFirstTrackField(rt::TrackField::Title, textRaw("Same"));

    CHECK_FALSE(model.rowView(rt::TrackField::Title).mixed);
    CHECK_FALSE(model.tryMergeTrackField(rt::TrackField::Title, textRaw("Same")));
    CHECK_FALSE(model.rowView(rt::TrackField::Title).mixed);

    // Only the transition into mixed is reported; later disagreements are not.
    CHECK(model.tryMergeTrackField(rt::TrackField::Title, textRaw("Different")));
    CHECK(model.rowView(rt::TrackField::Title).mixed);
    CHECK_FALSE(model.tryMergeTrackField(rt::TrackField::Title, textRaw("Another")));
    CHECK(model.rowView(rt::TrackField::Title).mixed);
  }

  TEST_CASE("TrackPropertiesFormModel - writes changed metadata edits")
  {
    auto model = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 1};
    model.addField(rt::TrackField::Title, true);
    model.addField(rt::TrackField::Year, true);

    model.loadFirstTrackField(rt::TrackField::Title, textRaw("Old Title"));
    model.loadFirstTrackField(rt::TrackField::Year, numberRaw(1999));

    model.setFieldInput(rt::TrackField::Title, textEdit("New Title"));
    model.setFieldInput(rt::TrackField::Year, numberEdit(2024));

    CHECK(model.canSave());

    auto const patch = model.buildPatch();
    REQUIRE(patch.optTitle);
    CHECK(*patch.optTitle == "New Title");
    REQUIRE(patch.optYear);
    CHECK(*patch.optYear == 2024);
  }

  TEST_CASE("TrackPropertiesFormModel - exposes row view and save state")
  {
    auto model = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 1};
    model.addField(rt::TrackField::Title, true);
    model.addField(rt::TrackField::FilePath, false);

    model.loadFirstTrackField(rt::TrackField::Title, textRaw("Old Title"));
    model.loadFirstTrackField(rt::TrackField::FilePath, textRaw("/music/old.flac"));

    auto const initialTitle = model.rowView(rt::TrackField::Title);
    CHECK(initialTitle.text == "Old Title");
    CHECK(initialTitle.editable);
    CHECK_FALSE(initialTitle.mixed);
    CHECK_FALSE(model.canSave());

    model.setFieldInput(rt::TrackField::Title, textEdit("New Title"));

    CHECK(model.canSave());

    auto const patch = model.buildPatch();
    REQUIRE(patch.optTitle);
    CHECK(*patch.optTitle == "New Title");
  }

  TEST_CASE("TrackPropertiesFormModel - skips unchanged, disabled, and incompatible input")
  {
    auto model = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 1};
    model.addField(rt::TrackField::Title, true);
    model.addField(rt::TrackField::Artist, false);
    model.addField(rt::TrackField::Year, true);

    model.loadFirstTrackField(rt::TrackField::Title, textRaw("Title"));
    model.loadFirstTrackField(rt::TrackField::Artist, textRaw("Artist"));
    model.loadFirstTrackField(rt::TrackField::Year, numberRaw(2000));

    model.setFieldInput(rt::TrackField::Title, textEdit("Title"));
    model.setFieldInput(rt::TrackField::Artist, textEdit("Another Artist"));
    model.setFieldInput(rt::TrackField::Year, textEdit("not a number"));
    CHECK_FALSE(model.canSave());
    CHECK_FALSE(model.buildPatch().optTitle);

    model.setFieldInput(rt::TrackField::Title, textEdit("Changed"));
    auto const patch = model.buildPatch();
    CHECK(patch.optTitle == "Changed");
    CHECK_FALSE(patch.optArtist);
    CHECK_FALSE(patch.optYear);
  }

  TEST_CASE("TrackPropertiesFormModel - input matching the first mixed value writes until restored")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto model = TrackPropertiesFormModel{textCatalog, 2};
    model.addField(rt::TrackField::Title, true);
    model.addField(rt::TrackField::Album, true);
    model.addField(rt::TrackField::Year, true);

    model.loadFirstTrackField(rt::TrackField::Title, textRaw("First"));
    model.loadFirstTrackField(rt::TrackField::Album, textRaw("Old"));
    model.loadFirstTrackField(rt::TrackField::Year, numberRaw(2001));
    CHECK(model.tryMergeTrackField(rt::TrackField::Title, textRaw("Second")));
    CHECK_FALSE(model.tryMergeTrackField(rt::TrackField::Album, textRaw("Old")));
    CHECK(model.tryMergeTrackField(rt::TrackField::Year, numberRaw(2002)));

    auto const view = model.rowView(rt::TrackField::Title);
    CHECK(view.mixed);
    CHECK(view.text == i18n::requiredText(textCatalog, i18n::SharedMessageId::TrackMultipleValues));
    CHECK_FALSE(model.canSave());
    CHECK_FALSE(model.buildPatch().optTitle);

    model.setFieldInput(rt::TrackField::Title, textEdit("First"));
    model.setFieldInput(rt::TrackField::Album, textEdit("New"));
    model.clearFieldEdit(rt::TrackField::Year);

    CHECK(model.canSave());

    auto const patch = model.buildPatch();
    CHECK(patch.optTitle == "First");
    CHECK(patch.optAlbum == "New");
    CHECK(patch.optYear == 0);

    model.restoreFieldEdit(rt::TrackField::Title);
    CHECK(model.rowView(rt::TrackField::Title).mixed);
    CHECK_FALSE(model.buildPatch().optTitle);
  }

  TEST_CASE("TrackPropertiesFormModel - erasing batch input withdraws only that field's pending edit")
  {
    using F = rt::TrackField;
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 2};
    form.addField(F::Album, true);
    form.addField(F::Year, true);
    form.addField(F::RecordingDate, true);
    form.addField(F::FilePath, false);
    form.loadFirstTrackField(F::Album, textRaw("First"));
    REQUIRE(form.tryMergeTrackField(F::Album, textRaw("Second")));
    form.loadFirstTrackField(F::Year, numberRaw(1985));
    form.loadFirstTrackField(F::RecordingDate, library::RecordingDate{1985, 4, 0});
    form.setFieldInput(F::Album, textEdit("First"));
    form.clearFieldEdit(F::Year);
    form.clearFieldEdit(F::RecordingDate);
    form.clearFieldEdit(F::FilePath);
    auto const pending = form.buildPatch();
    CHECK(pending.optAlbum == "First");
    CHECK(pending.optYear == 0);
    REQUIRE(pending.optRecordingDate);
    CHECK_FALSE(pending.optRecordingDate->isPresent());

    form.setFieldInput(F::Year, numberEdit(0));
    form.setFieldInput(F::RecordingDate, library::RecordingDate{});
    CHECK_FALSE(form.buildPatch().optYear);
    CHECK_FALSE(form.buildPatch().optRecordingDate);
    CHECK(form.buildPatch().optAlbum == "First");

    form.setFieldInput(F::Album, textEdit(""));
    CHECK_FALSE(form.canSave());
    CHECK_FALSE(form.buildPatch().optAlbum);
    form.clearFieldEdit(F::Album);
    CHECK(form.buildPatch().optAlbum == "");
    form.restoreFieldEdit(F::Album);
    CHECK_FALSE(form.canSave());
    CHECK(form.rowView(F::Album).mixed);
  }

  TEST_CASE("TrackPropertiesFormModel - only a named Clear writes a common blank title")
  {
    using F = rt::TrackField;
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 1};
    form.addField(F::Title, true);
    form.addField(F::Album, true);
    form.loadFirstTrackField(F::Title, textRaw(""));
    form.loadFirstTrackField(F::Album, textRaw(""));
    CHECK_FALSE(form.buildPatch().optTitle);

    form.clearFieldEdit(F::Album);
    form.setFieldInput(F::Title, textEdit(""));
    CHECK_FALSE(form.canSave());
    CHECK_FALSE(form.buildPatch().optTitle);

    form.clearFieldEdit(F::Title);
    CHECK(form.canSave());
    auto const patch = form.buildPatch();
    CHECK(patch.optTitle == "");
    CHECK_FALSE(patch.optAlbum);

    SECTION("Ordinary input supersedes the Clear of the same text")
    {
      form.setFieldInput(F::Title, textEdit(""));
    }

    SECTION("Restore withdraws the Clear")
    {
      form.restoreFieldEdit(F::Title);
    }

    CHECK_FALSE(form.canSave());
    CHECK_FALSE(form.buildPatch().optTitle);
  }

  TEST_CASE("TrackPropertiesFormModel - batch input omits a common no-op and rejects disabled fields")
  {
    auto model = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 2};
    model.addField(rt::TrackField::Title, true);
    model.addField(rt::TrackField::Artist, false);

    model.loadFirstTrackField(rt::TrackField::Title, textRaw("Same"));
    model.loadFirstTrackField(rt::TrackField::Artist, textRaw("Original Artist"));
    CHECK_FALSE(model.tryMergeTrackField(rt::TrackField::Title, textRaw("Same")));

    model.setFieldInput(rt::TrackField::Title, textEdit("Together"));
    REQUIRE(model.buildPatch().optTitle == "Together");
    model.setFieldInput(rt::TrackField::Title, textEdit("Same"));
    model.setFieldInput(rt::TrackField::Artist, textEdit("Changed Artist"));

    CHECK_FALSE(model.canSave());

    auto const patch = model.buildPatch();
    CHECK_FALSE(patch.optTitle);
    CHECK_FALSE(patch.optArtist);
  }

  TEST_CASE("TrackPropertiesFormModel - later input replaces the draft without changing the captured title")
  {
    auto model = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 1};
    model.addField(rt::TrackField::Title, true);
    model.loadFirstTrackField(rt::TrackField::Title, textRaw("Original"));
    model.setFieldInput(rt::TrackField::Title, textEdit("First draft"));
    REQUIRE(model.buildPatch().optTitle == "First draft");

    model.setFieldInput(rt::TrackField::Title, textEdit("Later"));
    CHECK(model.buildPatch().optTitle == "Later");
    CHECK(model.rowView(rt::TrackField::Title).text == "Original");

    model.setFieldInput(rt::TrackField::Title, textEdit("Original"));
    CHECK_FALSE(model.canSave());
    CHECK_FALSE(model.buildPatch().optTitle);
  }
} // namespace ao::uimodel::test
