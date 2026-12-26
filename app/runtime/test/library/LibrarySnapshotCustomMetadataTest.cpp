// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <format>
#include <optional>
#include <string>

namespace ao::rt::test
{
  using namespace ao::test;

  TEST_CASE("LibrarySnapshot - custom metadata values read owning per-key state under one transaction")
  {
    auto const tempDir = ao::test::TempDir{};
    auto storage = library::test::makeTestMusicLibrary(tempDir.path(), LibraryPaths{tempDir.path()}.databasePath());
    auto const trackId = library::test::addTrackWithUniqueFixtureUri(
      storage, {.title = "Song", .uri = "song.flac", .customMetadata = {{"Mood", "Old"}, {"Notes", ""}}});
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto commands = LibraryCommandsFixture{storage, changes, executor};
    auto const& library = commands.library();

    SECTION("the owning value outlives the snapshot and its read transaction")
    {
      STATIC_REQUIRE(std::same_as<decltype(library.snapshot().trackCustomMetadataValue(trackId, "Mood")),
                                  std::optional<std::string>>);
      auto const optValue = library.snapshot().trackCustomMetadataValue(trackId, "Mood");
      REQUIRE(optValue);
      CHECK(*optValue == "Old");
    }

    SECTION("an empty stored value stays engaged while missing keys and tracks read absent")
    {
      auto const snapshot = library.snapshot();

      auto const optEmpty = snapshot.trackCustomMetadataValue(trackId, "Notes");
      REQUIRE(optEmpty);
      CHECK(optEmpty->empty());
      CHECK_FALSE(snapshot.trackCustomMetadataValue(trackId, "Absent").has_value());
      CHECK_FALSE(snapshot.trackCustomMetadataValue(TrackId{999999}, "Mood").has_value());
    }

    SECTION("a captured revision keeps the old value while a newer snapshot sees the writer's update")
    {
      auto const oldSnapshot = library.snapshot();
      auto const optBefore = oldSnapshot.trackCustomMetadataValue(trackId, "Mood");
      REQUIRE(optBefore);
      CHECK(*optBefore == "Old");

      auto patch = MetadataPatch{};
      patch.customUpdates["Mood"] = std::string{"New"};
      REQUIRE(commands.updateMetadata(std::array{trackId}, patch));

      auto const optRetained = oldSnapshot.trackCustomMetadataValue(trackId, "Mood");
      REQUIRE(optRetained);
      CHECK(*optRetained == "Old");

      auto const fresh = library.snapshot();
      CHECK(fresh.revision() == oldSnapshot.revision() + 1);
      auto const optUpdated = fresh.trackCustomMetadataValue(trackId, "Mood");
      REQUIRE(optUpdated);
      CHECK(*optUpdated == "New");
    }

    SECTION("missing lookups do not mutate the dictionary")
    {
      auto const sizeBefore = storage.dictionary().size();
      auto const generationBefore = storage.dictionary().generation();

      {
        auto const snapshot = library.snapshot();
        auto const revisionBefore = snapshot.revision();
        CHECK_FALSE(snapshot.trackCustomMetadataValue(trackId, "Absent").has_value());
        CHECK_FALSE(snapshot.trackCustomMetadataValue(TrackId{999999}, "Mood").has_value());
        CHECK_FALSE(snapshot.trackCustomMetadataValue(TrackId{999999}, "Never interned key").has_value());
        CHECK(snapshot.revision() == revisionBefore);
      }

      CHECK(storage.dictionary().size() == sizeBefore);
      CHECK(storage.dictionary().generation() == generationBefore);
    }
  }

  TEST_CASE("LibrarySnapshot - custom metadata distinguishes empty and absent values at 63 and 64 entries")
  {
    auto const count = GENERATE(63U, 64U);
    auto storage = MusicLibraryFixture{};
    auto spec = library::test::TrackSpec{.tags = {"TagOnly"}, .customMetadata = {{"Notes", ""}}};

    for (std::size_t index = 1; index < count - 1; ++index)
    {
      spec.customMetadata.emplace_back(std::format("Key{}", index), "Other");
    }

    spec.customMetadata.emplace_back("Mood", "Calm");
    auto const trackId = storage.addTrack(spec);
    auto changes = makeStateOnlyLibraryChanges(storage.library());
    auto commands = LibraryCommandsFixture{storage.library(), changes};
    auto const snapshot = commands.library().snapshot();

    REQUIRE(storage.library().dictionary().findId("TagOnly"));
    CHECK_FALSE(snapshot.trackCustomMetadataValue(trackId, "TagOnly"));
    CHECK(snapshot.trackCustomMetadataValue(trackId, "Notes") == "");
    CHECK(snapshot.trackCustomMetadataValue(trackId, "Mood") == "Calm");
  }
} // namespace ao::rt::test
