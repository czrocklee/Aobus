// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/test/fatal/LibraryProbeScenario.h"

#include "library/PhysicalStoreAccess.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "lmdb/detail/DatabaseOpenAdmissionProbe.h"
#include "lmdb/detail/ReadFaultInjection.h"
#include "lmdb/detail/TransactionFailure.h"
#include "lmdb/detail/UnvalidatedDatabase.h"
#include <ao/AudioScalars.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileManifestView.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/library/ListView.h>
#include <ao/library/ListWriter.h>
#include <ao/library/MetadataLayout.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ReadTransaction.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackWriter.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Environment.h>
#include <ao/lmdb/Transaction.h>
#include <ao/utility/ByteView.h>
#include <ao/utility/Path.h>
#include <ao/utility/Raii.h>

#include <lmdb.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <print>
#include <semaphore>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::library::test
{
  namespace
  {
    std::pair<std::string_view, std::string_view> splitScenario(std::string_view const scenario)
    {
      auto const delimiter = scenario.find(':');

      if (delimiter == std::string_view::npos)
      {
        return {scenario, {}};
      }

      return {scenario.substr(0, delimiter), scenario.substr(delimiter + 1U)};
    }

    std::int32_t writeObservation(std::string_view const observation)
    {
      if (std::fwrite(observation.data(), 1, observation.size(), stdout) != observation.size() ||
          std::fflush(stdout) != 0)
      {
        return 3;
      }

      return 0;
    }

    bool trySeedInvalidIntegerKeyDatabase(std::filesystem::path const& path)
    {
      auto* rawEnvironment = static_cast<MDB_env*>(nullptr);

      if (::mdb_env_create(&rawEnvironment) != MDB_SUCCESS)
      {
        return false;
      }

      auto const environmentPtr =
        std::unique_ptr<MDB_env, decltype(&::mdb_env_close)>{rawEnvironment, &::mdb_env_close};

      if (::mdb_env_set_maxdbs(environmentPtr.get(), 8) != MDB_SUCCESS ||
          ::mdb_env_open(environmentPtr.get(), path.string().c_str(), MDB_NOTLS, 0644) != MDB_SUCCESS)
      {
        return false;
      }

      auto* rawTransaction = static_cast<MDB_txn*>(nullptr);

      if (::mdb_txn_begin(environmentPtr.get(), nullptr, 0, &rawTransaction) != MDB_SUCCESS)
      {
        return false;
      }

      auto transactionPtr = std::unique_ptr<MDB_txn, decltype(&::mdb_txn_abort)>{rawTransaction, &::mdb_txn_abort};
      MDB_dbi database = 0;

      if (::mdb_dbi_open(transactionPtr.get(), "probe", MDB_CREATE | MDB_INTEGERKEY, &database) != MDB_SUCCESS)
      {
        return false;
      }

      auto key = std::string{"xy"};
      auto payload = std::string{"probe"};
      auto nativeKey = MDB_val{.mv_size = key.size(), .mv_data = key.data()};
      auto nativePayload = MDB_val{.mv_size = payload.size(), .mv_data = payload.data()};

      if (::mdb_put(transactionPtr.get(), database, &nativeKey, &nativePayload, MDB_NOOVERWRITE) != MDB_SUCCESS)
      {
        return false;
      }

      return ::mdb_txn_commit(transactionPtr.release()) == MDB_SUCCESS;
    }

    std::int32_t runWriterConflict(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{64} * 1024U * 1024U});

      if (!libraryRes)
      {
        std::fputs("Library probe could not open the writer-conflict library\n", stderr);
        return 3;
      }

      auto library = std::move(*libraryRes);

      if (auto writableRes = WritableMusicLibrary::acquire(library);
          writableRes || writableRes.error().code != Error::Code::Conflict)
      {
        std::fputs("Library probe did not observe writer-session conflict\n", stderr);
        return 3;
      }

      return writeObservation("writer-conflict");
    }

    std::int32_t runOpenBusy(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};

      if (auto const libraryRes = MusicLibrary::open(
            scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{64} * 1024U * 1024U});
          libraryRes || libraryRes.error().code != Error::Code::ResourceBusy)
      {
        std::fputs("Library probe did not observe the held open lock\n", stderr);
        return 3;
      }

      return writeObservation("open-busy");
    }

    std::int32_t runCommitRevision(std::string_view const scratchName, bool const withDictionary = false)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{64} * 1024U * 1024U});

      if (!libraryRes)
      {
        std::fputs("Library probe could not open the revision library\n", stderr);
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        std::fputs("Library probe could not acquire the revision writer\n", stderr);
        return 3;
      }

      auto transaction = writableRes->writeTransaction();

      if (withDictionary)
      {
        auto track = TrackBuilder::makeEmpty();
        track.property().uri("child.flac");
        track.metadata().title("Child title").artist("Child artist");
        auto const createdRes = transaction.apply(
          [&track](LibraryWrite& write) { return write.tracks().create(track, FileManifestBuilder::makeEmpty()); });

        if (!createdRes)
        {
          return 3;
        }
      }

      if ((!withDictionary && library.libraryRevision(transaction) != 1) || !transaction.commit())
      {
        std::fputs("Library probe could not commit revision one\n", stderr);
        return 3;
      }

      return writeObservation(withDictionary ? "committed-dictionary" : "committed-revision=1");
    }

    std::int32_t runDefaultReaderCapacity(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto const library = std::move(*libraryRes);
      auto transactions = std::vector<ReadTransaction>{};
      transactions.reserve(160);

      for (std::size_t index = 0; index < 160; ++index)
      {
        transactions.push_back(library.readTransaction());
      }

      return writeObservation("readers=160");
    }

    std::int32_t runFreshReaderCapacityExhaustion(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes =
        MusicLibrary::open(scratchPath,
                           scratchPath / "db",
                           MusicLibrary::Options{.maxReaders = 64, .pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto const library = std::move(*libraryRes);
      auto transactions = std::vector<ReadTransaction>{};
      transactions.reserve(65);

      for (std::size_t index = 0; index < 65; ++index)
      {
        transactions.push_back(library.readTransaction());
      }

      return 3;
    }

    struct ReaderTableObservation final
    {
      std::size_t occupied = 0;
      std::int32_t staleCleared = 0;
    };

    auto openReaderTable(std::filesystem::path const& databasePath, std::uint32_t const flags)
    {
      MDB_env* environment = nullptr;
      auto status = ::mdb_env_create(&environment);
      auto environmentPtr = utility::makeUniquePtr<::mdb_env_close>(environment);

      if (status == MDB_SUCCESS)
      {
        auto const utf8Path = utility::pathToUtf8(databasePath);
        status = ::mdb_env_open(environmentPtr.get(), utf8Path.c_str(), flags, 0644);
      }

      if (status != MDB_SUCCESS)
      {
        std::println(stderr, "Could not open the native reader table: {}", ::mdb_strerror(status));
        environmentPtr.reset();
      }

      return environmentPtr;
    }

    std::int32_t runAbandonReader(std::string_view const scratchName)
    {
      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto const libraryRes = openTestMusicLibrary(scratchPath, scratchPath / "db");

      if (!libraryRes)
      {
        std::println(stderr, "Could not open the library to abandon a reader: {}", libraryRes.error().message);
        return 3;
      }

      auto const witnessPtr = openReaderTable(scratchPath / "reader-witness", MDB_RDONLY | MDB_NOTLS);

      if (!witnessPtr)
      {
        return 3;
      }

      [[maybe_unused]] auto const read = libraryRes->readTransaction();
      MDB_txn* witnessRead = nullptr;

      if (auto const status = ::mdb_txn_begin(witnessPtr.get(), nullptr, MDB_RDONLY, &witnessRead);
          status != MDB_SUCCESS)
      {
        std::println(stderr, "Could not begin the witness read: {}", ::mdb_strerror(status));
        return 3;
      }

      std::_Exit(0); // Abandon one slot in each independent environment.
    }

    std::optional<ReaderTableObservation> observeReaders(std::filesystem::path const& databasePath,
                                                         bool const checkForStale = false)
    {
      auto const environmentPtr = openReaderTable(databasePath, MDB_RDONLY | MDB_NOTLS);

      if (!environmentPtr)
      {
        return std::nullopt;
      }

      // LMDB 1.0 reports a header (or empty-table notice), then one message per
      // occupied slot. Count messages without depending on PID formatting.
      std::size_t messageCount = 0;
      auto const countMessage = [](char const*, void* context) noexcept
      {
        ++*static_cast<std::size_t*>(context);
        return 0;
      };
      auto const status = ::mdb_reader_list(environmentPtr.get(), countMessage, &messageCount);

      if (status < 0 || messageCount == 0)
      {
        std::println(stderr, "Could not list the native reader table: status={}, messages={}", status, messageCount);
        return std::nullopt;
      }

      auto table = ReaderTableObservation{.occupied = messageCount - 1};

      // The initial observation must not clean up the slot we want open() to reclaim.
      if (checkForStale)
      {
        auto const checkStatus = ::mdb_reader_check(environmentPtr.get(), &table.staleCleared);

        if (checkStatus != MDB_SUCCESS)
        {
          std::println(stderr, "Could not check the native reader table: {}", ::mdb_strerror(checkStatus));
          return std::nullopt;
        }
      }

      return table;
    }

    bool tryReapWitnessReader(MDB_env& witness)
    {
      // Process exit can precede the point at which LMDB recognizes its PID as dead on Windows.
      // Only a successful reap in the independent table qualifies the target's single open.
      auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};

      while (std::chrono::steady_clock::now() < deadline)
      {
        std::int32_t cleared = 0;

        if (auto const status = ::mdb_reader_check(&witness, &cleared); status != MDB_SUCCESS)
        {
          std::println(stderr, "Witness reader check failed: {}", ::mdb_strerror(status));
          return false;
        }

        if (cleared != 0)
        {
          return cleared == 1;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds{10});
      }

      return false;
    }

    std::int32_t runReopenAfterAbandonedReader(std::string_view const scratchName)
    {
      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto const databasePath = scratchPath / "db";
      auto const witnessPath = scratchPath / "reader-witness";
      std::filesystem::create_directory(witnessPath);
      auto witnessPtr = openReaderTable(witnessPath, MDB_NOTLS);

      if (!witnessPtr)
      {
        return 3;
      }

      // The parent launches the reader only once this opener has its own PID and holds
      // the witness table open. It removes the gate after reaping the reader.
      auto const gate = scratchPath / "opener-ready";
      std::filesystem::create_directory(gate);
      auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{140};

      while (std::filesystem::exists(gate))
      {
        if (std::chrono::steady_clock::now() >= deadline)
        {
          std::fputs("Timed out waiting for the parent to reap the reader\n", stderr);
          return 3;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds{10});
      }

      if (!tryReapWitnessReader(*witnessPtr))
      {
        std::fputs("LMDB could not reclaim the exited reader in the independent witness table\n", stderr);
        return 3;
      }

      auto const optBefore = observeReaders(databasePath);

      if (!optBefore)
      {
        return 3;
      }

      if (auto const readOnlyRes =
            lmdb::Environment::open(databasePath, {.flags = lmdb::kEnvReadOnly | lmdb::kEnvNoTls});
          !readOnlyRes)
      {
        std::println(stderr, "Could not open the read-only environment: {}", readOnlyRes.error().message);
        return 3;
      }

      auto const optAfterReadOnly = observeReaders(databasePath);

      if (!optAfterReadOnly)
      {
        return 3;
      }

      if (auto const libraryRes = openTestMusicLibrary(scratchPath, databasePath); !libraryRes)
      {
        std::println(stderr, "Could not reopen the library: {}", libraryRes.error().message);
        return 3;
      }

      // The observer owns no snapshot and opens only after MusicLibrary closes.
      auto const optAfter = observeReaders(databasePath, true);

      if (!optAfter)
      {
        return 3;
      }

      return writeObservation(std::format("occupied-before={} after-read-only={} after-writable={} stale-left={}",
                                          optBefore->occupied,
                                          optAfterReadOnly->occupied,
                                          optAfter->occupied,
                                          optAfter->staleCleared));
    }

    std::int32_t runCrossLibraryFact(std::string_view const scratchName, std::string_view const scenario)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto firstRes = MusicLibrary::open(scratchPath,
                                         scratchPath / "first-db",
                                         MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});
      auto secondRes = MusicLibrary::open(scratchPath,
                                          scratchPath / "second-db",
                                          MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!firstRes || !secondRes)
      {
        return 3;
      }

      auto first = std::move(*firstRes);
      auto second = std::move(*secondRes);
      auto writableRes = WritableMusicLibrary::acquire(second);

      if (!writableRes)
      {
        return 3;
      }

      auto transaction = writableRes->writeTransaction();

      if (scenario == "cross-library-write-revision")
      {
        std::ignore = first.libraryRevision(transaction);
        return 3;
      }

      if (scenario == "cross-library-operation-metadata")
      {
        std::ignore = transaction.apply(
          [&first](LibraryWrite& write) -> Result<>
          {
            std::ignore = first.metadataHeader(write);
            return {};
          });
        return 3;
      }

      return 2;
    }

    std::int32_t runZeroListUpdate(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        std::fputs("Library fatal probe could not open its scratch library\n", stderr);
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        std::fputs("Library fatal probe could not acquire its writable library\n", stderr);
        return 3;
      }

      auto transaction = writableRes->writeTransaction();
      auto preparedRes = ListBuilder::makeEmpty().prepare();

      if (!preparedRes)
      {
        std::fputs("Library fatal probe could not prepare its List\n", stderr);
        return 3;
      }

      std::ignore =
        detail::PhysicalStoreAccess::writer(library.lists(), transaction).update(kInvalidListId, *preparedRes);
      return 3;
    }

    std::int32_t runTrackWriterOutsideOperation(std::string_view const scratchName, bool const commitFirst)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        return 3;
      }

      auto transaction = writableRes->writeTransaction();
      auto optWriter = std::optional<TrackWriter>{};
      auto const operationRes = transaction.apply(
        [&optWriter](LibraryWrite& write) -> Result<>
        {
          optWriter.emplace(write.tracks());
          return {};
        });

      if (!operationRes || !optWriter)
      {
        return 3;
      }

      if (commitFirst && !transaction.commit())
      {
        return 3;
      }

      std::ignore = optWriter->get(TrackId{1});
      return 3;
    }

    std::int32_t runPostOpenNativeReadFailure(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      [[maybe_unused]] auto const injection = lmdb::detail::ReadFaultInjection{MDB_PANIC};
      std::ignore = libraryRes->readTransaction();
      return 3;
    }

    std::optional<TrackId> createProbeTrack(WritableMusicLibrary& writable)
    {
      auto track = TrackBuilder::makeEmpty();
      track.property().uri("probe.flac");
      auto transaction = writable.writeTransaction();
      auto idRes = transaction.apply([&track](LibraryWrite& write)
                                     { return write.tracks().create(track, FileManifestBuilder::makeEmpty()); });

      if (!idRes || !transaction.commit())
      {
        return std::nullopt;
      }

      return *idRes;
    }

    std::int32_t runPostOpenTrackHalfRow(std::string_view const scratchName, bool const exerciseWriter)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        return 3;
      }

      auto const optTrackId = createProbeTrack(*writableRes);

      if (!optTrackId)
      {
        return 3;
      }

      auto corruptTransaction = writableRes->writeTransaction();
      auto const removed = exerciseWriter ? detail::PhysicalStoreAccess::tryRemoveHotTrackRecordForTest(
                                              library.tracks(), corruptTransaction, *optTrackId)
                                          : detail::PhysicalStoreAccess::tryRemoveColdTrackRecordForTest(
                                              library.tracks(), corruptTransaction, *optTrackId);

      if (!removed || !corruptTransaction.commit())
      {
        return 3;
      }

      if (exerciseWriter)
      {
        auto triggerTransaction = writableRes->writeTransaction();
        std::ignore = detail::PhysicalStoreAccess::writer(library.tracks(), triggerTransaction)
                        .get(*optTrackId, TrackStore::Reader::LoadMode::Both);
        return 3;
      }

      auto const read = library.readTransaction();
      std::ignore = library.tracks().reader(read).get(*optTrackId, TrackStore::Reader::LoadMode::Both);
      return 3;
    }

    std::int32_t runUnconsumedReadFaultInjection()
    {
      [[maybe_unused]] auto const injection = lmdb::detail::ReadFaultInjection{MDB_PANIC};
      return 3;
    }

    std::int32_t runPostOpenListCorruption(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        return 3;
      }

      auto preparedRes = ListBuilder::makeEmpty().name("Probe").prepare();

      if (!preparedRes)
      {
        return 3;
      }

      auto createTransaction = writableRes->writeTransaction();
      auto idRes = detail::PhysicalStoreAccess::writer(library.lists(), createTransaction).create(*preparedRes);

      if (!idRes || !createTransaction.commit())
      {
        return 3;
      }

      auto corruptTransaction = writableRes->writeTransaction();
      auto const corruptBytes = std::array{std::byte{0x42}};
      auto const corruptRes = corruptTransaction.apply(
        [&library, id = *idRes, &corruptBytes](LibraryWrite& write)
        { return detail::PhysicalStoreAccess::overwriteListRecordForTest(library.lists(), write, id, corruptBytes); });

      if (!corruptRes || !corruptTransaction.commit())
      {
        return 3;
      }

      auto const read = library.readTransaction();
      std::ignore = library.lists().reader(read).get(*idRes);
      return 3;
    }

    std::int32_t runPostOpenListParentBreach(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        return 3;
      }

      auto invalidParentRes = ListBuilder::makeEmpty().name("Invalid parent").parentId(ListId{999}).prepare();

      if (!invalidParentRes)
      {
        return 3;
      }

      auto corruptTransaction = writableRes->writeTransaction();
      auto parentIdRes =
        detail::PhysicalStoreAccess::writer(library.lists(), corruptTransaction).create(*invalidParentRes);

      if (!parentIdRes || !corruptTransaction.commit())
      {
        return 3;
      }

      auto candidate = ListBuilder::makeEmpty().name("Candidate").parentId(*parentIdRes);
      auto triggerTransaction = writableRes->writeTransaction();
      std::ignore =
        triggerTransaction.apply([&candidate](LibraryWrite& write) { return write.lists().create(candidate); });
      return 3;
    }

    std::int32_t runPostOpenListParentCycle(std::string_view const scratchName, bool const removeSubtree)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        return 3;
      }

      auto first = ListBuilder::makeEmpty().name("First");
      auto createTransaction = writableRes->writeTransaction();
      auto firstIdRes = createTransaction.apply([&first](LibraryWrite& write) { return write.lists().create(first); });

      if (!firstIdRes)
      {
        return 3;
      }

      auto second = ListBuilder::makeEmpty().name("Second").parentId(*firstIdRes);
      auto secondIdRes =
        createTransaction.apply([&second](LibraryWrite& write) { return write.lists().create(second); });

      if (!secondIdRes || !createTransaction.commit())
      {
        return 3;
      }

      auto firstInCycleRes = ListBuilder::makeEmpty().name("First").parentId(*secondIdRes).prepare();

      if (!firstInCycleRes)
      {
        return 3;
      }

      auto corruptTransaction = writableRes->writeTransaction();
      auto const corruptRes = corruptTransaction.apply(
        [&library, firstId = *firstIdRes, &firstInCycleRes](LibraryWrite& write)
        {
          return detail::PhysicalStoreAccess::overwriteListRecordForTest(
            library.lists(), write, firstId, firstInCycleRes->bytes());
        });

      if (!corruptRes || !corruptTransaction.commit())
      {
        return 3;
      }

      auto triggerTransaction = writableRes->writeTransaction();

      if (removeSubtree)
      {
        std::ignore = triggerTransaction.apply([rootId = *firstIdRes](LibraryWrite& write)
                                               { return write.lists().removeSubtree(rootId); });
        return 3;
      }

      auto candidate = ListBuilder::makeEmpty().name("Candidate").parentId(*firstIdRes);
      std::ignore =
        triggerTransaction.apply([&candidate](LibraryWrite& write) { return write.lists().create(candidate); });
      return 3;
    }

    std::int32_t runCarrierBindingBreach(WritableMusicLibrary& writable,
                                         FileManifestStore const& store,
                                         bool const removeMember)
    {
      auto member = TrackBuilder::makeEmpty();
      member.property()
        .uri("probe.flac")
        .sampleRate(SampleRate{44100})
        .segment(TrackSegment{.frameCount = 44100, .ordinal = 1});
      auto other = member;
      other.property().uri("other.flac");

      auto transaction = writable.writeTransaction();
      auto const createCarrier = [&transaction](TrackBuilder const& track)
      {
        return transaction.apply(
          [&track](LibraryWrite& write)
          { return write.tracks().createCarrier(std::span{&track, 1}, FileManifestBuilder::makeEmpty(), 44100); });
      };
      auto const idsRes = createCarrier(member);

      if (!idsRes || idsRes->size() != 1 || !createCarrier(other))
      {
        return 3;
      }

      auto const optOther = detail::PhysicalStoreAccess::writer(store, transaction).get("other.flac");

      if (!optOther)
      {
        return 3;
      }

      auto const payload = optOther->rawData();
      auto const bytes = std::vector<std::byte>{payload.begin(), payload.end()};

      if (!detail::PhysicalStoreAccess::tryOverwriteManifestRecordForTest(store, transaction, "probe.flac", bytes) ||
          !transaction.commit())
      {
        return 3;
      }

      auto triggerTransaction = writable.writeTransaction();

      if (removeMember)
      {
        std::ignore =
          triggerTransaction.apply([id = idsRes->front()](LibraryWrite& write) { return write.tracks().remove(id); });
        return 3;
      }

      std::ignore =
        triggerTransaction.apply([id = idsRes->front(), &member](LibraryWrite& write)
                                 { return write.tracks().replace(id, member, FileManifestBuilder::makeEmpty()); });
      return 3;
    }

    std::int32_t runManifestProbe(std::string_view const scratchName, std::string_view const scenario)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        return 3;
      }

      auto const& store = library.manifest();

      if (auto const removeMember = scenario == "post-open-carrier-remove-binding-breach";
          removeMember || scenario == "post-open-carrier-binding-breach")
      {
        return runCarrierBindingBreach(*writableRes, store, removeMember);
      }

      auto const optId = createProbeTrack(*writableRes);

      if (!optId)
      {
        return 3;
      }

      if (scenario == "post-open-manifest-binding-breach")
      {
        auto transaction = writableRes->writeTransaction();

        if (!detail::PhysicalStoreAccess::writer(store, transaction).tryRemove("probe.flac") || !transaction.commit())
        {
          return 3;
        }

        auto update = TrackBuilder::makeEmpty();
        auto triggerTransaction = writableRes->writeTransaction();
        std::ignore = triggerTransaction.apply([id = *optId, &update](LibraryWrite& write)
                                               { return write.tracks().updateHot(id, update); });
        return 3;
      }

      if (scenario.ends_with("-bad-key-padding"))
      {
        auto transaction = writableRes->writeTransaction();

        if (!detail::PhysicalStoreAccess::tryCorruptManifestKeyPaddingForTest(store, transaction, "probe.flac") ||
            !transaction.commit())
        {
          return 3;
        }
      }
      else if (scenario.ends_with("-bad-payload"))
      {
        auto transaction = writableRes->writeTransaction();
        auto const bytes = FileManifestBuilder::makeEmpty().trackId(*optId).audioPayloadLength(1).serialize();

        if (!detail::PhysicalStoreAccess::tryOverwriteManifestRecordForTest(store, transaction, "probe.flac", bytes) ||
            !transaction.commit())
        {
          return 3;
        }
      }

      auto const uri = std::string_view{scenario.ends_with("-bad-uri") ? "folder/../probe.flac" : "probe.flac"};

      if (scenario.starts_with("manifest-writer-"))
      {
        auto transaction = writableRes->writeTransaction();
        std::ignore = detail::PhysicalStoreAccess::writer(store, transaction).get(uri);
        return 3;
      }

      auto const read = library.readTransaction();
      auto const reader = store.reader(read);

      if (scenario.starts_with("manifest-cursor-"))
      {
        if (auto const it = reader.begin(); it != reader.end())
        {
          std::ignore = *it;
        }
      }
      else
      {
        std::ignore = reader.get(uri);
      }

      return 3;
    }

    std::int32_t runRevisionExhaustion(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto const databasePath = scratchPath / "db";

      {
        auto const libraryRes = MusicLibrary::open(
          scratchPath, databasePath, MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

        if (!libraryRes)
        {
          return 3;
        }
      }

      {
        auto environmentRes = lmdb::Environment::open(databasePath,
                                                      lmdb::Environment::Options{
                                                        .flags = lmdb::kEnvNoTls,
                                                        .maxDatabases = 8,
                                                        .pinnedMapBytes = std::size_t{16} * 1024U * 1024U,
                                                      });

        if (!environmentRes)
        {
          return 3;
        }

        auto transactionRes = lmdb::WriteTransaction::begin(*environmentRes);

        if (!transactionRes)
        {
          return 3;
        }

        auto metadataRes = lmdb::IntegerKeyDatabase::open(*transactionRes, "meta");
        constexpr auto kMaximumValidRevision = std::numeric_limits<std::uint64_t>::max() - 1U;

        if (!metadataRes ||
            !metadataRes->writer(*transactionRes)
               .create(kLibraryRevisionRecordId, utility::bytes::view(kMaximumValidRevision)) ||
            !transactionRes->commit())
        {
          return 3;
        }
      }

      auto libraryRes = MusicLibrary::open(
        scratchPath, databasePath, MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto writableRes = WritableMusicLibrary::acquire(*libraryRes);

      if (!writableRes)
      {
        return 3;
      }

      std::ignore = writableRes->writeTransaction();
      return 3;
    }

    std::int32_t runLmdbContract(std::string_view const scratchName, std::string_view const scenario)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto const invalidIntegerKey = scenario == "lmdb-invalid-integer-key";
      auto const emptyLowerBoundKey = scenario == "lmdb-empty-lower-bound-key";

      if (invalidIntegerKey && !trySeedInvalidIntegerKeyDatabase(scratchPath))
      {
        return 3;
      }

      auto environmentRes =
        lmdb::Environment::open(scratchPath, lmdb::Environment::Options{.flags = lmdb::kEnvNoTls, .maxDatabases = 8});

      if (!environmentRes)
      {
        return 3;
      }

      auto setupRes = lmdb::WriteTransaction::begin(*environmentRes);

      if (!setupRes)
      {
        return 3;
      }

      if (emptyLowerBoundKey)
      {
        auto databaseRes = lmdb::ByteKeyDatabase::open(*setupRes, "probe");

        if (!databaseRes || !setupRes->commit())
        {
          return 3;
        }

        auto readRes = lmdb::ReadTransaction::begin(*environmentRes);

        if (!readRes)
        {
          return 3;
        }

        std::ignore = databaseRes->reader(*readRes).lowerBound(std::span<std::byte const>{});
        return 3;
      }

      auto databaseRes = invalidIntegerKey ? lmdb::IntegerKeyDatabase::openExisting(*setupRes, "probe")
                                           : lmdb::IntegerKeyDatabase::open(*setupRes, "probe");

      if (!databaseRes)
      {
        return 3;
      }

      if (scenario == "lmdb-writer-after-commit" || scenario == "lmdb-writer-from-finished")
      {
        auto writer = databaseRes->writer(*setupRes);

        if (!writer.create(1, utility::bytes::view(std::string_view{"probe"})) || !setupRes->commit())
        {
          return 3;
        }

        if (scenario == "lmdb-writer-from-finished")
        {
          auto const postCommitWriter = databaseRes->writer(*setupRes);
          std::ignore = postCommitWriter.get(1);
          return 3;
        }

        std::ignore = writer.get(1);
        return 3;
      }

      if (scenario == "lmdb-unvalidated-read-off-owner-thread")
      {
        auto rawDatabaseRes = lmdb::detail::UnvalidatedDatabase::openExisting(*setupRes, "probe");

        if (!rawDatabaseRes ||
            !databaseRes->writer(*setupRes).create(1, utility::bytes::view(std::string_view{"probe"})))
        {
          return 3;
        }

        // Publish a stationary owner; concurrent teardown is not part of this check.
        auto foreign = std::jthread{[&]
                                    {
                                      std::uint32_t const key = 1;
                                      std::ignore = rawDatabaseRes->getRaw(*setupRes, utility::bytes::view(key));
                                    }};
        foreign.join();
        return 3;
      }

      if (scenario == "lmdb-writer-off-owner-thread" || scenario == "lmdb-write-reader-off-owner-thread" ||
          scenario == "lmdb-write-commit-off-owner-thread")
      {
        auto writer = databaseRes->writer(*setupRes);
        auto reader = databaseRes->reader(*setupRes);

        if (!writer.create(1, utility::bytes::view(std::string_view{"probe"})))
        {
          return 3;
        }

        // Each operation must fail on the foreign thread before native access.
        auto foreign = std::jthread{[&]
                                    {
                                      if (scenario == "lmdb-writer-off-owner-thread")
                                      {
                                        std::ignore = writer.get(1);
                                      }
                                      else if (scenario == "lmdb-write-reader-off-owner-thread")
                                      {
                                        std::ignore = reader.get(1);
                                      }
                                      else
                                      {
                                        std::ignore = setupRes->commit();
                                      }
                                    }};
        foreign.join();
        return 3;
      }

      if (scenario == "lmdb-reader-after-write-commit" || scenario == "lmdb-iterator-after-write-commit")
      {
        auto writer = databaseRes->writer(*setupRes);

        if (!writer.create(1, utility::bytes::view(std::string_view{"probe"})))
        {
          return 3;
        }

        auto const reader = databaseRes->reader(*setupRes);
        auto const iterator = reader.begin();

        if (!setupRes->commit())
        {
          return 3;
        }

        if (scenario == "lmdb-reader-after-write-commit")
        {
          std::ignore = reader.get(1);
        }

        std::ignore = iterator->first;
        return 3;
      }

      if (scenario == "lmdb-read-transaction-ended-with-open-iterator" ||
          scenario == "lmdb-read-transaction-replaced-with-open-iterator")
      {
        if (!databaseRes->writer(*setupRes).create(1, utility::bytes::view(std::string_view{"probe"})) ||
            !setupRes->commit())
        {
          return 3;
        }

        auto readRes = lmdb::ReadTransaction::begin(*environmentRes);

        if (!readRes)
        {
          return 3;
        }

        auto const iterator = databaseRes->reader(*readRes).begin();

        if (scenario == "lmdb-read-transaction-replaced-with-open-iterator")
        {
          auto replacementRes = lmdb::ReadTransaction::begin(*environmentRes);

          if (!replacementRes)
          {
            return 3;
          }

          *readRes = std::move(*replacementRes);
          return 3;
        }

        {
          auto const ending = std::move(*readRes);
        }

        return 3;
      }

      if (invalidIntegerKey)
      {
        if (!setupRes->commit())
        {
          return 3;
        }

        auto readRes = lmdb::ReadTransaction::begin(*environmentRes);

        if (!readRes)
        {
          return 3;
        }

        auto const iterator = databaseRes->reader(*readRes).begin();
        std::ignore = static_cast<std::uint32_t>(iterator->first);
        return 3;
      }

      if (!setupRes->commit())
      {
        return 3;
      }

      auto sourceRes = lmdb::ReadTransaction::begin(*environmentRes);

      if (!sourceRes)
      {
        return 3;
      }

      [[maybe_unused]] auto const destination = lmdb::ReadTransaction{std::move(*sourceRes)};
      std::ignore = databaseRes->reader(*sourceRes);
      return 3;
    }

    std::int32_t runDatabaseOpenAdmissionRelease(std::string_view const scratchName, std::string_view const scenario)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto const firstPath = scratchPath / "first-environment";
      auto const secondPath = scratchPath / "second-environment";
      auto error = std::error_code{};
      std::filesystem::create_directories(firstPath, error);

      if (error)
      {
        return 3;
      }

      std::filesystem::create_directories(secondPath, error);

      if (error)
      {
        return 3;
      }

      bool const failsCommit = scenario == "lmdb-database-open-admission-release-failed-commit";
      // Apple Silicon uses 16 KiB pages; this still leaves room for the named
      // database and its staged record before an oversized value exhausts it.
      constexpr std::uint64_t kSmallMapBytes = std::uint64_t{256} * 1024;
      auto firstEnvironmentRes = lmdb::Environment::open(firstPath,
                                                         lmdb::Environment::Options{
                                                           .flags = lmdb::kEnvNoTls,
                                                           .maxDatabases = 8,
                                                           .pinnedMapBytes = failsCommit ? kSmallMapBytes : 0,
                                                         });
      auto secondEnvironmentRes =
        lmdb::Environment::open(secondPath, lmdb::Environment::Options{.flags = lmdb::kEnvNoTls, .maxDatabases = 8});

      if (!firstEnvironmentRes || !secondEnvironmentRes)
      {
        return 3;
      }

      auto firstTransactionRes = lmdb::WriteTransaction::begin(*firstEnvironmentRes);

      if (!firstTransactionRes)
      {
        return 3;
      }

      auto firstTransactionPtr = std::make_unique<lmdb::WriteTransaction>(std::move(*firstTransactionRes));

      auto firstDatabaseRes = lmdb::IntegerKeyDatabase::open(*firstTransactionPtr, "first");

      if (!firstDatabaseRes ||
          !firstDatabaseRes->writer(*firstTransactionPtr).create(1, utility::bytes::view(std::string_view{"staged"})))
      {
        return 3;
      }

      auto contentionSignal = std::binary_semaphore{0};
      auto second = std::async(std::launch::async,
                               [&]
                               {
                                 auto transactionRes = lmdb::WriteTransaction::begin(*secondEnvironmentRes);

                                 if (!transactionRes)
                                 {
                                   return false;
                                 }

                                 [[maybe_unused]] auto const probe =
                                   lmdb::detail::DatabaseOpenAdmissionProbe{contentionSignal};
                                 auto const databaseRes = lmdb::IntegerKeyDatabase::open(*transactionRes, "second");
                                 return databaseRes.has_value() && transactionRes->commit().has_value();
                               });

      contentionSignal.acquire();

      if (scenario == "lmdb-database-open-admission-release-commit")
      {
        if (!firstTransactionPtr->commit())
        {
          return 3;
        }
      }
      else if (scenario == "lmdb-database-open-admission-release-abort")
      {
        firstTransactionPtr->abort();
      }
      else if (scenario == "lmdb-database-open-admission-release-destruction")
      {
        firstTransactionPtr.reset();
      }
      else if (scenario == "lmdb-database-open-admission-release-move-assignment")
      {
        // Replacing by a finished writer must abort before unlocking admission.
        *firstTransactionPtr = std::move(*firstTransactionRes);
      }
      else if (failsCommit)
      {
        // A map-full mutation poisons the native writer, so its commit fails.
        auto const oversized = std::string(static_cast<std::size_t>(kSmallMapBytes) * 4U, 'x');

        try
        {
          std::ignore =
            firstDatabaseRes->writer(*firstTransactionPtr).create(2, utility::bytes::view(std::string_view{oversized}));
          return 3;
        }
        catch (lmdb::detail::TransactionFailure const& failure)
        {
          if (failure.error().code != Error::Code::StorageFull)
          {
            return 3;
          }
        }

        if (firstTransactionPtr->commit() || !firstTransactionPtr->isFinished())
        {
          return 3;
        }
      }
      else if (scenario == "lmdb-database-open-admission-release-move-round-trip")
      {
        auto moved = lmdb::WriteTransaction{std::move(*firstTransactionPtr)};
        *firstTransactionPtr = std::move(moved);
        auto* const sameOwner = firstTransactionPtr.get();
        *firstTransactionPtr = std::move(*sameOwner);

        if (!firstTransactionPtr->commit())
        {
          return 3;
        }
      }
      else
      {
        return 2;
      }

      if (!second.get())
      {
        return 3;
      }

      // A fresh writer also proves the first native writer ended. Aborted
      // creation, including a failed commit, disappears; commit through moved
      // ownership preserves payload.
      // This observes termination after the terminal call returns, not the
      // relative order of native termination and admission unlock inside it.
      auto verificationRes = lmdb::WriteTransaction::begin(*firstEnvironmentRes);

      if (!verificationRes)
      {
        return 3;
      }

      auto databaseRes = lmdb::IntegerKeyDatabase::openExisting(*verificationRes, "first");
      bool const committed = scenario == "lmdb-database-open-admission-release-commit" ||
                             scenario == "lmdb-database-open-admission-release-move-round-trip";

      if (committed)
      {
        if (!databaseRes)
        {
          return 3;
        }

        auto const optValue = databaseRes->reader(*verificationRes).get(1);

        if (!optValue || utility::bytes::stringView(*optValue) != "staged")
        {
          return 3;
        }
      }
      else if (databaseRes || databaseRes.error().code != Error::Code::NotFound)
      {
        return 3;
      }

      return writeObservation(scenario);
    }

    template<typename Database, typename Key>
    bool hasBindingValue(Database const& database,
                         lmdb::ReadTransaction const& owner,
                         Key const key,
                         std::string_view const expected)
    {
      auto const reader = database.reader(owner);
      auto const optValue = reader.get(key);
      auto const iterator = reader.begin();
      return optValue && utility::bytes::stringView(*optValue) == expected && reader.entryCount() == 1 &&
             iterator != reader.end() && utility::bytes::stringView(iterator->second) == expected;
    }

    template<typename Database, typename Transaction, typename Key>
    std::int32_t runRetainedBindingLifetime(std::string_view const scratchName,
                                            std::string_view const scenario,
                                            Key const key)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto const firstPath = scratchPath / "first";
      auto const secondPath = scratchPath / "second";
      auto error = std::error_code{};
      std::filesystem::create_directories(firstPath, error);

      if (error)
      {
        return 3;
      }

      std::filesystem::create_directories(secondPath, error);

      if (error)
      {
        return 3;
      }

      auto environmentRes = lmdb::Environment::open(firstPath, {.flags = lmdb::kEnvNoTls, .maxDatabases = 2});
      auto replacementEnvironmentRes =
        lmdb::Environment::open(secondPath, {.flags = lmdb::kEnvNoTls, .maxDatabases = 2});

      if (!environmentRes || !replacementEnvironmentRes)
      {
        return 3;
      }

      auto setupRes = lmdb::WriteTransaction::begin(*environmentRes);

      if (!setupRes)
      {
        return 3;
      }

      auto databaseRes = Database::open(*setupRes, "records");

      if (!databaseRes ||
          !databaseRes->writer(*setupRes).create(key, utility::bytes::view(std::string_view{"original"})) ||
          !setupRes->commit())
      {
        return 3;
      }

      auto replacementSetupRes = lmdb::WriteTransaction::begin(*replacementEnvironmentRes);

      if (!replacementSetupRes)
      {
        return 3;
      }

      auto replacementDatabaseRes = Database::open(*replacementSetupRes, "records");

      if (!replacementDatabaseRes ||
          !replacementDatabaseRes->writer(*replacementSetupRes)
             .create(key, utility::bytes::view(std::string_view{"replacement"})) ||
          !replacementSetupRes->commit())
      {
        return 3;
      }

      auto ownerRes = Transaction::begin(*environmentRes);

      if (!ownerRes)
      {
        return 3;
      }

      auto owner = Transaction{std::move(*ownerRes)};
      constexpr bool kWritable = std::is_same_v<Transaction, lmdb::WriteTransaction>;
      auto const expected = kWritable ? std::string_view{"staged"} : std::string_view{"original"};

      if constexpr (kWritable)
      {
        if (!databaseRes->writer(owner).update(key, utility::bytes::view(expected)))
        {
          return 3;
        }
      }

      // Borrow the read base, but transfer only the complete transaction below.
      auto const reader = databaseRes->reader(static_cast<lmdb::ReadTransaction const&>(owner));
      auto iterator = reader.begin();

      if constexpr (std::is_same_v<Database, lmdb::ByteKeyDatabase>)
      {
        if (scenario.ends_with("seek-dereference") || scenario.ends_with("seek-advance"))
        {
          iterator = reader.lowerBound(key);
        }
      }

      // Preserve captured identity through both iterator move operations too.
      auto movedIterator = typename Database::Reader::Iterator{std::move(iterator)};
      iterator = std::move(movedIterator);
      auto optMoved = std::optional<Transaction>{};

      if (scenario.contains("-construction-") || scenario.contains("-round-trip-") ||
          scenario.contains("-move-out-rebind-") || scenario.contains("-rebuild-in-place-"))
      {
        optMoved.emplace(std::move(owner));

        if (!hasBindingValue(*databaseRes, *optMoved, key, expected))
        {
          return 3;
        }
      }

      if (scenario.contains("-round-trip-"))
      {
        owner = std::move(*optMoved);

        if (!hasBindingValue(*databaseRes, owner, key, expected))
        {
          return 3;
        }
      }
      else if (scenario.contains("-rebuild-in-place-"))
      {
        // Only the complete readonly owner is transparently replaced here;
        // write-backed readers point to a potentially overlapping base subobject.
        if constexpr (std::is_same_v<Transaction, lmdb::ReadTransaction>)
        {
          std::destroy_at(&owner);
          std::construct_at(&owner, std::move(*optMoved));

          if (!hasBindingValue(*databaseRes, owner, key, expected))
          {
            return 3;
          }
        }
        else
        {
          return 2;
        }
      }
      else if (scenario.contains("-replacement-") || scenario.contains("-move-out-rebind-"))
      {
        if constexpr (std::is_same_v<Transaction, lmdb::ReadTransaction>)
        {
          // Replacing a read-only owner ends its native transaction, which an
          // open cursor must not outlive. A retained iterator is rejected by the
          // replacement itself, so only reader operations keep it closed here.
          bool const iteratorOperation = scenario.ends_with("dereference") || scenario.ends_with("advance");

          if (scenario.contains("-replacement-") && !iteratorOperation)
          {
            iterator = {};
          }
        }

        // No native writer acquisition or DBI open while holding admission:
        // both DBIs were committed before either retained-token writer began.
        auto replacementRes = Transaction::begin(*replacementEnvironmentRes);

        if (!replacementRes)
        {
          return 3;
        }

        owner = std::move(*replacementRes);

        if (!hasBindingValue(*replacementDatabaseRes, owner, key, "replacement"))
        {
          return 3;
        }
      }
      else if (!scenario.contains("-construction-"))
      {
        return 2;
      }

      if (scenario.ends_with("-get"))
      {
        std::ignore = reader.get(key);
      }
      else if (scenario.ends_with("-count"))
      {
        std::ignore = reader.entryCount();
      }
      else if (scenario.ends_with("-begin"))
      {
        std::ignore = reader.begin();
      }
      else if (scenario.ends_with("-advance"))
      {
        ++iterator;
      }
      else if (scenario.ends_with("-seek-dereference"))
      {
        std::ignore = *iterator;
      }
      else if (scenario.ends_with("-dereference"))
      {
        std::ignore = iterator->first;
      }
      else if constexpr (std::is_same_v<Database, lmdb::ByteKeyDatabase>)
      {
        if (scenario.ends_with("-lower-bound"))
        {
          std::ignore = reader.lowerBound(key);
        }
      }

      return 3;
    }

    template<typename Writer, typename Key>
    void exerciseStaleWriter(Writer& writer, Key const key, std::string_view const scenario)
    {
      if (scenario.ends_with("-clear"))
      {
        std::ignore = writer.clear();
      }
      else if (scenario.ends_with("-get"))
      {
        std::ignore = writer.get(key);
      }
      else if (scenario.ends_with("-create"))
      {
        std::ignore = writer.create(key, utility::bytes::view(std::string_view{"invalid"}));
      }
      else if (scenario.ends_with("-update"))
      {
        std::ignore = writer.update(key, utility::bytes::view(std::string_view{"invalid"}));
      }
      else if (scenario.ends_with("-delete"))
      {
        std::ignore = writer.tryDelete(key);
      }
      else if constexpr (std::is_same_v<Writer, lmdb::IntegerKeyDatabase::Writer>)
      {
        if (scenario.ends_with("-append"))
        {
          std::ignore = writer.append(utility::bytes::view(std::string_view{"invalid"}));
        }
        else if (scenario.ends_with("-max"))
        {
          std::ignore = writer.maxKey();
        }
      }
    }

    template<typename Database, typename Key>
    std::int32_t runWriterBindingLifetime(std::string_view const scratchName,
                                          std::string_view const scenario,
                                          Key const key)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto const firstPath = scratchPath / "first";
      auto const secondPath = scratchPath / "second";
      auto error = std::error_code{};
      std::filesystem::create_directories(firstPath, error);

      if (error)
      {
        return 3;
      }

      std::filesystem::create_directories(secondPath, error);

      if (error)
      {
        return 3;
      }

      auto environmentRes = lmdb::Environment::open(firstPath, {.flags = lmdb::kEnvNoTls, .maxDatabases = 2});
      auto replacementEnvironmentRes =
        lmdb::Environment::open(secondPath, {.flags = lmdb::kEnvNoTls, .maxDatabases = 2});

      if (!environmentRes || !replacementEnvironmentRes)
      {
        return 3;
      }

      auto setupRes = lmdb::WriteTransaction::begin(*environmentRes);

      if (!setupRes)
      {
        return 3;
      }

      auto databaseRes = Database::open(*setupRes, "records");

      if (!databaseRes ||
          !databaseRes->writer(*setupRes).create(key, utility::bytes::view(std::string_view{"original"})) ||
          !setupRes->commit())
      {
        return 3;
      }

      auto replacementSetupRes = lmdb::WriteTransaction::begin(*replacementEnvironmentRes);

      if (!replacementSetupRes)
      {
        return 3;
      }

      auto replacementDatabaseRes = Database::open(*replacementSetupRes, "records");

      if (!replacementDatabaseRes ||
          !replacementDatabaseRes->writer(*replacementSetupRes)
             .create(key, utility::bytes::view(std::string_view{"replacement"})) ||
          !replacementSetupRes->commit())
      {
        return 3;
      }

      // Retained DBIs avoid acquiring another native writer while admission is held.
      auto ownerRes = lmdb::WriteTransaction::begin(*environmentRes);

      if (!ownerRes)
      {
        return 3;
      }

      auto owner = lmdb::WriteTransaction{std::move(*ownerRes)};
      auto writer = databaseRes->writer(owner);

      if (!writer.update(key, utility::bytes::view(std::string_view{"staged"})))
      {
        return 3;
      }

      if (scenario.contains("-wrapper-construction-"))
      {
        [[maybe_unused]] auto const moved = typename Database::Writer{std::move(writer)};
        // Deliberately exercise the moved-from wrapper contract.
        exerciseStaleWriter(writer, key, scenario);
        return 3;
      }

      if (scenario.contains("-wrapper-assignment-"))
      {
        auto destination = databaseRes->writer(owner);
        destination = std::move(writer);
        // Deliberately exercise the moved-from wrapper contract.
        exerciseStaleWriter(writer, key, scenario);
        return 3;
      }

      // Both wrapper moves must retain the old captured identity, not recapture it.
      auto movedWriter = typename Database::Writer{std::move(writer)};
      writer = std::move(movedWriter);
      auto optMovedOwner = std::optional<lmdb::WriteTransaction>{};
      auto const* currentDatabase = &*databaseRes;
      auto* currentOwner = &owner;
      auto expected = std::string_view{"staged"};

      if (scenario.contains("-committed-rebind-"))
      {
        if (!owner.commit())
        {
          return 3;
        }

        auto replacementRes = lmdb::WriteTransaction::begin(*environmentRes);

        if (!replacementRes)
        {
          return 3;
        }

        owner = std::move(*replacementRes);
      }
      else if (scenario.contains("-round-trip-") || scenario.contains("-construction-") ||
               scenario.contains("-move-out-rebind-") || scenario.contains("-rebuild-in-place-"))
      {
        optMovedOwner.emplace(std::move(owner));
        currentOwner = nullptr;

        if (!hasBindingValue(*databaseRes, *optMovedOwner, key, "staged"))
        {
          return 3;
        }

        if (scenario.contains("-round-trip-"))
        {
          // The same native handle returns; only the owner-local generation changes.
          owner = std::move(*optMovedOwner);
          currentOwner = &owner;
        }
        else if (scenario.contains("-rebuild-in-place-"))
        {
          // Return the still-live native handle to a new complete owner lifetime.
          std::destroy_at(&owner);
          std::construct_at(&owner, std::move(*optMovedOwner));
          currentOwner = &owner;
        }
      }
      else if (!scenario.contains("-replacement-"))
      {
        return 2;
      }

      if (scenario.contains("-replacement-") || scenario.contains("-move-out-rebind-"))
      {
        auto replacementRes = lmdb::WriteTransaction::begin(*replacementEnvironmentRes);

        if (!replacementRes)
        {
          return 3;
        }

        owner = std::move(*replacementRes);
        currentOwner = &owner;
        currentDatabase = &*replacementDatabaseRes;
        expected = "replacement";
      }

      if (currentOwner != nullptr)
      {
        if (!currentOwner->isActive())
        {
          return 3;
        }

        auto fresh = currentDatabase->writer(*currentOwner);

        if (auto const optValue = fresh.get(key);
            !optValue || utility::bytes::stringView(*optValue) != expected ||
            !fresh.update(key, utility::bytes::view(std::string_view{"fresh binding"})))
        {
          return 3;
        }
      }

      // Moving a stale wrapper must transfer its captured identity unchanged,
      // rather than silently rebinding it to the owner's replacement lifetime.
      auto retainedWriter = typename Database::Writer{std::move(writer)};
      writer = std::move(retainedWriter);
      auto* const sameWriter = &writer;
      writer = std::move(*sameWriter);

      // In particular clear() uses no stale cursor: committed-rebind must fail
      // even without allocator reuse of the native transaction or cursor address.
      exerciseStaleWriter(writer, key, scenario);
      return 3;
    }

    std::int32_t runWriterBaseTransfer(std::string_view const scratchName, std::string_view const scenario)
    {
      auto const path = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto environmentRes = lmdb::Environment::open(path, {.flags = lmdb::kEnvNoTls, .maxDatabases = 2});

      if (!environmentRes)
      {
        return 3;
      }

      auto writerRes = lmdb::WriteTransaction::begin(*environmentRes);

      if (!writerRes || !lmdb::IntegerKeyDatabase::open(*writerRes, "probe"))
      {
        return 3;
      }

      auto optMovedWriter = std::optional<lmdb::WriteTransaction>{};

      if (scenario.contains("finished"))
      {
        writerRes->abort();
      }
      else if (scenario.contains("committed"))
      {
        if (!writerRes->commit())
        {
          return 3;
        }
      }
      else if (scenario.contains("moved-from"))
      {
        optMovedWriter.emplace(std::move(*writerRes));
      }

      auto& base = static_cast<lmdb::ReadTransaction&>(*writerRes);

      if (scenario.contains("construct"))
      {
        [[maybe_unused]] auto const sliced = lmdb::ReadTransaction{std::move(base)};
      }
      else if (scenario.contains("self"))
      {
        auto* const sameBase = &base;
        base = std::move(*sameBase);
      }
      else
      {
        auto readerRes = lmdb::ReadTransaction::begin(*environmentRes);

        if (!readerRes)
        {
          return 3;
        }

        if (scenario.contains("destination"))
        {
          base = std::move(*readerRes);
        }
        else
        {
          *readerRes = std::move(base);
        }
      }

      return 3;
    }

    std::int32_t runTransactionOperationContract(std::string_view const scratchName, std::string_view const scenario)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = MusicLibrary::open(
        scratchPath, scratchPath / "db", MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto library = std::move(*libraryRes);
      auto writableRes = WritableMusicLibrary::acquire(library);

      if (!writableRes)
      {
        return 3;
      }

      auto transaction = writableRes->writeTransaction();

      if (scenario == "nested-apply")
      {
        std::ignore = transaction.apply(
          [&transaction](LibraryWrite&) -> Result<>
          {
            return transaction.apply([](LibraryWrite&) -> Result<> { return {}; });
          });
        return 3;
      }

      if (scenario == "commit-during-apply")
      {
        std::ignore = transaction.apply([&transaction](LibraryWrite&) -> Result<> { return transaction.commit(); });
        return 3;
      }

      if (scenario == "terminated-during-apply")
      {
        std::ignore = transaction.apply(
          [&transaction](LibraryWrite&) -> Result<>
          {
            transaction.abort();
            return {};
          });
        return 3;
      }

      if (scenario == "terminated-during-failed-apply")
      {
        std::ignore = transaction.apply(
          [&transaction](LibraryWrite&) -> Result<>
          {
            transaction.abort();
            return makeFailure(Error::Code::InvalidState, "probe failure");
          });
        return 3;
      }

      if (scenario == "terminated-during-throw")
      {
        std::ignore = transaction.apply(
          [&transaction](LibraryWrite&) -> Result<>
          {
            transaction.abort();
            throw std::runtime_error{"probe failure"};
          });
        return 3;
      }

      return 2;
    }
  } // namespace

  std::int32_t runLibraryProbeScenario(std::string_view const scenario)
  {
    auto const [name, scratchName] = splitScenario(scenario);

    if (name == "normal-observation")
    {
      if (std::fputs("Library probe diagnostic-only marker\n", stderr) < 0 || std::fflush(stderr) != 0)
      {
        return 3;
      }

      return writeObservation("observation=probe-ready");
    }

    if (name == "oversized-standard-output")
    {
      auto const output = std::string(std::size_t{128} * 1024, 'x');

      if (std::fwrite(output.data(), 1, output.size(), stdout) != output.size() || std::fflush(stdout) != 0)
      {
        return 3;
      }

      return 0;
    }

    if (name == "writer-conflict")
    {
      return runWriterConflict(scratchName);
    }

    if (name == "open-busy")
    {
      return runOpenBusy(scratchName);
    }

    if (name == "commit-dictionary")
    {
      return runCommitRevision(scratchName, true);
    }

    if (name == "commit-revision")
    {
      return runCommitRevision(scratchName);
    }

    if (name == "default-reader-capacity")
    {
      return runDefaultReaderCapacity(scratchName);
    }

    if (name == "fresh-reader-capacity-exhaustion")
    {
      return runFreshReaderCapacityExhaustion(scratchName);
    }

    if (name == "abandon-reader" && !scratchName.empty())
    {
      return runAbandonReader(scratchName);
    }

    if (name == "reopen-after-abandoned-reader" && !scratchName.empty())
    {
      return runReopenAfterAbandonedReader(scratchName);
    }

    if (name == "cross-library-write-revision" || name == "cross-library-operation-metadata")
    {
      return runCrossLibraryFact(scratchName, name);
    }

    if (name == "list-builder-invalid-view")
    {
      std::ignore = ListBuilder::fromView(ListView{std::span<std::byte const>{}});
    }

    if (name == "manifest-builder-invalid-view")
    {
      std::ignore = FileManifestBuilder::fromView(FileManifestView{std::span<std::byte const>{}});
    }

    if (name == "manifest-bind-zero-track")
    {
      if (auto unboundRes = FileManifestBuilder::makeEmpty().validate("probe.flac"); unboundRes)
      {
        std::ignore = std::move(*unboundRes).bind(kInvalidTrackId);
      }
    }

    if (name == "manifest-bind-consumed")
    {
      if (auto unboundRes = FileManifestBuilder::makeEmpty().validate("probe.flac"); unboundRes)
      {
        std::ignore = std::move(*unboundRes).bind(TrackId{1});
        // The probe deliberately rebinds a consumed manifest.
        std::ignore = std::move(*unboundRes).bind(TrackId{2});
      }
    }

    if (name == "list-store-zero-update")
    {
      return runZeroListUpdate(scratchName);
    }

    if (name == "track-writer-after-commit")
    {
      return runTrackWriterOutsideOperation(scratchName, true);
    }

    if (name == "track-writer-after-apply")
    {
      return runTrackWriterOutsideOperation(scratchName, false);
    }

    if (name == "post-open-native-read-failure")
    {
      return runPostOpenNativeReadFailure(scratchName);
    }

    if (name == "post-open-track-reader-half-row")
    {
      return runPostOpenTrackHalfRow(scratchName, false);
    }

    if (name == "post-open-track-writer-half-row")
    {
      return runPostOpenTrackHalfRow(scratchName, true);
    }

    if (name == "lmdb-read-fault-injection-unconsumed")
    {
      return runUnconsumedReadFaultInjection();
    }

    if (name == "post-open-list-corruption")
    {
      return runPostOpenListCorruption(scratchName);
    }

    if (name == "post-open-list-parent-breach")
    {
      return runPostOpenListParentBreach(scratchName);
    }

    if (name == "post-open-list-parent-cycle")
    {
      return runPostOpenListParentCycle(scratchName, false);
    }

    if (name == "post-open-list-subtree-cycle")
    {
      return runPostOpenListParentCycle(scratchName, true);
    }

    if (name == "post-open-manifest-binding-breach" || name == "post-open-carrier-binding-breach" ||
        name == "post-open-carrier-remove-binding-breach" || name.starts_with("manifest-reader-") ||
        name.starts_with("manifest-writer-") || name.starts_with("manifest-cursor-"))
    {
      return runManifestProbe(scratchName, name);
    }

    if (name == "revision-exhaustion")
    {
      return runRevisionExhaustion(scratchName);
    }

    if (name == "lmdb-reader-moved-from" || name == "lmdb-writer-after-commit" || name == "lmdb-writer-from-finished" ||
        name == "lmdb-reader-after-write-commit" || name == "lmdb-iterator-after-write-commit" ||
        name == "lmdb-read-transaction-ended-with-open-iterator" ||
        name == "lmdb-read-transaction-replaced-with-open-iterator" || name == "lmdb-invalid-integer-key" ||
        name == "lmdb-empty-lower-bound-key" || name == "lmdb-writer-off-owner-thread" ||
        name == "lmdb-write-reader-off-owner-thread" || name == "lmdb-write-commit-off-owner-thread" ||
        name == "lmdb-unvalidated-read-off-owner-thread")
    {
      return runLmdbContract(scratchName, name);
    }

    if (name == "lmdb-database-open-admission-release-commit" || name == "lmdb-database-open-admission-release-abort" ||
        name == "lmdb-database-open-admission-release-destruction" ||
        name == "lmdb-database-open-admission-release-move-assignment" ||
        name == "lmdb-database-open-admission-release-move-round-trip" ||
        name == "lmdb-database-open-admission-release-failed-commit")
    {
      return runDatabaseOpenAdmissionRelease(scratchName, name);
    }

    if (name.starts_with("lmdb-binding-integer-read-"))
    {
      return runRetainedBindingLifetime<lmdb::IntegerKeyDatabase, lmdb::ReadTransaction>(
        scratchName, name, std::uint32_t{1});
    }

    if (name.starts_with("lmdb-binding-integer-write-"))
    {
      return runRetainedBindingLifetime<lmdb::IntegerKeyDatabase, lmdb::WriteTransaction>(
        scratchName, name, std::uint32_t{1});
    }

    if (name.starts_with("lmdb-binding-byte-read-"))
    {
      return runRetainedBindingLifetime<lmdb::ByteKeyDatabase, lmdb::ReadTransaction>(
        scratchName, name, utility::bytes::view(std::string_view{"key"}));
    }

    if (name.starts_with("lmdb-binding-byte-write-"))
    {
      return runRetainedBindingLifetime<lmdb::ByteKeyDatabase, lmdb::WriteTransaction>(
        scratchName, name, utility::bytes::view(std::string_view{"key"}));
    }

    if (name.starts_with("lmdb-writer-binding-integer-"))
    {
      return runWriterBindingLifetime<lmdb::IntegerKeyDatabase>(scratchName, name, std::uint32_t{1});
    }

    if (name.starts_with("lmdb-writer-binding-byte-"))
    {
      return runWriterBindingLifetime<lmdb::ByteKeyDatabase>(
        scratchName, name, utility::bytes::view(std::string_view{"key"}));
    }

    if (name.starts_with("lmdb-writer-base-transfer-"))
    {
      return runWriterBaseTransfer(scratchName, name);
    }

    if (name == "nested-apply" || name == "commit-during-apply" || name == "terminated-during-apply" ||
        name == "terminated-during-failed-apply" || name == "terminated-during-throw")
    {
      return runTransactionOperationContract(scratchName, name);
    }

    return 2;
  }
} // namespace ao::library::test
