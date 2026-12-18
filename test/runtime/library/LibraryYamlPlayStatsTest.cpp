// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/library/LibraryYamlImporter.h"
#include "test/TestFixtureSupport.h"
#include "test/library/MusicLibraryTestSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/PlayStatsLayout.h>
#include <ao/library/PlayStatsStore.h>
#include <ao/library/PlayStatsWriter.h>
#include <ao/library/WriteTransaction.h>
#include <ao/rt/library/LibraryTransfer.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ao::rt::test
{
  using namespace ao::library;

  namespace
  {
    using Instant = std::chrono::sys_time<std::chrono::milliseconds>;

    constexpr PlayStats makeStats(std::uint32_t const playCount, std::int64_t const lastPlayedMs)
    {
      return PlayStats{.playCount = playCount, .lastPlayedTime = Instant{std::chrono::milliseconds{lastPlayedMs}}};
    }

    void writeDocument(std::filesystem::path const& path, std::string_view const yaml)
    {
      auto output = std::ofstream{path};
      output << yaml;
      output.close();
      REQUIRE(output.good());
    }

    std::string fullDocument(std::string_view const tracks)
    {
      return std::format("version: {}\n"
                         "export-mode: full\n"
                         "library:\n"
                         "  resources: []\n"
                         "  tracks:\n"
                         "{}"
                         "  lists: []\n",
                         kYamlFormatVersion,
                         tracks);
    }

    void setStats(MusicLibrary& library, TrackId const id, PlayStats const& value)
    {
      auto transaction = library::test::writeTransaction(library);
      REQUIRE(transaction.apply([&](LibraryWrite& write) { return write.playStats().set(id, value); }));
      REQUIRE(transaction.commit());
    }

    std::optional<PlayStats> storedStats(MusicLibrary const& library, TrackId const id)
    {
      auto const transaction = library.readTransaction();
      return library.playStats().reader(transaction).get(id);
    }

    std::optional<TrackId> trackAt(MusicLibrary const& library, std::string_view const uri)
    {
      auto const transaction = library.readTransaction();
      auto const optManifest = library.manifest().reader(transaction).get(uri);
      return optManifest ? std::optional{optManifest->trackId()} : std::nullopt;
    }

    std::size_t statsRowCount(MusicLibrary const& library)
    {
      auto const transaction = library.readTransaction();
      return library.playStats().reader(transaction).entryCount();
    }

    Result<ImportReport> importDocument(MusicLibrary& library,
                                        std::filesystem::path const& directory,
                                        std::string_view const yaml,
                                        ImportMode const mode)
    {
      auto const path = directory / "document.yaml";
      writeDocument(path, yaml);
      return LibraryYamlImporter{library}.importFromYamlOffline(path, mode);
    }
  } // namespace

  TEST_CASE("LibraryYaml - play statistics need both fields, each at least 1")
  {
    struct Rejected final
    {
      std::string_view label;
      std::string_view fields;
      std::string_view error;
    };

    constexpr auto kRejected = std::to_array<Rejected>({
      {
        .label = "count without time",
        .fields = "      play-count: 3\n",
        .error = "must carry play-count and last-played together",
      },
      {
        .label = "time without count",
        .fields = "      last-played: 1000\n",
        .error = "must carry play-count and last-played together",
      },
      {
        .label = "zero count",
        .fields = "      play-count: 0\n      last-played: 1000\n",
        .error = "must be at least 1",
      },
      {
        .label = "epoch time",
        .fields = "      play-count: 1\n      last-played: 0\n",
        .error = "must be at least 1",
      },
      {
        .label = "time before the epoch",
        .fields = "      play-count: 1\n      last-played: -5\n",
        .error = "must be at least 1",
      },
      {
        .label = "count beyond 32 bits",
        .fields = "      play-count: 4294967296\n      last-played: 1000\n",
        .error = "play-count must be a valid scalar",
      },
      {
        .label = "negative count",
        .fields = "      play-count: -1\n      last-played: 1000\n",
        .error = "play-count must be a valid scalar",
      },
      {
        .label = "text time",
        .fields = "      play-count: 1\n      last-played: 2026-01-01T00:00:00Z\n",
        .error = "last-played must be a valid scalar",
      },
      {
        .label = "map count",
        .fields = "      play-count: {value: 1}\n      last-played: 1000\n",
        .error = "play-count must be a valid scalar",
      },
      {
        .label = "time beyond 64 bits",
        .fields = "      play-count: 1\n      last-played: 9223372036854775808\n",
        .error = "last-played must be a valid scalar",
      },
      {
        .label = "fractional count",
        .fields = "      play-count: 3.0\n      last-played: 1000\n",
        .error = "play-count must be a valid scalar",
      },
      {
        .label = "boolean count",
        .fields = "      play-count: true\n      last-played: 1000\n",
        .error = "play-count must be a valid scalar",
      },
      {
        .label = "null time",
        .fields = "      play-count: 1\n      last-played: ~\n",
        .error = "last-played must be a valid scalar",
      },
      {
        .label = "repeated count",
        .fields = "      play-count: 1\n      play-count: 2\n      last-played: 1000\n",
        .error = "contains duplicate field 'play-count'",
      },
    });

    for (auto const& rejected : kRejected)
    {
      CAPTURE(rejected.label);
      auto const temp = ao::test::TempDir{};
      auto library = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "db");
      auto const path = temp.path() / "rejected.yaml";
      writeDocument(path, fullDocument(std::format("    - uri: song.flac\n{}", rejected.fields)));

      for (auto const mode : {ImportMode::Restore, ImportMode::Merge})
      {
        auto const res = LibraryYamlImporter{library}.previewImportFromYamlOffline(path, mode);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::FormatRejected);
        CHECK_THAT(res.error().message, Catch::Matchers::ContainsSubstring(std::string{rejected.error}));
      }
    }
  }

  TEST_CASE("LibraryYaml - a Track-bearing restore sets play statistics exactly")
  {
    auto const temp = ao::test::TempDir{};
    auto library = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const previous = library::test::addTrack(library, {.uri = "played.flac"});
    setStats(library, previous, makeStats(99, 5'000));

    auto const res = importDocument(library,
                                    temp.path(),
                                    fullDocument("    - uri: played.flac\n"
                                                 "      play-count: 2\n"
                                                 "      last-played: 1000\n"
                                                 "    - uri: never.flac\n"),
                                    ImportMode::Restore);
    INFO((res ? "restored" : res.error().message));
    REQUIRE(res);

    // Restore replaces the history it clears instead of raising it.
    auto const optPlayed = trackAt(library, "played.flac");
    auto const optNever = trackAt(library, "never.flac");
    REQUIRE(optPlayed);
    REQUIRE(optNever);
    CHECK(*optPlayed != previous);
    CHECK_FALSE(storedStats(library, previous));
    CHECK(storedStats(library, *optPlayed) == makeStats(2, 1'000));
    CHECK_FALSE(storedStats(library, *optNever));
    CHECK(statsRowCount(library) == 1);
  }

  TEST_CASE("LibraryYaml - a list-only restore keeps play statistics")
  {
    auto const temp = ao::test::TempDir{};
    auto library = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const played = library::test::addTrack(library, {.uri = "played.flac"});
    setStats(library, played, makeStats(4, 2'000));

    auto const res =
      importDocument(library,
                     temp.path(),
                     std::format("version: {}\nexport-mode: list-only\nlibrary:\n  lists: []\n", kYamlFormatVersion),
                     ImportMode::Restore);
    INFO((res ? "restored" : res.error().message));
    REQUIRE(res);
    CHECK(storedStats(library, played) == makeStats(4, 2'000));
  }

  TEST_CASE("LibraryYaml - a merge raises each play statistic and never lowers one")
  {
    auto const temp = ao::test::TempDir{};
    auto library = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const olderPlays = library::test::addTrack(library, {.uri = "older-plays.flac"});
    auto const morePlays = library::test::addTrack(library, {.uri = "more-plays.flac"});
    auto const omitted = library::test::addTrack(library, {.uri = "omitted.flac"});
    auto const unplayed = library::test::addTrack(library, {.uri = "unplayed.flac"});
    setStats(library, olderPlays, makeStats(5, 200));
    setStats(library, morePlays, makeStats(2, 400));
    setStats(library, omitted, makeStats(6, 600));

    auto const res = importDocument(library,
                                    temp.path(),
                                    fullDocument("    - uri: older-plays.flac\n"
                                                 "      play-count: 3\n"
                                                 "      last-played: 300\n"
                                                 "    - uri: more-plays.flac\n"
                                                 "      play-count: 7\n"
                                                 "      last-played: 100\n"
                                                 "    - uri: omitted.flac\n"
                                                 "    - uri: unplayed.flac\n"
                                                 "      play-count: 1\n"
                                                 "      last-played: 50\n"
                                                 "    - uri: new.flac\n"
                                                 "      play-count: 8\n"
                                                 "      last-played: 800\n"),
                                    ImportMode::Merge);
    INFO((res ? "merged" : res.error().message));
    REQUIRE(res);

    // Each field takes the larger value on its own.
    CHECK(storedStats(library, olderPlays) == makeStats(5, 300));
    CHECK(storedStats(library, morePlays) == makeStats(7, 400));
    CHECK(storedStats(library, omitted) == makeStats(6, 600));
    // A matched Track without a row, and an unmatched one, take the payload.
    CHECK(storedStats(library, unplayed) == makeStats(1, 50));
    auto const optCreated = trackAt(library, "new.flac");
    REQUIRE(optCreated);
    CHECK(storedStats(library, *optCreated) == makeStats(8, 800));
  }

  TEST_CASE("LibraryYaml - a merge reads play statistics when it applies, not when it prepares")
  {
    auto const temp = ao::test::TempDir{};
    auto library = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const id = library::test::addTrack(library, {.uri = "played.flac"});
    setStats(library, id, makeStats(1, 100));
    auto const path = temp.path() / "document.yaml";
    writeDocument(path,
                  fullDocument("    - uri: played.flac\n"
                               "      play-count: 3\n"
                               "      last-played: 300\n"));

    auto importer = LibraryYamlImporter{library};
    auto preparedRes = importer.prepare(path, ImportMode::Merge, false);
    REQUIRE(preparedRes);

    // A row written after prepare, in the apply transaction itself, is what the apply raises.
    auto transaction = library::test::writeTransaction(library);
    auto const res = transaction.apply(
      [&](LibraryWrite& write) -> Result<ImportReport>
      {
        if (auto statsRes = write.playStats().set(id, makeStats(9, 200)); !statsRes)
        {
          return std::unexpected{statsRes.error()};
        }

        return importer.apply(*preparedRes, write);
      });
    INFO((res ? "merged" : res.error().message));
    REQUIRE(res);
    REQUIRE(transaction.commit());

    CHECK(storedStats(library, id) == makeStats(9, 300));
  }

  TEST_CASE("LibraryYaml - carrier segments carry their own play statistics")
  {
    auto const temp = ao::test::TempDir{};
    auto library = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const segment = [](int const ordinal, std::string_view const statsFields)
    {
      return std::format("    - uri: album.flac\n"
                         "      segment:\n"
                         "        ordinal: {}\n"
                         "        start-frame: {}\n"
                         "        frame-count: 44100\n"
                         "        total-frames: 88200\n"
                         "        sample-rate: 44100\n"
                         "{}",
                         ordinal,
                         (ordinal - 1) * 44100,
                         statsFields);
    };

    auto restoreRes =
      importDocument(library,
                     temp.path(),
                     fullDocument(segment(1, "      play-count: 2\n      last-played: 1000\n") + segment(2, "")),
                     ImportMode::Restore);
    INFO((restoreRes ? "restored" : restoreRes.error().message));
    REQUIRE(restoreRes);
    REQUIRE(statsRowCount(library) == 1);

    auto const segmentIds = [&library]
    {
      auto const transaction = library.readTransaction();
      auto const optManifest = library.manifest().reader(transaction).get("album.flac");
      REQUIRE(optManifest);
      REQUIRE(optManifest->segmentCount() == 2);
      auto const ids = optManifest->segmentTrackIds();
      return std::pair{*ids.begin(), *std::next(ids.begin())};
    }();
    CHECK(storedStats(library, segmentIds.first) == makeStats(2, 1'000));
    CHECK_FALSE(storedStats(library, segmentIds.second));

    auto mergeRes = importDocument(library,
                                   temp.path(),
                                   fullDocument(segment(1, "      play-count: 1\n      last-played: 3000\n") +
                                                segment(2, "      play-count: 4\n      last-played: 500\n")),
                                   ImportMode::Merge);
    INFO((mergeRes ? "merged" : mergeRes.error().message));
    REQUIRE(mergeRes);
    CHECK(storedStats(library, segmentIds.first) == makeStats(2, 3'000));
    CHECK(storedStats(library, segmentIds.second) == makeStats(4, 500));
  }
} // namespace ao::rt::test
