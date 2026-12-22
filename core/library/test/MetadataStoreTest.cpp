// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/PhysicalStoreTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "lmdb/testing/LmdbProbeScratch.h"
#include "testing/ProbeProcess.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MetadataLayout.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ReadTransaction.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/library/WriteTransaction.h>
#include <ao/lmdb/Transaction.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <latch>
#include <stop_token>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace ao::library::test
{
  static_assert(!std::is_same_v<ReadTransaction, lmdb::ReadTransaction>);
  static_assert(std::is_move_constructible_v<ReadTransaction>);
  static_assert(!std::is_copy_constructible_v<ReadTransaction>);

  TEST_CASE("MusicLibrary metadata - snapshot exposes the admitted header")
  {
    auto const temp = ao::test::TempDir{};
    auto const library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const transaction = library.readTransaction();
    auto const admitted = library.metadataHeader();
    auto const header = library.metadataHeader(transaction);

    CHECK(header.magic == kMetadataMagic);
    CHECK(header.libraryVersion == kLibraryVersion);
    CHECK(header.libraryId == admitted.libraryId);
    CHECK(header.createdTime == admitted.createdTime);
  }

  TEST_CASE("MusicLibrary metadata - revision candidate publishes exactly once at commit")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");

    auto const oldRead = library.readTransaction();
    CHECK(library.libraryRevision(oldRead) == 0);

    auto firstWrite = writeTransaction(library);
    CHECK(library.libraryRevision(firstWrite) == 1);
    REQUIRE(firstWrite.commit());

    CHECK(library.libraryRevision(oldRead) == 0);
    {
      auto const read = library.readTransaction();
      CHECK(library.libraryRevision(read) == 1);
    }

    auto abortedWrite = writeTransaction(library);
    CHECK(library.libraryRevision(abortedWrite) == 2);
    abortedWrite.abort();

    auto const read = library.readTransaction();
    CHECK(library.libraryRevision(read) == 1);
  }

  TEST_CASE("MusicLibrary metadata - failed commit leaves no durable candidate revision")
  {
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "db";

    {
      auto library = makeTestMusicLibrary(temp.path(), databasePath);
      auto write = writeTransaction(
        library,
        WriteTransaction::Options{
          .optInjectedCommitFailure = Error{.code = Error::Code::IoError, .message = "injected commit failure"},
        });

      CHECK(library.libraryRevision(write) == 1);
      auto commitRes = write.commit();
      REQUIRE_FALSE(commitRes);
      CHECK(commitRes.error().code == Error::Code::IoError);

      auto const read = library.readTransaction();
      CHECK(library.libraryRevision(read) == 0);
    }

    auto const reopened = makeTestMusicLibrary(temp.path(), databasePath);
    auto const reopenedRead = reopened.readTransaction();
    CHECK(reopened.libraryRevision(reopenedRead) == 0);
  }

  TEST_CASE("MusicLibrary metadata - candidate revision comes from the durable writer snapshot", "[concurrency]")
  {
    constexpr auto kTimeout = std::chrono::seconds{15};
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "db";
    auto library = makeTestMusicLibrary(temp.path(), databasePath);
    auto const executablePath = ao::test::siblingProbeExecutablePath("ao_library_probe");
    REQUIRE_FALSE(executablePath.empty());
    auto const scenario = std::string{"commit-revision:"} + temp.path().filename().string();
    auto const result = ao::test::runProbeProcess(executablePath, scenario, kTimeout);

    REQUIRE(result.hasSuccessfulExit());
    CHECK(result.standardOutput == "committed-revision=1");
    CHECK(result.standardError.empty());

    {
      auto const read = library.readTransaction();
      CHECK(library.libraryRevision(read) == 1);
    }

    {
      auto write = writeTransaction(library);
      CHECK(library.libraryRevision(write) == 2);
      REQUIRE(write.commit());
    }

    auto const read = library.readTransaction();
    CHECK(library.libraryRevision(read) == 2);
  }

  TEST_CASE("MusicLibrary - open reclaims an abandoned reader while preserving a live snapshot", "[concurrency]")
  {
    auto const temp = ao::test::LmdbProbeScratch{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const originalId = addTrack(library, TrackSpec{.title = "Original", .uri = "original.flac"});
    auto const snapshot = library.readTransaction();
    auto const laterId = addTrack(library, TrackSpec{.title = "Later", .uri = "later.flac"});

    auto const executablePath = ao::test::siblingProbeExecutablePath("ao_library_probe");
    REQUIRE_FALSE(executablePath.empty());
    auto const scratchName = temp.path().filename().string();
    auto const gate = temp.path() / "opener-ready";
    // Both probes are direct children, reaped before the scratch directories are reclaimed.
    auto opener = std::async(std::launch::async,
                             ao::test::runProbeProcess,
                             executablePath,
                             "reopen-after-abandoned-reader:" + scratchName,
                             std::chrono::seconds{160});

    while (!std::filesystem::exists(gate))
    {
      if (opener.wait_for(std::chrono::milliseconds{10}) == std::future_status::ready)
      {
        auto const failed = opener.get();
        CAPTURE(failed.started,
                failed.timedOut,
                failed.exited,
                failed.exitCode,
                failed.signaled,
                failed.signalNumber,
                failed.launchError,
                failed.standardOutput,
                failed.standardError);
        FAIL("Opener did not signal readiness");
      }
    }

    auto const reader =
      ao::test::runProbeProcess(executablePath, "abandon-reader:" + scratchName, std::chrono::seconds{15});
    std::filesystem::remove(gate);
    CAPTURE(
      reader.exitCode, reader.signaled, reader.signalNumber, reader.timedOut, reader.launchError, reader.standardError);
    REQUIRE(reader.hasSuccessfulExit());
    auto const result = opener.get();
    CAPTURE(result.exitCode,
            result.signaled,
            result.signalNumber,
            result.timedOut,
            result.launchError,
            result.standardOutput,
            result.standardError);
    REQUIRE(result.hasSuccessfulExit());
    CHECK(result.standardOutput == "occupied-before=2 after-read-only=2 after-writable=1 stale-left=0");

    CHECK(library.libraryRevision(snapshot) == 1);
    auto const optOriginal = library.tracks().reader(snapshot).get(originalId);
    REQUIRE(optOriginal);
    CHECK(optOriginal->metadata().title() == "Original");
    CHECK_FALSE(library.tracks().reader(snapshot).get(laterId));

    auto const fresh = library.readTransaction();
    CHECK(library.libraryRevision(fresh) == 2);
    auto const optLater = library.tracks().reader(fresh).get(laterId);
    REQUIRE(optLater);
    CHECK(optLater->metadata().title() == "Later");
  }

  TEST_CASE("MusicLibrary - external dictionary commits refresh snapshots and later writer admission", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto originalId = DictionaryId{};
    {
      auto write = writeTransaction(library);
      originalId = ao::test::requireValue(physicalDictionary(write).intern("Original borrowed text"));
      REQUIRE(write.commit());
    }

    auto const original = library.dictionary().get(originalId);
    auto const* originalAddress = original.data();
    auto const oldRead = library.readTransaction();
    auto const previousGeneration = library.dictionary().generation();
    auto const result = ao::test::runProbeProcess(ao::test::siblingProbeExecutablePath("ao_library_probe"),
                                                  std::string{"commit-dictionary:"} + temp.path().filename().string(),
                                                  std::chrono::seconds{15});
    REQUIRE(result.hasSuccessfulExit());
    REQUIRE(result.standardOutput == "committed-dictionary");
    CHECK(library.dictionary().generation() == previousGeneration);
    CHECK_FALSE(library.dictionary().findId("Child artist"));

    SECTION("a fresh read resolves every newly referenced dictionary value")
    {
      auto const fresh = library.readTransaction();
      auto const optTrack = library.tracks().reader(fresh).get(TrackId{1});
      REQUIRE(optTrack);
      CHECK(optTrack->metadata().title() == "Child title");
      CHECK(library.dictionary().getOrDefault(optTrack->metadata().artistId()) == "Child artist");
      CHECK(library.dictionary().generation() == previousGeneration + 1);
      CHECK_FALSE(library.tracks().reader(oldRead).get(TrackId{1}));

      auto const repeated = library.readTransaction();
      CHECK(library.libraryRevision(repeated) == library.libraryRevision(fresh));
      CHECK(library.dictionary().generation() == previousGeneration + 1);
    }

    SECTION("writer acquisition refreshes the open-to-lease gap without a preceding fresh read")
    {
      auto writer = requireWritableLibrary(library);
      CHECK(library.dictionary().generation() == previousGeneration + 1);
      REQUIRE(library.dictionary().findId("Child artist"));
      auto write = writer.writeTransaction();
      auto const childId = ao::test::requireValue(physicalDictionary(write).intern("Child artist"));
      CHECK(library.dictionary().get(childId) == "Child artist");
      auto const addedRes = physicalDictionary(write).intern("Later parent value");
      REQUIRE(addedRes);
      REQUIRE(write.commit());
      CHECK(library.dictionary().get(*addedRes) == "Later parent value");
      CHECK(library.dictionary().generation() == previousGeneration + 2);
    }

    CHECK(original == "Original borrowed text");
    CHECK(original.data() == originalAddress);
    CHECK(library.dictionary().get(originalId).data() == originalAddress);
  }

  TEST_CASE("MusicLibrary - lock-free dictionary readers follow an external refresh into a new storage block",
            "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const& dictionary = library.dictionary();
    // 1,024 entries fill the first storage block, so the child's entries
    // refresh into the second.
    constexpr std::uint32_t kSeedCount = 1024;
    auto const seedText = [](std::uint32_t const id) { return "seed " + std::to_string(id); };
    {
      auto write = writeTransaction(library);

      for (std::uint32_t id = 1; id <= kSeedCount; ++id)
      {
        REQUIRE(ao::test::requireValue(physicalDictionary(write).intern(seedText(id))) == DictionaryId{id});
      }

      REQUIRE(write.commit());
    }

    REQUIRE(dictionary.size() == kSeedCount);
    // A short text lives inside its table entry, so this address moves if the
    // entry does.
    auto const* const firstAddress = dictionary.get(DictionaryId{1}).data();
    constexpr std::size_t kReaderCount = 3;
    auto ready = std::latch{kReaderCount};
    auto failed = std::atomic<bool>{false};
    auto tails = std::array<std::vector<std::string>, kReaderCount>{};

    // Nothing but the dictionary's own publication orders a reader after the
    // refresh, so each reader must reach the refreshed tail through size() and
    // findText() alone while the published entries below it stay intact.
    auto const read = [&](std::stop_token const stopToken, std::vector<std::string>& tail)
    {
      ready.count_down();
      auto nextId = kSeedCount + 1;

      while (!stopToken.stop_requested())
      {
        auto const size = dictionary.size();

        for (std::uint32_t id = 1; id <= kSeedCount; ++id)
        {
          if (dictionary.findText(DictionaryId{id}) != seedText(id))
          {
            failed.store(true, std::memory_order_relaxed);
          }
        }

        if (dictionary.get(DictionaryId{1}).data() != firstAddress)
        {
          failed.store(true, std::memory_order_relaxed);
        }

        for (; nextId <= size; ++nextId)
        {
          auto const optText = dictionary.findText(DictionaryId{nextId});

          if (!optText)
          {
            failed.store(true, std::memory_order_relaxed);
            return;
          }

          tail.emplace_back(*optText);
        }

        if (size > kSeedCount)
        {
          return;
        }
      }
    };

    {
      // Each reader returns once it has read the refreshed tail; if a step
      // below fails, the destructors request stop before they join.
      auto readers = std::array<std::jthread, kReaderCount>{};

      for (std::size_t index = 0; index < kReaderCount; ++index)
      {
        readers[index] = std::jthread{read, std::ref(tails[index])};
      }

      ready.wait();
      auto const result = ao::test::runProbeProcess(ao::test::siblingProbeExecutablePath("ao_library_probe"),
                                                    std::string{"commit-dictionary:"} + temp.path().filename().string(),
                                                    std::chrono::seconds{15});
      REQUIRE(result.hasSuccessfulExit());
      REQUIRE(result.standardOutput == "committed-dictionary");
      auto const fresh = library.readTransaction();
      // Readers wait for the refreshed tail, so they would never return if
      // the refresh published nothing.
      REQUIRE(dictionary.size() > kSeedCount);

      for (auto& reader : readers)
      {
        reader.join();
      }
    }

    auto const finalSize = static_cast<std::uint32_t>(dictionary.size());
    auto expectedTail = std::vector<std::string>{};

    for (auto id = kSeedCount + 1; id <= finalSize; ++id)
    {
      expectedTail.emplace_back(dictionary.get(DictionaryId{id}));
    }

    CHECK(std::ranges::contains(expectedTail, std::string{"Child artist"}));
    CHECK_FALSE(failed.load(std::memory_order_relaxed));

    for (auto const& tail : tails)
    {
      CHECK(tail == expectedTail);
    }

    CHECK(dictionary.get(DictionaryId{1}).data() == firstAddress);
  }
} // namespace ao::library::test
