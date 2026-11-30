// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "test/MessageCatalogTestSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackWriter.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/property/TrackPropertiesFormModel.h>
#include <ao/uimodel/library/property/TrackPropertiesFormSpec.h>
#include <ao/uimodel/library/track/TrackAuthoring.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ao::uimodel::test
{
  namespace
  {
    struct BaselineFixture final
    {
      rt::test::MusicLibraryFixture storage{};
      rt::LibraryChanges changes{rt::test::makeStateOnlyLibraryChanges(storage.library())};
      rt::test::LibraryCommandsFixture commands{storage.library(), changes};

      TrackId addTrack(library::test::TrackSpec const& spec) { return commands.addTrack(spec); }
    };

    TrackFieldEditValue textEdit(std::string value)
    {
      return TrackFieldEditValue{std::in_place_type<std::string>, std::move(value)};
    }

    TrackFieldEditValue numberEdit(std::uint16_t const value)
    {
      return TrackFieldEditValue{std::in_place_type<std::uint16_t>, value};
    }
  } // namespace

  TEST_CASE("loadTrackPropertiesFormBaseline aggregates common and mixed standard fields")
  {
    auto fixture = BaselineFixture{};
    auto const firstId = fixture.addTrack({.title = "Same", .album = "First", .uri = "first.flac"});
    auto const secondId = fixture.addTrack({.title = "Same", .album = "Second", .uri = "second.flac"});
    auto const ids = std::array{firstId, secondId};
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = fixture.commands.library().snapshot();

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, ids, spec, form));

    auto const title = form.rowView(rt::TrackField::Title);
    CHECK_FALSE(title.mixed);
    CHECK(title.text == "Same");
    CHECK(title.editable);

    auto const album = form.rowView(rt::TrackField::Album);
    CHECK(album.mixed);
    CHECK(album.editable);
  }

  TEST_CASE("loadTrackPropertiesFormBaseline captures read-only segment rows and clears them on another selection")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto segment = library::TrackBuilder::makeEmpty();
    segment.metadata().title("Segment").trackNumber(4);
    segment.property()
      .uri("carrier.flac")
      .sampleRate(SampleRate{192000})
      .segment(library::TrackSegment{.startFrame = 192, .frameCount = 192, .ordinal = 9});
    auto const tracks = std::array{segment};
    auto ids = std::vector<TrackId>{};

    {
      // Seed Core before runtime adoption claims the exclusive writer session.
      auto transaction = library::test::writeTransaction(storage.library());
      auto createdRes = transaction.apply(
        [&](library::LibraryWrite& write)
        { return write.tracks().createCarrier(tracks, library::FileManifestBuilder::makeEmpty(), 384); });
      REQUIRE(createdRes);
      ids = *createdRes;
      REQUIRE(transaction.commit());
    }

    auto changes = rt::test::makeStateOnlyLibraryChanges(storage.library());
    auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes};
    auto const wholeId = commands.addTrack({.title = "Whole", .uri = "whole.flac"});
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = commands.library().snapshot();
    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, ids, spec, form));
    REQUIRE(form.segmentRows().size() == 3);
    CHECK(form.segmentRows()[0].text == "9");
    CHECK(form.segmentRows()[1].text == "0:00.001");
    CHECK(form.segmentRows()[2].text == "0:00.002");
    CHECK(form.rowView(rt::TrackField::TrackNumber).text == "4");
    CHECK_FALSE(form.canSave());
    CHECK(form.buildPatch().customUpdates.empty());

    auto const mixed = std::array{ids.front(), wholeId};
    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, mixed, spec, form));
    CHECK(form.segmentRows().empty());
    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{wholeId}, spec, form));
    CHECK(form.segmentRows().empty());
    CHECK_FALSE(form.canSave());
  }

  TEST_CASE("loadTrackPropertiesFormBaseline preserves empty text and numeric zero values")
  {
    auto fixture = BaselineFixture{};
    auto const firstId = fixture.addTrack({.title = "", .uri = "first.flac", .year = 0});
    auto const secondId = fixture.addTrack({.title = "", .uri = "second.flac", .year = 0});
    auto const datedId = fixture.addTrack({.title = "Dated", .uri = "dated.flac", .year = 1999});
    auto const ids = std::array{firstId, secondId};
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = fixture.commands.library().snapshot();

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, ids, spec, form));

    auto const title = form.rowView(rt::TrackField::Title);
    CHECK_FALSE(title.mixed);
    CHECK(title.text.empty());

    auto const year = form.rowView(rt::TrackField::Year);
    CHECK_FALSE(year.mixed);
    CHECK(year.text.empty());

    // Single-target empty input is a replacement, compared with the captured value.
    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{firstId}, spec, form));
    form.setFieldInput(rt::TrackField::Title, textEdit(""));
    form.setFieldInput(rt::TrackField::Year, numberEdit(0));
    auto const unchanged = form.buildPatch();
    CHECK_FALSE(unchanged.optTitle);
    CHECK_FALSE(unchanged.optYear);
    CHECK_FALSE(form.canSave());

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{datedId}, spec, form));
    form.setFieldInput(rt::TrackField::Title, textEdit(""));
    form.setFieldInput(rt::TrackField::Year, numberEdit(0));
    auto const erased = form.buildPatch();
    CHECK(erased.optTitle == "");
    CHECK(erased.optYear == 0);
  }

  TEST_CASE("loadTrackPropertiesFormBaseline keeps read-only rows out of patches")
  {
    auto fixture = BaselineFixture{};
    auto const trackId = fixture.addTrack({.title = "Track", .uri = "readonly.flac"});
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = fixture.commands.library().snapshot();

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{trackId}, spec, form));
    form.setFieldInput(rt::TrackField::FilePath, textEdit("replacement.flac"));

    auto const view = form.rowView(rt::TrackField::FilePath);
    CHECK_FALSE(view.editable);
    CHECK(view.text == std::get<std::string>(snapshot.trackField(trackId, rt::TrackField::FilePath)));
    CHECK_FALSE(form.canSave());
    auto const patch = form.buildPatch();
    CHECK_FALSE(patch.optTitle);
    CHECK(patch.customUpdates.empty());
  }

  TEST_CASE("loadTrackPropertiesFormBaseline preserves mixed fields until an explicit override")
  {
    auto fixture = BaselineFixture{};
    auto const firstId = fixture.addTrack({.title = "First", .uri = "first.flac"});
    auto const secondId = fixture.addTrack({.title = "Second", .uri = "second.flac"});
    auto const ids = std::array{firstId, secondId};
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = fixture.commands.library().snapshot();

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, ids, spec, form));
    CHECK(form.rowView(rt::TrackField::Title).mixed);
    CHECK_FALSE(form.buildPatch().optTitle);

    form.setFieldInput(rt::TrackField::Title, textEdit("Replacement"));
    auto const patch = form.buildPatch();
    REQUIRE(patch.optTitle);
    CHECK(*patch.optTitle == "Replacement");
  }

  TEST_CASE("loadTrackPropertiesFormBaseline rejects incomplete targets without changing the form")
  {
    auto fixture = BaselineFixture{};
    auto const trackId = fixture.addTrack({.title = "Original", .uri = "present.flac"});
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = fixture.commands.library().snapshot();
    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{trackId}, spec, form));
    form.setFieldInput(rt::TrackField::Title, textEdit("Pending"));

    SECTION("the first target is missing")
    {
      auto const ids = std::array{TrackId{999998}, trackId};
      auto const res = loadTrackPropertiesFormBaseline(snapshot, ids, spec, form);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotFound);
    }

    SECTION("a later target is missing")
    {
      auto const ids = std::array{trackId, TrackId{999999}};
      auto const res = loadTrackPropertiesFormBaseline(snapshot, ids, spec, form);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotFound);
    }

    SECTION("the target sequence is empty")
    {
      auto const res = loadTrackPropertiesFormBaseline(snapshot, std::span<TrackId const>{}, spec, form);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    REQUIRE(form.buildPatch().optTitle);
    CHECK(*form.buildPatch().optTitle == "Pending");
    CHECK(form.rowView(rt::TrackField::Title).text == "Original");
  }

  TEST_CASE("TrackPropertiesFormModel - only a successful baseline load changes the scope of empty input")
  {
    auto fixture = BaselineFixture{};
    auto const trackId = fixture.addTrack({.title = "Original", .uri = "present.flac"});
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = fixture.commands.library().snapshot();
    auto const field = rt::TrackField::Title;

    CHECK(form.targetCount() == 0);

    // The bound sequence retains duplicates: even a common value can be a batch baseline.
    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{trackId, trackId}, spec, form));
    CHECK(form.targetCount() == 2);
    form.setFieldInput(field, textEdit("Replacement"));
    REQUIRE_FALSE(loadTrackPropertiesFormBaseline(snapshot, std::array{TrackId{999999}}, spec, form));
    CHECK(form.targetCount() == 2);
    CHECK(form.buildPatch().optTitle == "Replacement");
    form.setFieldInput(field, textEdit(""));
    CHECK_FALSE(form.buildPatch().optTitle);

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{trackId}, spec, form));
    CHECK(form.targetCount() == 1);
    form.setFieldInput(field, textEdit(""));
    CHECK(form.buildPatch().optTitle == "");

    form.clear();
    CHECK(form.targetCount() == 0);
    form.addField(field, true);
    form.loadFirstTrackField(field, std::string{"Unbound"});
    form.setFieldInput(field, textEdit("Not a replacement"));
    CHECK_FALSE(form.buildPatch().optTitle);
    form.clearFieldEdit(field);
    CHECK_FALSE(form.buildPatch().optTitle);
  }

  TEST_CASE("loadTrackPropertiesFormBaseline replaces prepopulated edits on a repeated successful load")
  {
    auto fixture = BaselineFixture{};
    auto const firstId = fixture.addTrack({.title = "First", .uri = "first.flac"});
    auto const secondId = fixture.addTrack({.title = "Second", .uri = "second.flac"});
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = fixture.commands.library().snapshot();

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{firstId}, spec, form));
    form.setFieldInput(rt::TrackField::Title, textEdit("Pending"));
    REQUIRE(form.buildPatch().optTitle == "Pending");

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, std::array{secondId}, spec, form));
    CHECK(form.rowView(rt::TrackField::Title).text == "Second");
    CHECK_FALSE(form.rowView(rt::TrackField::Title).mixed);
    CHECK_FALSE(form.canSave());
  }

  TEST_CASE("loadTrackPropertiesFormBaseline aggregates duplicate targets without changing common or mixed values")
  {
    auto fixture = BaselineFixture{};
    auto const firstId = fixture.addTrack({.title = "First", .uri = "first.flac"});
    auto const secondId = fixture.addTrack({.title = "Second", .uri = "second.flac"});
    auto const spec = buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto form = TrackPropertiesFormModel{ao::test::englishMessageCatalog()};
    auto snapshot = fixture.commands.library().snapshot();
    auto const duplicateIds = std::array{secondId, secondId, secondId};

    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, duplicateIds, spec, form));
    CHECK(form.targetCount() == 3);
    CHECK(form.rowView(rt::TrackField::Title).text == "Second");
    CHECK_FALSE(form.rowView(rt::TrackField::Title).mixed);
    form.setFieldInput(rt::TrackField::Title, textEdit("Second"));
    CHECK_FALSE(form.canSave());

    auto const orderedIds = std::array{secondId, firstId, secondId};
    REQUIRE(loadTrackPropertiesFormBaseline(snapshot, orderedIds, spec, form));
    CHECK(form.rowView(rt::TrackField::Title).mixed);
  }
} // namespace ao::uimodel::test
