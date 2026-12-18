// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/library/PlayStatsStore.h>

#include "test/TestFixtureSupport.h"
#include "test/library/MusicLibraryTestSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/PlayStatsLayout.h>
#include <ao/library/PlayStatsWriter.h>
#include <ao/library/WriteTransaction.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <expected>
#include <optional>

namespace ao::library::test
{
  namespace
  {
    using Instant = std::chrono::sys_time<std::chrono::milliseconds>;

    constexpr auto kPlayed =
      PlayStats{.playCount = 3, .lastPlayedTime = Instant{std::chrono::milliseconds{1'700'000'000'000}}};

    std::optional<PlayStats> storedStats(MusicLibrary const& library, TrackId const id)
    {
      auto const transaction = library.readTransaction();
      return library.playStats().reader(transaction).get(id);
    }

    Result<> setStats(MusicLibrary& library, TrackId const id, PlayStats const& stats)
    {
      auto transaction = writeTransaction(library);
      auto res = transaction.apply([&](LibraryWrite& write) { return write.playStats().set(id, stats); });

      if (res)
      {
        REQUIRE(transaction.commit());
      }

      return res;
    }
  } // namespace

  TEST_CASE("PlayStatsWriter - stores exact values for an existing Track")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const id = addTrack(library, TrackSpec{.uri = "played.flac"});

    CHECK_FALSE(storedStats(library, id));
    REQUIRE(setStats(library, id, kPlayed));
    CHECK(storedStats(library, id) == kPlayed);

    auto const lower = PlayStats{.playCount = 1, .lastPlayedTime = Instant{std::chrono::milliseconds{1}}};
    REQUIRE(setStats(library, id, lower));
    CHECK(storedStats(library, id) == lower);

    auto const transaction = library.readTransaction();
    CHECK(library.playStats().reader(transaction).entryCount() == 1);
  }

  TEST_CASE("PlayStatsWriter - sees a Track created earlier in the same transaction")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto transaction = writeTransaction(library);
    auto idRes = transaction.apply(
      [&library](LibraryWrite& write) -> Result<TrackId>
      {
        auto const id = addTrack(library, write, TrackSpec{.uri = "fresh.flac"});

        if (auto res = write.playStats().set(id, kPlayed); !res)
        {
          return std::unexpected{res.error()};
        }

        CHECK(write.playStats().get(id) == kPlayed);
        return id;
      });
    REQUIRE(idRes);
    REQUIRE(transaction.commit());

    CHECK(storedStats(library, *idRes) == kPlayed);
  }

  TEST_CASE("PlayStatsWriter - refuses a missing Track and values a row cannot hold")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const id = addTrack(library, TrackSpec{.uri = "played.flac"});

    SECTION("missing Track")
    {
      auto const res = setStats(library, TrackId{id.raw() + 1}, kPlayed);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotFound);
    }

    SECTION("zero play count")
    {
      auto const res = setStats(library, id, PlayStats{.playCount = 0, .lastPlayedTime = kPlayed.lastPlayedTime});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    SECTION("last played at the epoch")
    {
      auto const res = setStats(library, id, PlayStats{.playCount = 1, .lastPlayedTime = Instant{}});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    CHECK_FALSE(storedStats(library, id));
  }

  TEST_CASE("TrackWriter - deleting a Track deletes its play statistics")
  {
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "db";
    auto kept = TrackId{};

    {
      auto library = makeTestMusicLibrary(temp.path(), databasePath);
      auto const removed = addTrack(library, TrackSpec{.uri = "removed.flac"});
      kept = addTrack(library, TrackSpec{.uri = "kept.flac"});
      REQUIRE(setStats(library, removed, kPlayed));
      REQUIRE(setStats(library, kept, kPlayed));

      auto transaction = writeTransaction(library);
      auto removeRes = transaction.apply([removed](LibraryWrite& write) { return write.tracks().remove(removed); });
      REQUIRE(removeRes);
      CHECK(*removeRes);
      REQUIRE(transaction.commit());

      CHECK_FALSE(storedStats(library, removed));
      CHECK(storedStats(library, kept) == kPlayed);

      auto const setRes = setStats(library, removed, kPlayed);
      REQUIRE_FALSE(setRes);
      CHECK(setRes.error().code == Error::Code::NotFound);
    }

    // The deleted Track's row is gone rather than orphaned, so the library still opens.
    auto const reopenedRes = openTestMusicLibrary(temp.path(), databasePath);
    REQUIRE(reopenedRes);
    CHECK(storedStats(*reopenedRes, kept) == kPlayed);
  }

  TEST_CASE("TrackWriter - clearing Tracks clears play statistics")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const id = addTrack(library, TrackSpec{.uri = "played.flac"});
    REQUIRE(setStats(library, id, kPlayed));

    auto transaction = writeTransaction(library);
    REQUIRE(transaction.apply([](LibraryWrite& write) { return write.tracks().clear(); }));
    REQUIRE(transaction.commit());

    auto const readTransaction = library.readTransaction();
    CHECK(library.playStats().reader(readTransaction).entryCount() == 0);
  }
} // namespace ao::library::test
