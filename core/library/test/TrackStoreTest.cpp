// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include <ao/library/TrackStore.h>

#include "library/TrackWrite.h"
#include "library/test/StoreWriterTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackStoreTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/TrackBuilder.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace ao::library::test
{
  namespace
  {
    TrackBuilder makeBuilder(TrackSpec const& spec)
    {
      auto builder = TrackBuilder::makeEmpty();
      applyTrackSpec(builder, spec);
      return builder;
    }

    TrackId addCommittedTrack(MusicLibrary& library, TrackSpec const& spec)
    {
      return createCommittedTrack(library, makeBuilder(spec));
    }

    std::string dictionaryText(MusicLibrary const& library, DictionaryId id)
    {
      return std::string{library.dictionary().getOrDefault(id)};
    }
  } // namespace

  TEST_CASE("TrackStore - create and read")
  {
    auto fixture = TrackStoreFixture{};
    auto const id = addCommittedTrack(fixture.library,
                                      TrackSpec{
                                        .title = "First track",
                                        .artist = "First artist",
                                        .album = "First album",
                                        .year = 2024,
                                        .trackNumber = 2,
                                        .trackTotal = 11,
                                        .duration = std::chrono::minutes{3},
                                      });

    auto const rtxn = fixture.library.readTransaction();
    auto const reader = fixture.store.reader(rtxn);
    auto it = reader.begin();
    REQUIRE(it != reader.end());
    auto&& [readId, readView] = *it;
    CHECK(readId == id);
    CHECK(readView.isHotValid());
    CHECK(readView.isColdValid());
    CHECK(readView.metadata().title() == "First track");
    CHECK(dictionaryText(fixture.library, readView.metadata().artistId()) == "First artist");
    CHECK(dictionaryText(fixture.library, readView.metadata().albumId()) == "First album");
    CHECK(readView.metadata().year() == 2024);
    CHECK(readView.property().duration() == std::chrono::minutes{3});
    CHECK(readView.metadata().trackNumber() == 2);
    CHECK(readView.metadata().trackTotal() == 11);
    ++it;
    CHECK(it == reader.end());
  }

  TEST_CASE("TrackStore - read by id")
  {
    auto fixture = TrackStoreFixture{};
    auto const id = addCommittedTrack(fixture.library,
                                      TrackSpec{
                                        .title = "Lookup track",
                                        .artist = "Lookup artist",
                                        .year = 1999,
                                        .trackNumber = 5,
                                        .duration = std::chrono::minutes{4},
                                      });

    auto const rtxn = fixture.library.readTransaction();
    auto optFound = fixture.store.reader(rtxn).get(id);
    REQUIRE(optFound);
    CHECK(optFound->isHotValid());
    CHECK(optFound->isColdValid());
    CHECK(optFound->metadata().title() == "Lookup track");
    CHECK(dictionaryText(fixture.library, optFound->metadata().artistId()) == "Lookup artist");
    CHECK(optFound->metadata().year() == 1999);
    CHECK(optFound->property().duration() == std::chrono::minutes{4});
    CHECK(optFound->metadata().trackNumber() == 5);
  }

  TEST_CASE("TrackStore - update")
  {
    auto fixture = TrackStoreFixture{};
    auto const id = addCommittedTrack(
      fixture.library, TrackSpec{.title = "Before", .artist = "Before artist", .duration = std::chrono::minutes{3}});

    {
      auto wtxn = writeTransaction(fixture.library);
      auto const replacement = TrackSpec{.title = "After", .artist = "After artist", .album = "After album"};
      auto const builder = makeBuilder(replacement);
      auto preparedRes = physicalPrepareHotTrack(builder, wtxn);
      REQUIRE(preparedRes);
      auto writer = physicalWriter(fixture.store, wtxn);
      REQUIRE(updatePreparedHotTrackRecord(writer, id, *preparedRes));
      REQUIRE(wtxn.commit());
    }

    auto const rtxn = fixture.library.readTransaction();
    auto optView = fixture.store.reader(rtxn).get(id);
    REQUIRE(optView);
    CHECK(optView->metadata().title() == "After");
    CHECK(dictionaryText(fixture.library, optView->metadata().artistId()) == "After artist");
    CHECK(dictionaryText(fixture.library, optView->metadata().albumId()) == "After album");
    CHECK(optView->property().duration() == std::chrono::minutes{3});
  }

  TEST_CASE("TrackStore - delete")
  {
    auto fixture = TrackStoreFixture{};
    auto const id = addCommittedTrack(
      fixture.library, TrackSpec{.title = "Removed", .artist = "Removed artist", .duration = std::chrono::minutes{2}});

    auto wtxn = writeTransaction(fixture.library);
    REQUIRE(physicalWriter(fixture.store, wtxn).tryRemove(id));
    REQUIRE(wtxn.commit());

    auto const rtxn = fixture.library.readTransaction();
    auto const reader = fixture.store.reader(rtxn);
    CHECK_FALSE(reader.get(id).has_value());
    auto it = reader.begin();
    CHECK(it == reader.end());
  }

  TEST_CASE("TrackStore - create multiple tracks unique IDs")
  {
    auto fixture = TrackStoreFixture{};
    auto wtxn = writeTransaction(fixture.library);
    auto const id1 =
      requireCreate(fixture.library, wtxn, makeBuilder(TrackSpec{.title = "One", .uri = "one.flac", .trackNumber = 1}));
    auto const id2 =
      requireCreate(fixture.library, wtxn, makeBuilder(TrackSpec{.title = "Two", .uri = "two.flac", .trackNumber = 2}));
    auto const id3 = requireCreate(
      fixture.library, wtxn, makeBuilder(TrackSpec{.title = "Three", .uri = "three.flac", .trackNumber = 3}));
    REQUIRE(wtxn.commit());

    CHECK(id1 != id2);
    CHECK(id2 != id3);
    CHECK(id1 != id3);

    auto const rtxn = fixture.library.readTransaction();
    auto const reader = fixture.store.reader(rtxn);
    auto collectedIds = std::vector<TrackId>{};
    auto collectedTrackNumbers = std::vector<std::uint16_t>{};

    for (auto it = reader.begin(); it != reader.end(); ++it)
    {
      auto&& [trackId, trackView] = *it;
      collectedIds.push_back(trackId);
      collectedTrackNumbers.push_back(trackView.metadata().trackNumber());
    }

    CHECK(collectedIds == std::vector<TrackId>{id1, id2, id3});
    CHECK(collectedTrackNumbers == std::vector<std::uint16_t>{1, 2, 3});
  }

  TEST_CASE("TrackStore - unified TrackView iteration")
  {
    auto fixture = TrackStoreFixture{};
    auto ids = std::vector<TrackId>{};
    auto expectedArtists = std::vector<std::string>{};

    for (std::int32_t i = 0; i < 3; ++i)
    {
      auto const artist = std::format("Artist {}", 10 + i);
      expectedArtists.push_back(artist);
      ids.push_back(addCommittedTrack(fixture.library,
                                      TrackSpec{
                                        .artist = artist,
                                        .uri = std::format("track_{}.flac", i),
                                        .trackNumber = static_cast<std::uint16_t>(i + 1),
                                      }));
    }

    auto const rtxn = fixture.library.readTransaction();
    auto const reader = fixture.store.reader(rtxn);
    auto collectedIds = std::vector<TrackId>{};
    auto collectedArtists = std::vector<std::string>{};
    auto collectedTrackNumbers = std::vector<std::uint16_t>{};

    for (auto it = reader.begin(); it != reader.end(); ++it)
    {
      auto&& [trackId, trackView] = *it;
      collectedIds.push_back(trackId);
      collectedArtists.push_back(dictionaryText(fixture.library, trackView.metadata().artistId()));
      collectedTrackNumbers.push_back(trackView.metadata().trackNumber());
    }

    CHECK(collectedIds == ids);
    CHECK(collectedArtists == expectedArtists);
    CHECK(collectedTrackNumbers == std::vector<std::uint16_t>{1, 2, 3});
  }

  TEST_CASE("TrackStore - visitTracks preserves arbitrary request order and duplicates")
  {
    auto fixture = TrackStoreFixture{};
    auto wtxn = writeTransaction(fixture.library);
    auto const id1 = requireCreate(fixture.library, wtxn, makeBuilder(TrackSpec{.title = "One", .uri = "one.flac"}));
    auto const id2 = requireCreate(fixture.library, wtxn, makeBuilder(TrackSpec{.title = "Two", .uri = "two.flac"}));
    auto const id3 =
      requireCreate(fixture.library, wtxn, makeBuilder(TrackSpec{.title = "Three", .uri = "three.flac"}));
    REQUIRE(wtxn.commit());

    auto const missingId = TrackId{id3.raw() + 1};
    auto const requested = std::vector{id3, missingId, id1, id3, id2};
    auto visitedIds = std::vector<TrackId>{};
    auto titles = std::vector<std::string_view>{};
    auto const rtxn = fixture.library.readTransaction();
    auto const reader = fixture.store.reader(rtxn);

    reader.visitTracks(requested,
                       TrackStore::Reader::LoadMode::Hot,
                       [&](TrackId id, TrackView const& view)
                       {
                         visitedIds.push_back(id);
                         titles.push_back(view.metadata().title());
                       });

    CHECK(visitedIds == std::vector<TrackId>{id3, id1, id3, id2});
    CHECK(titles == std::vector<std::string_view>{"Three", "One", "Three", "Two"});
  }

  TEST_CASE("TrackStore - visitTracks skips missing IDs in ascending dense requests")
  {
    auto fixture = TrackStoreFixture{};
    auto wtxn = writeTransaction(fixture.library);
    auto const id1 = requireCreate(fixture.library, wtxn, makeBuilder(TrackSpec{.title = "One", .uri = "one.flac"}));
    auto const id2 = requireCreate(fixture.library, wtxn, makeBuilder(TrackSpec{.title = "Two", .uri = "two.flac"}));
    auto const id3 =
      requireCreate(fixture.library, wtxn, makeBuilder(TrackSpec{.title = "Three", .uri = "three.flac"}));
    REQUIRE(wtxn.commit());

    auto const missingId = TrackId{id3.raw() + 1};
    auto const requested = std::vector{id1, id2, id3, missingId};
    auto visitedIds = std::vector<TrackId>{};
    auto const rtxn = fixture.library.readTransaction();
    auto const reader = fixture.store.reader(rtxn);

    reader.visitTracks(requested,
                       TrackStore::Reader::LoadMode::Both,
                       [&](TrackId id, TrackView const& view)
                       {
                         REQUIRE(view.isHotValid());
                         REQUIRE(view.isColdValid());
                         visitedIds.push_back(id);
                       });

    CHECK(visitedIds == std::vector<TrackId>{id1, id2, id3});
  }

  TEST_CASE("TrackStore - visitTracks seeks a dense ascending request that starts mid-table")
  {
    auto fixture = TrackStoreFixture{};
    auto wtxn = writeTransaction(fixture.library);
    auto ids = std::vector<TrackId>{};

    for (std::int32_t index = 0; index < 16; ++index)
    {
      auto const title = std::format("Track {}", index);
      ids.push_back(requireCreate(
        fixture.library, wtxn, makeBuilder(TrackSpec{.title = title, .uri = std::format("track-{}.flac", index)})));
    }

    REQUIRE(wtxn.commit());

    // Three requested IDs inside a four-key span in a 16-row table are sparse
    // relative to the whole table (3 < 16 / 4) but dense across their key span,
    // exercising the lowerBound cursor-scan path across all load modes.
    auto const requested = std::vector{ids[8], ids[9], ids[11]};
    auto const mode = GENERATE(
      TrackStore::Reader::LoadMode::Hot, TrackStore::Reader::LoadMode::Cold, TrackStore::Reader::LoadMode::Both);
    auto visitedIds = std::vector<TrackId>{};
    auto const rtxn = fixture.library.readTransaction();
    auto const reader = fixture.store.reader(rtxn);

    reader.visitTracks(requested,
                       mode,
                       [&](TrackId id, TrackView const& view)
                       {
                         visitedIds.push_back(id);
                         auto const index = std::ranges::find(ids, id) - ids.begin();

                         if (mode != TrackStore::Reader::LoadMode::Cold)
                         {
                           REQUIRE(view.isHotValid());
                           CHECK(view.metadata().title() == std::format("Track {}", index));
                         }

                         if (mode != TrackStore::Reader::LoadMode::Hot)
                         {
                           REQUIRE(view.isColdValid());
                           CHECK(view.property().uri() == std::format("track-{}.flac", index));
                         }
                       });

    CHECK(visitedIds == requested);
  }

  TEST_CASE("TrackStore - visitTracks scans past a missing first ID and across an interior gap")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto ids = std::vector<TrackId>{};

    for (std::int32_t index = 0; index < 16; ++index)
    {
      ids.emplace_back(addTrack(
        library, TrackSpec{.title = std::format("Track {}", index), .uri = std::format("track-{}.flac", index)}));
    }

    // Deleting row 10 opens an interior gap inside later spans and leaves a
    // request starting at that ID without its first stored row.
    {
      auto removal = writeTransaction(library);
      auto const removeRes = removal.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          auto const removedRes = write.tracks().remove(ids[10]);
          REQUIRE(removedRes);
          REQUIRE(*removedRes);
          return {};
        });
      REQUIRE(removeRes);
      REQUIRE(removal.commit());
    }

    auto const mode = GENERATE(
      TrackStore::Reader::LoadMode::Hot, TrackStore::Reader::LoadMode::Cold, TrackStore::Reader::LoadMode::Both);
    auto const rtxn = library.readTransaction();
    auto const reader = library.tracks().reader(rtxn);

    // The cursor seek lands on a stored row past the missing first request;
    // the merge must skip the missing request without terminating the scan.
    auto const missingFirstRequested = std::vector{ids[10], ids[12], ids[14]};
    auto missingFirstVisits = std::vector<TrackId>{};
    reader.visitTracks(missingFirstRequested,
                       mode,
                       [&](TrackId id, TrackView const& view)
                       {
                         if (mode != TrackStore::Reader::LoadMode::Cold)
                         {
                           REQUIRE(view.isHotValid());
                         }

                         if (mode != TrackStore::Reader::LoadMode::Hot)
                         {
                           REQUIRE(view.isColdValid());
                         }

                         missingFirstVisits.push_back(id);
                       });
    CHECK(missingFirstVisits == std::vector<TrackId>{ids[12], ids[14]});

    // An interior gap must neither stop the scan early nor duplicate visits
    // around the hole.
    auto const gappedRequested = std::vector{ids[8], ids[10], ids[12]};
    auto gappedVisits = std::vector<TrackId>{};
    reader.visitTracks(gappedRequested,
                       mode,
                       [&](TrackId id, TrackView const& view)
                       {
                         if (mode != TrackStore::Reader::LoadMode::Cold)
                         {
                           REQUIRE(view.isHotValid());
                         }

                         if (mode != TrackStore::Reader::LoadMode::Hot)
                         {
                           REQUIRE(view.isColdValid());
                         }

                         gappedVisits.push_back(id);
                       });
    CHECK(gappedVisits == std::vector<TrackId>{ids[8], ids[12]});
  }

  TEST_CASE("TrackStore - shouldUseTrackCursorScan decides the scan path from the request shape")
  {
    auto const idsOf = [](std::initializer_list<std::uint32_t> keys)
    { return std::vector<TrackId>{keys.begin(), keys.end()}; };
    auto const consecutive = [](std::uint32_t first, std::uint32_t count)
    {
      auto ids = std::vector<TrackId>{};
      ids.reserve(count);

      for (std::uint32_t offset = 0; offset < count; ++offset)
      {
        ids.emplace_back(first + offset);
      }

      return ids;
    };

    // A 100-row table whose keys are dense from zero.
    constexpr std::size_t kRowCount = 100;

    // Empty, single-ID, non-ascending, and duplicate requests use point
    // lookups; an empty table never scans.
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({}), kRowCount));
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({5}), kRowCount));
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({9, 1}), kRowCount));
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({1, 1}), kRowCount));
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({1, 3, 2}), kRowCount));
    CHECK_FALSE(shouldUseTrackCursorScan(consecutive(0, 100), 0));

    // The whole table and a dense chunk of it qualify.
    CHECK(shouldUseTrackCursorScan(consecutive(0, 100), kRowCount));
    CHECK(shouldUseTrackCursorScan(consecutive(20, 40), kRowCount));

    // The density threshold is a quarter of the rows the key span can visit:
    // two adjacent keys clear it, wider sparse selections do not.
    CHECK(shouldUseTrackCursorScan(consecutive(0, 2), kRowCount));
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({0, 8}), kRowCount));
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({10, 20, 30, 40}), kRowCount));

    // The visited bound clamps to the row count: this span covers 991 keys but
    // the 10-row table can only yield 10 rows, so three requests clear the
    // ceil(10 / 4) threshold. Without the clamp the 991-key span would demand
    // 248 requests and the decision would flip.
    CHECK(shouldUseTrackCursorScan(idsOf({10, 500, 1000}), 10));
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({10, 500, 1000}), 1'000));

    // A span covering the whole uint32 key space (2^32 keys) cannot wrap: a
    // 32-bit intermediate would turn it into 0 and accept this sparse request.
    CHECK_FALSE(shouldUseTrackCursorScan(idsOf({0, 0xFFFF'FFFFU}), kRowCount));
  }
} // namespace ao::library::test
