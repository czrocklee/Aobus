// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/testing/AudioFixtureSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "runtime/library/ScanApplyOperation.h"
#include "runtime/test/library/ScanApplyTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileStatus.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/rt/library/LibraryScan.h>
#include <ao/rt/library/ScanPlan.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <tuple>
#include <utility>

namespace ao::rt::test
{
  TEST_CASE("ScanApplyOperation - retry after a writer conflict skips a stale new file", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const musicRoot = temp.path() / "music";
    std::filesystem::create_directories(musicRoot);
    auto const target = musicRoot / "song.flac";
    std::filesystem::copy_file(audio::test::requireAudioFixture("basic_metadata.flac"), target);
    auto library = library::test::makeTestMusicLibrary(musicRoot, temp.path() / "db");
    auto plan = LibraryScan{library}.buildPlan().value();
    auto operation = ScanApplyOperation{library, std::move(plan), {}, {}};
    requirePrepared(operation);

    // Change the file after the rejected attempt, before the retry can acquire the writer.
    {
      auto const otherWriterRes = library::WritableMusicLibrary::acquire(library);
      REQUIRE(otherWriterRes);
      auto const conflictRes = operation.run();
      REQUIRE_FALSE(conflictRes);
      REQUIRE(conflictRes.error().code == Error::Code::Conflict);
      replaceFile(target, audio::test::requireAudioFixture("hires.flac"));
    }

    auto res = operation.run();

    REQUIRE(res);
    CHECK(res->insertedIds.empty());
    CHECK(res->staleCount == 1);
    CHECK(res->failureCount == 0);
    auto const transaction = library.readTransaction();
    CHECK_FALSE(library.manifest().reader(transaction).get("song.flac"));
    auto const trackReader = library.tracks().reader(transaction);
    CHECK(trackReader.begin() == trackReader.end());
  }

  TEST_CASE("ScanApplyOperation - a changed file changed again after preparation keeps live track data",
            "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const musicRoot = temp.path() / "music";
    std::filesystem::create_directories(musicRoot);
    auto const target = musicRoot / "song.flac";
    std::filesystem::copy_file(audio::test::requireAudioFixture("basic_metadata.flac"), target);
    auto library = library::test::makeTestMusicLibrary(musicRoot, temp.path() / "db");
    auto const trackId = importOne(library);
    auto const initialSampleRate = [&]
    {
      auto const transaction = library.readTransaction();
      auto const optTrack = library.tracks().reader(transaction).get(trackId);
      REQUIRE(optTrack);
      return optTrack->property().sampleRate();
    }();
    replaceFile(target, audio::test::requireAudioFixture("hires.flac"));
    auto plan = LibraryScan{library}.buildPlan().value();
    REQUIRE(plan.items().front().classification == ScanClassification::Changed);
    auto operation = ScanApplyOperation{library, std::move(plan), {}, {}};
    requirePrepared(operation);

    replaceFile(target, audio::test::requireAudioFixture("with_cover.flac"));

    auto res = operation.run();

    REQUIRE(res);
    CHECK(res->mutatedIds.empty());
    CHECK(res->staleCount == 1);
    CHECK(res->failureCount == 0);
    auto const transaction = library.readTransaction();
    auto const optTrack = library.tracks().reader(transaction).get(trackId);
    REQUIRE(optTrack);
    CHECK(optTrack->property().sampleRate() == initialSampleRate);
  }

  TEST_CASE("ScanApplyOperation - a moved file restamped after preparation is not relinked", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const musicRoot = temp.path() / "music";
    std::filesystem::create_directories(musicRoot);
    auto const original = musicRoot / "song.flac";
    std::filesystem::copy_file(audio::test::requireAudioFixture("basic_metadata.flac"), original);
    auto library = library::test::makeTestMusicLibrary(musicRoot, temp.path() / "db");
    auto const trackId = importOne(library);
    auto const moved = musicRoot / "renamed.flac";
    std::filesystem::rename(original, moved);
    // A whole POSIX second, then a restamp within the same second: only the
    // sub-second part changes, so the prepared evidence must be invalidated
    // by the nanosecond component of the modification time alone.
    auto const plannedTime = ao::test::fileTimeFromSystemTime(
      std::chrono::sys_time<std::chrono::nanoseconds>{std::chrono::nanoseconds{1600000000000000000}});
    auto const restampedTime = ao::test::fileTimeFromSystemTime(
      std::chrono::sys_time<std::chrono::nanoseconds>{std::chrono::nanoseconds{1600000000100000000}});
    std::filesystem::last_write_time(moved, plannedTime);
    auto plan = LibraryScan{library}.buildPlan().value();
    REQUIRE(plan.count(ScanClassification::Moved) == 1);
    auto operation = ScanApplyOperation{library, std::move(plan), {}, {}};
    requirePrepared(operation);

    std::filesystem::last_write_time(moved, restampedTime);

    auto res = operation.run();

    REQUIRE(res);
    CHECK(res->relinkedIds.empty());
    CHECK(res->staleCount == 0);
    CHECK(res->failureCount == 1);
    auto const transaction = library.readTransaction();
    auto const optTrack = library.tracks().reader(transaction).get(trackId);
    REQUIRE(optTrack);
    CHECK(optTrack->property().uri() == "song.flac");
    CHECK(library.manifest().reader(transaction).get("song.flac"));
    CHECK_FALSE(library.manifest().reader(transaction).get("renamed.flac"));
  }

  TEST_CASE("ScanApplyOperation - a missing path that reappears before mutation stays available", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const musicRoot = temp.path() / "music";
    std::filesystem::create_directories(musicRoot);
    auto const source = audio::test::requireAudioFixture("basic_metadata.flac");
    auto const target = musicRoot / "song.flac";
    std::filesystem::copy_file(source, target);
    auto library = library::test::makeTestMusicLibrary(musicRoot, temp.path() / "db");
    std::ignore = importOne(library);
    std::filesystem::remove(target);
    auto plan = LibraryScan{library}.buildPlan().value();
    REQUIRE(plan.items().front().classification == ScanClassification::Missing);
    auto operation = ScanApplyOperation{library, std::move(plan), {}, {}};
    requirePrepared(operation);

    std::filesystem::copy_file(source, target);

    auto res = operation.run();

    REQUIRE(res);
    CHECK(res->missingCount == 0);
    CHECK(res->staleCount == 1);
    CHECK(res->failureCount == 0);
    auto const transaction = library.readTransaction();
    auto const optManifest = library.manifest().reader(transaction).get("song.flac");
    REQUIRE(optManifest);
    CHECK(optManifest->status() == library::FileStatus::Available);
  }
} // namespace ao::rt::test
