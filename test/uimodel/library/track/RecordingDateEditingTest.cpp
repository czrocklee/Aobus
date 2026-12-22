// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include <ao/library/RecordingDate.h>
#include <ao/rt/TrackMutation.h>
#include <ao/uimodel/field/TrackFieldFormatter.h>
#include <ao/uimodel/library/property/TrackPropertiesFormModel.h>
#include <ao/uimodel/library/track/TrackAuthoring.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string_view>

namespace ao::uimodel::test
{
  TEST_CASE("RecordingDateEditing - editor syntax trims only the boundary and retains exact precision")
  {
    for (auto const text : std::array<std::string_view, 3>{"1981", "1981-05", "1981-05-12"})
    {
      auto const editRes = parseRecordingDateEditValue(text);
      REQUIRE(editRes);
      auto patch = rt::MetadataPatch{};
      REQUIRE(tryWriteTrackFieldPatch(patch, rt::TrackField::RecordingDate, *editRes));
      REQUIRE(patch.optRecordingDate);
      CHECK(library::formatRecordingDate(*patch.optRecordingDate) == text);
      CHECK(formatTrackFieldRawValue(ao::test::englishMessageCatalog(),
                                     rt::TrackField::RecordingDate,
                                     rt::TrackFieldRawValue{*patch.optRecordingDate}) == text);
    }

    auto const trimmedRes = parseRecordingDateEditValue(" \t1981-05-12\r\n");
    REQUIRE(trimmedRes);
    CHECK(std::get<library::RecordingDate>(*trimmedRes) == library::RecordingDate{1981, 5, 12});
    auto const clearRes = parseRecordingDateEditValue(" \t\n");
    REQUIRE(clearRes);
    CHECK(std::get<library::RecordingDate>(*clearRes) == library::RecordingDate{});

    for (auto const text :
         std::array<std::string_view, 6>{"0000", "1981-5", "1981-02-29", "1981 -05", "1981-00", "1981-05-12x"})
    {
      CHECK_FALSE(parseRecordingDateEditValue(text));
    }

    auto patch = rt::MetadataPatch{};
    CHECK_FALSE(tryWriteTrackFieldPatch(patch, rt::TrackField::RecordingDate, makeTextEditValue("1981")));
    CHECK_FALSE(tryWriteTrackFieldPatch(
      patch, rt::TrackField::RecordingDate, TrackFieldEditValue{library::RecordingDate{0, 1, 0}}));
    CHECK_FALSE(patch.optRecordingDate);
  }

  TEST_CASE("RecordingDateEditing - single-track input can refine or erase a year-only date")
  {
    auto const field = rt::TrackField::RecordingDate;
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 1};
    form.addField(field, true);
    form.loadFirstTrackField(field, library::RecordingDate{1981, 0, 0});
    CHECK(form.rowView(field).text == "1981");
    CHECK_FALSE(form.canSave());
    form.setFieldInput(field, library::RecordingDate{1981, 5, 12});
    CHECK(form.canSave());
    CHECK(form.buildPatch().optRecordingDate == library::RecordingDate{1981, 5, 12});
    form.setFieldInput(field, library::RecordingDate{});
    CHECK(form.buildPatch().optRecordingDate == library::RecordingDate{});
  }

  TEST_CASE("RecordingDateEditing - mixed precision is retained until replacement or a named clear")
  {
    auto const field = rt::TrackField::RecordingDate;
    auto const yearOnly = library::RecordingDate{1981, 0, 0};
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 2};
    form.addField(field, true);
    form.loadFirstTrackField(field, yearOnly);
    REQUIRE(form.tryMergeTrackField(field, library::RecordingDate{1981, 5, 12}));
    CHECK(form.rowView(field).mixed);
    CHECK_FALSE(form.buildPatch().optRecordingDate);
    form.setFieldInput(field, yearOnly);
    CHECK(form.buildPatch().optRecordingDate == yearOnly);
    form.setFieldInput(field, library::RecordingDate{});
    CHECK_FALSE(form.buildPatch().optRecordingDate);
    form.clearFieldEdit(field);
    CHECK(form.buildPatch().optRecordingDate == library::RecordingDate{});
  }

  TEST_CASE("RecordingDateEditing - erasing an already absent single-track date leaves no patch")
  {
    auto const field = rt::TrackField::RecordingDate;
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog(), 1};
    form.addField(field, true);
    form.loadFirstTrackField(field, rt::TrackFieldRawValue{});
    form.setFieldInput(field, library::RecordingDate{});
    CHECK_FALSE(form.canSave());
    CHECK_FALSE(form.buildPatch().optRecordingDate);
  }
} // namespace ao::uimodel::test
