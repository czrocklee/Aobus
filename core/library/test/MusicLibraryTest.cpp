// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/library/MusicLibrary.h>

#include "library/FileManifestValidation.h"
#include "library/LockFile.h"
#include "library/OpenValidationMetrics.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackStoreTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "lmdb/detail/ReadFaultInjection.h"
#include "lmdb/testing/LmdbTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/ProbeProcess.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/LibraryInitialization.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListLayout.h>
#include <ao/library/ListStore.h>
#include <ao/library/ListView.h>
#include <ao/library/ListWriter.h>
#include <ao/library/MetadataLayout.h>
#include <ao/library/ResourceLayout.h>
#include <ao/library/ResourceStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackWriter.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Environment.h>
#include <ao/lmdb/Transaction.h>
#include <ao/utility/ByteView.h>
#include <ao/utility/Sha256.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gsl-lite/gsl-lite.hpp>
#include <lmdb.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::library::test
{
  using namespace ao::lmdb;
  using namespace ao::lmdb::test;

  namespace
  {
    // The database reference names this figure, so it is asserted exactly.
    constexpr auto kManagedMapFloorBytes = std::uint64_t{2} * 1024 * 1024 * 1024;

    constexpr auto kInitializationOptions = InitializationOptions{
      .pinnedMapBytes = kTestMusicLibraryMapBytes,
      .flushCommits = false,
    };

    enum class RawKeyKind : std::uint8_t
    {
      Integer,
      Byte,
    };

    void createLibraryMetadataHeader(std::filesystem::path const& path, std::uint32_t libraryVersion)
    {
      auto env = lmdb::test::openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = lmdb::test::beginWriteTransaction(env);
      auto const metadataDatabase = lmdb::test::openIntegerKeyDatabase(transaction, "meta");
      auto const header = MetadataHeader{
        .magic = kMetadataMagic,
        .libraryVersion = libraryVersion,
        .flags = 0,
        .createdTime = std::chrono::sys_time{std::chrono::milliseconds{1}},
      };
      REQUIRE(metadataDatabase.writer(transaction).create(kMetadataHeaderRecordId, utility::bytes::view(header)));
      REQUIRE(transaction.commit());
    }

    void initializeLibrary(std::filesystem::path const& path)
    {
      auto const libraryRes = openTestMusicLibrary(path, path);
      REQUIRE(libraryRes);
    }

    // A planted Track or List row also raises the id space to cover it, as a
    // supported writer's commit would, so the row is admitted or rejected on its
    // own merits.
    void createRawIntegerRow(std::filesystem::path const& path,
                             std::string const& databaseName,
                             std::uint32_t const id,
                             std::span<std::byte const> const payload)
    {
      auto environment = openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = beginWriteTransaction(environment);
      auto const database = openIntegerKeyDatabase(transaction, databaseName);
      REQUIRE(database.writer(transaction).create(id, payload));

      if (databaseName == "tracks_hot")
      {
        coverRawIdSpace(transaction, id);
      }
      else if (databaseName == "lists")
      {
        coverRawIdSpace(transaction, 0, id);
      }

      REQUIRE(transaction.commit());
    }

    void coverRawIdSpace(std::filesystem::path const& path,
                         std::uint32_t const lastTrackId,
                         std::uint32_t const lastListId)
    {
      auto environment = openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = beginWriteTransaction(environment);
      library::test::coverRawIdSpace(transaction, lastTrackId, lastListId);
      REQUIRE(transaction.commit());
    }

    void createRawIntegerKeyRow(std::filesystem::path const& path,
                                std::string const& databaseName,
                                std::span<std::byte const> const key,
                                std::span<std::byte const> const payload)
    {
      auto* rawEnvironment = static_cast<MDB_env*>(nullptr);
      REQUIRE(::mdb_env_create(&rawEnvironment) == MDB_SUCCESS);
      auto const environmentPtr =
        std::unique_ptr<MDB_env, decltype(&::mdb_env_close)>{rawEnvironment, &::mdb_env_close};
      REQUIRE(::mdb_env_set_maxdbs(environmentPtr.get(), 8) == MDB_SUCCESS);
      REQUIRE(::mdb_env_open(environmentPtr.get(), path.string().c_str(), MDB_NOTLS, 0644) == MDB_SUCCESS);
      auto* rawTransaction = static_cast<MDB_txn*>(nullptr);
      REQUIRE(::mdb_txn_begin(environmentPtr.get(), nullptr, 0, &rawTransaction) == MDB_SUCCESS);
      auto transactionPtr = std::unique_ptr<MDB_txn, decltype(&::mdb_txn_abort)>{rawTransaction, &::mdb_txn_abort};
      MDB_dbi dbi = 0;
      REQUIRE(::mdb_dbi_open(transactionPtr.get(), databaseName.c_str(), MDB_INTEGERKEY, &dbi) == MDB_SUCCESS);
      auto mutableKey = std::vector<std::byte>{key.begin(), key.end()};
      auto mutablePayload = std::vector<std::byte>{payload.begin(), payload.end()};
      auto nativeKey = MDB_val{.mv_size = mutableKey.size(), .mv_data = mutableKey.data()};
      auto nativePayload = MDB_val{.mv_size = mutablePayload.size(), .mv_data = mutablePayload.data()};
      REQUIRE(::mdb_put(transactionPtr.get(), dbi, &nativeKey, &nativePayload, MDB_NOOVERWRITE) == MDB_SUCCESS);
      auto* commitTransaction = transactionPtr.release();
      REQUIRE(::mdb_txn_commit(commitTransaction) == MDB_SUCCESS);
    }

    void createRawBlobRow(std::filesystem::path const& path,
                          std::string const& databaseName,
                          std::span<std::byte const> const key,
                          std::span<std::byte const> const payload)
    {
      auto environment = openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = beginWriteTransaction(environment);
      auto const database = openByteKeyDatabase(transaction, databaseName);
      REQUIRE(database.writer(transaction).create(key, payload));
      REQUIRE(transaction.commit());
    }

    void updateRawIntegerRow(std::filesystem::path const& path,
                             std::string const& databaseName,
                             std::uint32_t const id,
                             std::span<std::byte const> const payload)
    {
      auto environment = openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = beginWriteTransaction(environment);
      auto const database = openIntegerKeyDatabase(transaction, databaseName);
      REQUIRE(database.writer(transaction).update(id, payload));
      REQUIRE(transaction.commit());
    }

    void createRawManifestRow(std::filesystem::path const& path, std::string_view const uri, TrackId const trackId)
    {
      auto const key = detail::PaddedFileManifestKey{uri};
      auto const payload = FileManifestBuilder::makeEmpty().trackId(trackId).serialize();
      createRawBlobRow(path, "file_manifest", key.bytes(), payload);
    }

    void dropNamedDatabase(std::filesystem::path const& path,
                           std::string const& databaseName,
                           std::optional<RawKeyKind> const optReplacementKind = std::nullopt)
    {
      auto* rawEnvironment = static_cast<MDB_env*>(nullptr);
      REQUIRE(::mdb_env_create(&rawEnvironment) == MDB_SUCCESS);
      auto const environmentPtr =
        std::unique_ptr<MDB_env, decltype(&::mdb_env_close)>{rawEnvironment, &::mdb_env_close};
      REQUIRE(::mdb_env_set_maxdbs(environmentPtr.get(), 8) == MDB_SUCCESS);
      REQUIRE(::mdb_env_open(environmentPtr.get(), path.string().c_str(), MDB_NOTLS, 0644) == MDB_SUCCESS);
      auto* rawTransaction = static_cast<MDB_txn*>(nullptr);
      REQUIRE(::mdb_txn_begin(environmentPtr.get(), nullptr, 0, &rawTransaction) == MDB_SUCCESS);
      auto transactionPtr = std::unique_ptr<MDB_txn, decltype(&::mdb_txn_abort)>{rawTransaction, &::mdb_txn_abort};
      MDB_dbi dbi = 0;
      REQUIRE(::mdb_dbi_open(transactionPtr.get(), databaseName.c_str(), 0, &dbi) == MDB_SUCCESS);
      REQUIRE(::mdb_drop(transactionPtr.get(), dbi, 1) == MDB_SUCCESS);

      if (optReplacementKind)
      {
        std::uint32_t flags = MDB_CREATE;

        if (*optReplacementKind == RawKeyKind::Integer)
        {
          flags |= MDB_INTEGERKEY;
        }

        REQUIRE(::mdb_dbi_open(transactionPtr.get(), databaseName.c_str(), flags, &dbi) == MDB_SUCCESS);
      }

      auto* commitTransaction = transactionPtr.release();
      REQUIRE(::mdb_txn_commit(commitTransaction) == MDB_SUCCESS);
    }

    // Writes a plain row at the main-catalog key that LMDB 1.0 gives the named database @p name.
    void addOrdinaryMainCatalogRow(std::filesystem::path const& path, std::string_view const name)
    {
      auto environment = openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = beginWriteTransaction(environment);
      auto mainDatabaseRes = ByteKeyDatabase::main(transaction);
      REQUIRE(mainDatabaseRes);
      auto const mainDatabase = std::move(*mainDatabaseRes);
      auto const key = std::string{name} + '\0';
      REQUIRE(mainDatabase.writer(transaction).create(utility::bytes::view(key), createStringData("ordinary")));
      REQUIRE(transaction.commit());
    }

    std::vector<std::byte> makeColdDataWithCover(std::string_view const uri, ResourceId const resourceId)
    {
      auto header = TrackColdHeader{};
      header.blockOffsets[trackColdBlockSlotIndex(TrackColdBlockSlot::CoverArt)] = sizeof(TrackColdHeader);
      header.uriOffset = sizeof(TrackColdHeader) + sizeof(CoverArtEntry);
      header.uriLength = static_cast<std::uint16_t>(uri.size());
      auto const logicalSize = static_cast<std::size_t>(header.uriOffset) + uri.size();
      auto payload = std::vector<std::byte>(alignToWord(logicalSize), std::byte{0});
      auto const cover = CoverArtEntry{.id = resourceId};
      std::memcpy(payload.data(), &header, sizeof(header));
      std::memcpy(payload.data() + sizeof(header), &cover, sizeof(cover));
      std::memcpy(payload.data() + header.uriOffset, uri.data(), uri.size());
      return payload;
    }

    void createRawTrackPair(std::filesystem::path const& path,
                            TrackId const trackId,
                            std::string_view const uri,
                            std::optional<ResourceId> const optCover = std::nullopt)
    {
      createRawIntegerRow(path, "tracks_hot", trackId.raw(), makeHotData());
      auto cold = optCover ? makeColdDataWithCover(uri, *optCover) : makeColdData({}, uri);
      createRawIntegerRow(path, "tracks_cold", trackId.raw(), cold);
    }

    /**
     * A persisted descriptor row whose digest derives @p homeKey. The gate checks placement and uniqueness, never
     * that a digest hashes real content, so a crafted digest suffices. @p discriminator keeps two rows in one cluster
     * distinct.
     */
    std::array<std::byte, kResourceDescriptorSize> resourceDescriptorRow(std::uint32_t const homeKey,
                                                                         std::uint8_t const discriminator)
    {
      auto digest = utility::Sha256Digest{};
      digest.bytes[0] = static_cast<std::byte>((homeKey >> 24U) & 0xFFU);
      digest.bytes[1] = static_cast<std::byte>((homeKey >> 16U) & 0xFFU);
      digest.bytes[2] = static_cast<std::byte>((homeKey >> 8U) & 0xFFU);
      digest.bytes[3] = static_cast<std::byte>(homeKey & 0xFFU);
      digest.bytes[utility::Sha256Digest::kByteCount - 1] = std::byte{discriminator};
      return std::bit_cast<std::array<std::byte, kResourceDescriptorSize>>(
        ResourceDescriptor{.digest = digest, .byteLength = 1024});
    }

    InitializationStatus requireInitializationStatus(std::filesystem::path const& database,
                                                     InitializationMode const mode)
    {
      return ao::test::requireValue(MusicLibrary::initialize(database, mode, kInitializationOptions));
    }

    void checkInitializationRejected(std::filesystem::path const& database, Error::Code const expectedCode)
    {
      for (auto const mode : {InitializationMode::Preview, InitializationMode::Apply})
      {
        CAPTURE(mode);
        auto const res = MusicLibrary::initialize(database, mode);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == expectedCode);
      }
    }

    void requireHardLink(std::filesystem::path const& file, std::filesystem::path const& link)
    {
      auto ec = std::error_code{};
      std::filesystem::create_hard_link(file, link, ec);
#ifdef _WIN32
      auto const unsupported = ec.category() == std::system_category() &&
                               (ec.value() == ERROR_INVALID_FUNCTION || ec.value() == ERROR_NOT_SUPPORTED);
#else
      auto const unsupported = ec == std::errc::operation_not_supported || ec == std::errc::function_not_supported ||
                               ec == std::errc::operation_not_permitted;
#endif
      if (unsupported)
      {
        SKIP("Hard links are unavailable: " << ec.message());
      }

      REQUIRE_FALSE(ec);
    }

    void requireCorruptLibrary(std::filesystem::path const& path)
    {
      auto const res = openTestMusicLibrary(path, path);
      auto const message = res ? std::string{} : res.error().message;
      INFO(message);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
    }
  } // namespace

  TEST_CASE("MusicLibrary - initializes metadata header")
  {
    auto const temp = ao::test::TempDir{};

    auto const firstHeader = [&]
    {
      auto firstRes = openTestMusicLibrary(temp.path(), temp.path());
      REQUIRE(firstRes);
      auto const header = MetadataHeader{firstRes->metadataHeader()};
      CHECK(header.magic == kMetadataMagic);
      CHECK(header.libraryVersion == kLibraryVersion);
      return header;
    }();

    auto reopenedRes = openTestMusicLibrary(temp.path(), temp.path());
    auto const reopenMessage = reopenedRes ? std::string{} : reopenedRes.error().message;
    INFO(reopenMessage);
    REQUIRE(reopenedRes);
    auto const& reopened = *reopenedRes;
    CHECK(reopened.metadataHeader().libraryId == firstHeader.libraryId);
    CHECK(reopened.metadataHeader().createdTime == firstHeader.createdTime);
  }

  TEST_CASE("MusicLibrary - requiring a schema refuses absent or unusable data without creating storage")
  {
    auto const temp = ao::test::TempDir{};
    auto const managedPath = temp.path() / ".aobus";
    auto const databasePath = managedPath / "library";
    auto const dataFile = databasePath / "data.mdb";
    auto const checkRejectedOpen = [&](Error::Code expectedCode)
    {
      auto catalog = InitialLibraryCatalog::Nonempty;
      auto const options = MusicLibrary::Options{.schemaPolicy = LibrarySchemaPolicy::RequireExisting};
      auto const res = MusicLibrary::open(temp.path(), databasePath, options, &catalog);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == expectedCode);
      CHECK(catalog == InitialLibraryCatalog::Unchecked);
      CHECK_FALSE(res.error().message.contains("scan this root"));

      auto const previewRes = MusicLibrary::initialize(databasePath, InitializationMode::Preview);

      if (expectedCode == Error::Code::NotFound)
      {
        CHECK(ao::test::requireValue(previewRes) == InitializationStatus::WouldInitialize);
      }
      else
      {
        REQUIRE_FALSE(previewRes);
        CHECK(previewRes.error().code == expectedCode);
      }

      CHECK_FALSE(std::filesystem::exists(databasePath / ".aobus-open.lock"));
      CHECK_FALSE(std::filesystem::exists(databasePath / ".aobus-writer.lock"));
      CHECK_FALSE(std::filesystem::exists(databasePath / "lock.mdb"));
    };

    SECTION("missing database directory")
    {
      checkRejectedOpen(Error::Code::NotFound);
      CHECK_FALSE(std::filesystem::exists(managedPath));
    }

    SECTION("existing empty database directory")
    {
      REQUIRE(std::filesystem::create_directories(databasePath));
      checkRejectedOpen(Error::Code::NotFound);
      REQUIRE(std::filesystem::is_directory(databasePath));
      CHECK(std::filesystem::is_empty(databasePath));
    }

    SECTION("zero-length data file")
    {
      REQUIRE(std::filesystem::create_directories(databasePath));
      {
        auto const file = std::ofstream{dataFile};
        REQUIRE(file);
      }

      checkRejectedOpen(Error::Code::NotFound);
      REQUIRE(std::filesystem::is_regular_file(dataFile));
      CHECK(std::filesystem::file_size(dataFile) == 0);
    }

#ifndef _WIN32
    SECTION("unreadable data file")
    {
      REQUIRE(std::filesystem::create_directories(databasePath));

      SECTION("zero-length")
      {
        REQUIRE(std::ofstream{dataFile});
      }

      SECTION("nonempty")
      {
        REQUIRE(std::ofstream{dataFile}.put('x'));
      }

      auto const restore = ao::test::denyFileAccess(dataFile);
      checkRejectedOpen(Error::Code::IoError);
    }
#endif

    SECTION("directory in place of the data file")
    {
      REQUIRE(std::filesystem::create_directories(dataFile));
      checkRejectedOpen(Error::Code::IoError);
      REQUIRE(std::filesystem::is_directory(dataFile));
      CHECK(std::filesystem::is_empty(dataFile));
    }
  }

  TEST_CASE("MusicLibrary - rejects invalid database paths before creating locks")
  {
    auto const temp = ao::test::TempDir{};
    auto const checkRejected = [&](std::filesystem::path const& database)
    {
      for (auto const policy : {LibrarySchemaPolicy::RequireExisting, LibrarySchemaPolicy::InitializeIfEmpty})
      {
        CAPTURE(policy);
        auto catalog = InitialLibraryCatalog::Nonempty;
        auto const res = MusicLibrary::open(temp.path(), database, {.schemaPolicy = policy}, &catalog);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::InvalidInput);
        CHECK(catalog == InitialLibraryCatalog::Unchecked);
      }

      checkInitializationRejected(database, Error::Code::InvalidInput);
    };

    SECTION("empty path with an empty data file in the working directory")
    {
      auto const data = temp.path() / "data.mdb";
      REQUIRE(std::ofstream{data});
      auto const previous = std::filesystem::current_path();
      auto restoreError = std::error_code{};
      {
        auto const restoreDirectory = gsl_lite::finally([&] { std::filesystem::current_path(previous, restoreError); });
        std::filesystem::current_path(temp.path());
        checkRejected({});
      }
      REQUIRE_FALSE(restoreError);
      CHECK(std::filesystem::file_size(data) == 0);
      CHECK_FALSE(std::filesystem::exists(temp.path() / ".aobus-open.lock"));
      CHECK_FALSE(std::filesystem::exists(temp.path() / ".aobus-writer.lock"));
      CHECK_FALSE(std::filesystem::exists(temp.path() / "lock.mdb"));
    }

    SECTION("an embedded NUL must not turn the writer lock path into a directory")
    {
      auto const database = temp.path() / "library";
      initializeLibrary(database);
      auto const lock = database / ".aobus-writer.lock";
      REQUIRE_FALSE(std::filesystem::exists(lock));
      auto invalid = lock;
      invalid += std::filesystem::path::value_type{};
      invalid += "ignored";
      checkRejected(invalid);
      CHECK_FALSE(std::filesystem::exists(lock));
      REQUIRE(MusicLibrary::open(temp.path(), database, {.schemaPolicy = LibrarySchemaPolicy::RequireExisting}));
    }

#ifdef _WIN32
    SECTION("a lone UTF-16 surrogate is rejected before creating the parent directory")
    {
      auto const parent = temp.path() / "missing";
      checkRejected(parent / std::wstring(1, static_cast<wchar_t>(0xD800)));
      CHECK_FALSE(std::filesystem::exists(parent));
    }
#else
    SECTION("a missing directory cannot be traversed by dot-dot")
    {
      auto const existing = temp.path() / "existing";
      auto const missing = temp.path() / "missing";
      REQUIRE(std::filesystem::create_directory(existing));
      checkRejected(missing / ".." / "existing");
      CHECK_FALSE(std::filesystem::exists(missing));
      CHECK(std::filesystem::is_empty(existing));
    }
#endif
  }

#if defined(_WIN32) || defined(__linux__)
  TEST_CASE("MusicLibrary - accepts valid native database names without replacing characters")
  {
    auto const temp = ao::test::TempDir{};
#ifdef _WIN32
    auto const database = temp.path() / L"music-\U0001F3B5-\uFFFD";
#else
    auto const database = temp.path() / "music-\xFF";
#endif
    CHECK(requireInitializationStatus(database, InitializationMode::Preview) == InitializationStatus::WouldInitialize);
    REQUIRE(requireInitializationStatus(database, InitializationMode::Apply) == InitializationStatus::Initialized);
    REQUIRE(std::filesystem::is_regular_file(database / "data.mdb"));

    for (auto const policy : {LibrarySchemaPolicy::RequireExisting, LibrarySchemaPolicy::InitializeIfEmpty})
    {
      CAPTURE(policy);
      REQUIRE(MusicLibrary::open(
        temp.path(), database, {.pinnedMapBytes = kTestMusicLibraryMapBytes, .schemaPolicy = policy}));
    }
  }
#endif

  TEST_CASE("MusicLibrary - accepts a resolvable database path containing dot-dot")
  {
    auto const temp = ao::test::TempDir{};
    auto const parent = temp.path() / "parent";
    REQUIRE(std::filesystem::create_directory(parent));
    auto const database = parent / ".." / "existing";
    initializeLibrary(temp.path() / "existing");
    REQUIRE(MusicLibrary::open(temp.path(), database, {.schemaPolicy = LibrarySchemaPolicy::RequireExisting}));
    CHECK(requireInitializationStatus(database, InitializationMode::Apply) == InitializationStatus::AlreadyInitialized);
  }

  TEST_CASE("MusicLibrary - an invalid database ancestor is not a missing library")
  {
    auto const temp = ao::test::TempDir{};
    auto const ancestor = temp.path() / "ancestor";
    auto const database = ancestor / ".aobus" / "library";
    auto const checkRejected = [&]
    {
      auto const res =
        MusicLibrary::open(temp.path(), database, {.schemaPolicy = LibrarySchemaPolicy::RequireExisting});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::IoError);
      checkInitializationRejected(database, Error::Code::IoError);
    };

    SECTION("dangling directory link")
    {
      auto const target = temp.path() / "absent";
      auto const link = ao::test::SymlinkFixture{target, ancestor, ao::test::SymlinkType::Directory};
      checkRejected();
      CHECK_FALSE(std::filesystem::exists(target));
    }

    SECTION("regular file")
    {
      REQUIRE(std::ofstream{ancestor});
      checkRejected();
      CHECK(std::filesystem::is_regular_file(ancestor));
    }
  }

  TEST_CASE("MusicLibrary - opening a dangling data link never creates the missing target")
  {
    auto const temp = ao::test::TempDir{};
    auto const database = temp.path() / "library";
    auto const data = database / "data.mdb";
    REQUIRE(std::filesystem::create_directory(database));

    for (auto const& target : {temp.path() / "absent.mdb", database / ".aobus-open.lock"})
    {
      CAPTURE(target);
      REQUIRE_FALSE(std::filesystem::exists(target));
      auto const link = ao::test::SymlinkFixture{target, data, ao::test::SymlinkType::File};

      for (auto const policy : {LibrarySchemaPolicy::RequireExisting, LibrarySchemaPolicy::InitializeIfEmpty})
      {
        CAPTURE(policy);
        auto const res = MusicLibrary::open(temp.path(), database, {.schemaPolicy = policy});
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::IoError);
        CHECK_FALSE(std::filesystem::exists(target));
        CHECK(std::filesystem::is_symlink(data));
        CHECK_FALSE(std::filesystem::exists(database / "lock.mdb"));
      }
    }
  }

  TEST_CASE("MusicLibrary - the open lock cannot supply the data file")
  {
    auto const temp = ao::test::TempDir{};
    auto const database = temp.path() / "library";
    auto const data = database / "data.mdb";
    auto const lock = database / ".aobus-open.lock";
    REQUIRE(std::filesystem::create_directory(database));
    REQUIRE(std::ofstream{lock});
    auto const link = ao::test::SymlinkFixture{lock, data, ao::test::SymlinkType::File};

    for (auto const policy : {LibrarySchemaPolicy::RequireExisting, LibrarySchemaPolicy::InitializeIfEmpty})
    {
      CAPTURE(policy);
      auto const res = MusicLibrary::open(temp.path(), database, {.schemaPolicy = policy});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::IoError);
      CHECK(std::filesystem::file_size(lock) == 0);
    }

    CHECK_FALSE(std::filesystem::exists(database / "lock.mdb"));
  }

  TEST_CASE("MusicLibrary - creating a lock must not create the data file through a dangling link")
  {
    auto const temp = ao::test::TempDir{};
    auto const data = temp.path() / "data.mdb";

    for (auto const* name : {".aobus-open.lock", ".aobus-writer.lock", "lock.mdb"})
    {
      CAPTURE(name);
      auto const link = ao::test::SymlinkFixture{data, temp.path() / name, ao::test::SymlinkType::File};

      checkInitializationRejected(temp.path(), Error::Code::IoError);
      REQUIRE_FALSE(std::filesystem::exists(data));
    }
  }

  TEST_CASE("MusicLibrary - opening storage cannot rewrite another file through the LMDB lock")
  {
    auto const temp = ao::test::TempDir{};
    auto const database = temp.path() / "library";
    auto const lock = database / "lock.mdb";
    auto const recording = temp.path() / "song.flac";
    REQUIRE(std::filesystem::create_directory(database));
    REQUIRE(std::ofstream{recording} << "original");

    auto const existing = GENERATE(false, true);
    auto const hardLink = GENERATE(true, false);
    CAPTURE(existing, hardLink);

    if (existing)
    {
      initializeLibrary(database);
      REQUIRE(std::filesystem::remove(lock));
    }

    using OptionalSymlink = std::optional<ao::test::SymlinkFixture>;
    auto const optLink =
      hardLink ? OptionalSymlink{} : OptionalSymlink{std::in_place, recording, lock, ao::test::SymlinkType::File};

    if (hardLink)
    {
      requireHardLink(recording, lock);
    }

    auto const checkRejected = [&](auto const& res)
    {
      CHECK(std::filesystem::equivalent(lock, recording));
      CHECK(ao::test::readFile(recording) == "original");
      CHECK(std::filesystem::exists(database / "data.mdb") == existing);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::IoError);
    };

    SECTION("initialize")
    {
      auto const mode = GENERATE(InitializationMode::Apply, InitializationMode::Preview);
      CAPTURE(mode);
      checkRejected(MusicLibrary::initialize(database, mode));
    }

    SECTION("open")
    {
      auto const policy = GENERATE(LibrarySchemaPolicy::RequireExisting, LibrarySchemaPolicy::InitializeIfEmpty);
      CAPTURE(policy);
      checkRejected(MusicLibrary::open(temp.path(), database, {.schemaPolicy = policy}));
    }
  }

  TEST_CASE("MusicLibrary - storage files cannot point to the LMDB lock file")
  {
    for (auto const* name : {"data.mdb", ".aobus-open.lock", ".aobus-writer.lock"})
    {
      CAPTURE(name);
      auto const temp = ao::test::TempDir{};
      auto const& database = temp.path();
      auto const lock = database / "lock.mdb";
      REQUIRE(std::ofstream{lock} << "occupied");
      auto const link = ao::test::SymlinkFixture{lock, database / name, ao::test::SymlinkType::File};

      checkInitializationRejected(database, Error::Code::IoError);
      CHECK(ao::test::readFile(lock) == "occupied");
    }
  }

  TEST_CASE("MusicLibrary - initialization rejects hard links between lock files")
  {
    for (auto const& [first, second] : {
           std::pair{".aobus-open.lock", ".aobus-writer.lock"},
           std::pair{".aobus-open.lock", "lock.mdb"},
           std::pair{".aobus-writer.lock", "lock.mdb"},
         })
    {
      CAPTURE(first, second);
      auto const temp = ao::test::TempDir{};
      auto const& database = temp.path();
      REQUIRE(std::ofstream{database / first});
      requireHardLink(database / first, database / second);

      checkInitializationRejected(database, Error::Code::IoError);
      CHECK(std::filesystem::file_size(database / first) == 0);
      CHECK(std::filesystem::file_size(database / second) == 0);
      CHECK_FALSE(std::filesystem::exists(database / "data.mdb"));
    }
  }

  TEST_CASE("MusicLibrary - a writer blocks initialization but not schema inspection", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const& database = temp.path();
    auto const data = database / "data.mdb";
    bool initialized = false;

    SECTION("missing data")
    {
      CHECK_FALSE(std::filesystem::exists(data));
    }

    SECTION("zero-length data")
    {
      REQUIRE(std::ofstream{data});
    }

    SECTION("empty catalog")
    {
      auto const environment =
        openEnvironment(database, {.flags = kEnvNoTls, .pinnedMapBytes = kTestMusicLibraryMapBytes});
      REQUIRE(std::filesystem::file_size(data) > 0);
    }

    SECTION("valid library")
    {
      initializeLibrary(database);
      initialized = true;
    }

    auto const writerRes =
      detail::LockFile::acquire(database / ".aobus-writer.lock", detail::LockFile::Mode::Exclusive);
    REQUIRE(writerRes);
    auto const hasData = std::filesystem::exists(data);
    auto const bytes = hasData ? std::filesystem::file_size(data) : 0;

    {
      auto const existing = MusicLibrary::Options{.schemaPolicy = LibrarySchemaPolicy::RequireExisting};
      auto const res = MusicLibrary::open(database, database, existing);
      REQUIRE(res.has_value() == initialized);

      if (!initialized)
      {
        CHECK(res.error().code == Error::Code::NotFound);
      }
    }

    for (auto const mode : {InitializationMode::Preview, InitializationMode::Apply})
    {
      CAPTURE(mode);
      auto const res = MusicLibrary::initialize(database, mode, kInitializationOptions);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::Conflict);
      REQUIRE(std::filesystem::exists(data) == hasData);

      if (hasData)
      {
        CHECK(std::filesystem::file_size(data) == bytes);
      }
    }
  }

  TEST_CASE("MusicLibrary - previews can share a writer check but apply requires exclusive access", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const& database = temp.path();
    auto expected = InitializationStatus::WouldInitialize;

    SECTION("missing data")
    {
      REQUIRE_FALSE(std::filesystem::exists(database / "data.mdb"));
    }

    SECTION("existing library")
    {
      initializeLibrary(database);
      expected = InitializationStatus::AlreadyInitialized;
    }

    auto const sharedRes = detail::LockFile::acquire(database / ".aobus-writer.lock", detail::LockFile::Mode::Shared);
    REQUIRE(sharedRes);
    CHECK(requireInitializationStatus(database, InitializationMode::Preview) == expected);
    auto const applyRes = MusicLibrary::initialize(database, InitializationMode::Apply, kInitializationOptions);
    REQUIRE_FALSE(applyRes);
    CHECK(applyRes.error().code == Error::Code::Conflict);
    CHECK(std::filesystem::exists(database / "data.mdb") == (expected == InitializationStatus::AlreadyInitialized));
  }

  TEST_CASE("MusicLibrary - requiring a schema leaves a valid empty LMDB environment uninitialized")
  {
    auto const temp = ao::test::TempDir{};
    auto const& databasePath = temp.path();
    auto const dataFile = databasePath / "data.mdb";
    auto const countCatalogEntries = [&databasePath]
    {
      auto environment = openEnvironment(
        databasePath, {.flags = kEnvNoTls, .maxDatabases = 8, .pinnedMapBytes = kTestMusicLibraryMapBytes});
      auto write = beginWriteTransaction(environment);
      auto const mainRes = ByteKeyDatabase::main(write);
      REQUIRE(mainRes);
      REQUIRE(write.commit());

      auto const read = beginReadTransaction(environment);
      return mainRes->reader(read).entryCount();
    };
    auto const options = MusicLibrary::Options{
      .pinnedMapBytes = kTestMusicLibraryMapBytes,
      .flushCommits = false,
      .schemaPolicy = LibrarySchemaPolicy::RequireExisting,
    };
    auto initialCatalog = InitialLibraryCatalog::Unchecked;
    auto const openRequiringSchema = [&]
    { return MusicLibrary::open(databasePath, databasePath, options, &initialCatalog); };

    REQUIRE(countCatalogEntries() == 0);
    REQUIRE(std::filesystem::file_size(dataFile) > 0);

    auto const rejectedRes = openRequiringSchema();
    REQUIRE_FALSE(rejectedRes);
    CHECK(rejectedRes.error().code == Error::Code::NotFound);
    CHECK_FALSE(rejectedRes.error().message.contains("scan"));
    CHECK(initialCatalog == InitialLibraryCatalog::Empty);
    CHECK(requireInitializationStatus(databasePath, InitializationMode::Preview) ==
          InitializationStatus::WouldInitialize);
    REQUIRE(std::filesystem::file_size(dataFile) > 0);
    CHECK(countCatalogEntries() == 0);

    SECTION("initialize on open")
    {
      REQUIRE(openTestMusicLibrary(databasePath, databasePath));
    }

    SECTION("apply initialization")
    {
      REQUIRE(requireInitializationStatus(databasePath, InitializationMode::Apply) ==
              InitializationStatus::Initialized);
    }

    auto const initializedRes = openRequiringSchema();
    REQUIRE(initializedRes);
    CHECK(initializedRes->metadataHeader().magic == kMetadataMagic);
    CHECK(initialCatalog == InitialLibraryCatalog::Nonempty);
  }

  TEST_CASE("MusicLibrary - export destinations reserve storage names only in the database directory")
  {
    auto const temp = ao::test::TempDir{};
    auto const database = temp.path() / "custom";
    auto const library = makeTestMusicLibrary(temp.path(), database);
    auto const checkProtected = [&](std::filesystem::path const& directory)
    {
      for (auto const* name : {"data.mdb", "lock.mdb", ".aobus-open.lock", ".aobus-writer.lock", ".Aobus-Writer.LOCK"})
      {
        CAPTURE(directory, name);
        auto const res = library.validateExportDestination(directory / name);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::InvalidInput);
      }
    };

    SECTION("direct names including an unclaimed writer lock")
    {
      REQUIRE_FALSE(std::filesystem::exists(database / ".aobus-writer.lock"));
      checkProtected(database);
      CHECK_FALSE(std::filesystem::exists(database / ".aobus-writer.lock"));
      CHECK(library.validateExportDestination(database / "backup.yaml"));
      CHECK(library.validateExportDestination(temp.path() / "data.mdb"));
      CHECK(library.validateExportDestination(temp.path() / ".Aobus-Writer.LOCK"));
    }

    SECTION("a directory alias")
    {
      auto const alias = temp.path() / "alias";
#ifdef _WIN32
      auto const link = ao::test::JunctionFixture{database, alias};
      checkProtected(alias);
#else
      REQUIRE(std::filesystem::create_directory(database / "child"));
      auto const link = ao::test::SymlinkFixture{database / "child", alias, ao::test::SymlinkType::Directory};
      checkProtected(alias / "..");
#endif
    }

    SECTION("the data file follows the database directory's lookup rules")
    {
      auto const target = database / "DATA.MDB";
      auto const aliasesData = std::filesystem::exists(target);

      if (auto const res = library.validateExportDestination(target); aliasesData)
      {
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::InvalidInput);
      }
      else
      {
        CHECK(res);
      }
    }
  }

  TEST_CASE("MusicLibrary - export destinations exclude directory links used to open the database")
  {
    auto const temp = ao::test::TempDir{};
    auto const storage = temp.path() / "storage";
    auto const via = temp.path() / "via";
    auto const database = temp.path() / "database";
    REQUIRE(std::filesystem::create_directories(storage / "library"));
#ifdef _WIN32
    auto const parentLink = ao::test::JunctionFixture{storage, via};
    auto const databaseLink = ao::test::JunctionFixture{via / "library", database};
#else
    REQUIRE(std::filesystem::create_directory(storage / "child"));
    auto const parentLink = ao::test::SymlinkFixture{storage / "child", via, ao::test::SymlinkType::Directory};
    auto const databaseLink = ao::test::SymlinkFixture{"via/../library", database, ao::test::SymlinkType::Directory};
#endif
    auto const library = makeTestMusicLibrary(temp.path(), database);
    REQUIRE(std::filesystem::equivalent(database, storage / "library"));

    for (auto const& target : {database, via})
    {
      CAPTURE(target);
      auto const res = library.validateExportDestination(target);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }
  }

  TEST_CASE("MusicLibrary - export destinations exclude independent hard links to the writer lock")
  {
    auto const temp = ao::test::TempDir{};
    auto const lock = temp.path() / ".aobus-writer.lock";
    auto const backup = temp.path() / "backup.yaml";
    REQUIRE(std::ofstream{lock});
    requireHardLink(lock, backup);
    auto const library = makeTestMusicLibrary(temp.path(), temp.path());
    auto const res = library.validateExportDestination(backup);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(std::filesystem::equivalent(backup, lock));
    CHECK(std::filesystem::file_size(lock) == 0);
  }

  TEST_CASE("MusicLibrary - export destinations exclude a linked lock and aliases of its backing file")
  {
    auto const temp = ao::test::TempDir{};
    auto const lock = temp.path() / ".aobus-open.lock";
    auto const backing = temp.path() / "locks" / "backing";
    auto const via = temp.path() / "via";
    auto const backup = temp.path() / "backup.yaml";
    REQUIRE(std::filesystem::create_directory(backing.parent_path()));
    REQUIRE(std::ofstream{backing});
    auto const parentLink = ao::test::SymlinkFixture{backing.parent_path(), via, ao::test::SymlinkType::Directory};
    auto const storageLink = ao::test::SymlinkFixture{via / "backing", lock, ao::test::SymlinkType::File};
    auto const outputLink = ao::test::SymlinkFixture{backing, backup, ao::test::SymlinkType::File};
    auto const library = makeTestMusicLibrary(temp.path(), temp.path());

    for (auto const& target : {lock, backing, via, backup})
    {
      CAPTURE(target);
      auto const res = library.validateExportDestination(target);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    CHECK(std::filesystem::is_symlink(backup));
    CHECK(std::filesystem::equivalent(backup, lock));
    CHECK(std::filesystem::file_size(backing) == 0);
  }

#ifndef _WIN32
  TEST_CASE("MusicLibrary - export comparison errors identify both the destination and inaccessible storage")
  {
    auto const temp = ao::test::TempDir{};
    auto const database = temp.path() / "inaccessible-storage";
    auto const library = makeTestMusicLibrary(temp.path(), database);
    auto const backup = temp.path() / "backup.yaml";
    REQUIRE(std::ofstream{backup} << "old");
    auto const guard = ao::test::ScopedDirectoryAccessGuard{database, ao::test::DeniedDirectoryAccess::Read};

    if (!guard.isEffective())
    {
      SKIP("The process can bypass the directory access restriction");
    }

    auto const res = library.validateExportDestination(backup);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
    CHECK(res.error().message.contains("backup.yaml"));
    CHECK(res.error().message.contains("inaccessible-storage"));
  }
#endif

  TEST_CASE("MusicLibrary - storageCapacity reports the map it was opened with")
  {
    auto const temp = ao::test::TempDir{};
    auto libraryRes = openTestMusicLibrary(temp.path(), temp.path());
    REQUIRE(libraryRes);

    auto const capacity = libraryRes->storageCapacity();
    CHECK(capacity.mapBytes == kTestMusicLibraryMapBytes);
    // A freshly admitted library holds its metadata, so it is past zero pages and
    // nowhere near the map it may grow into.
    CHECK(capacity.highWaterBytes > 0);
    CHECK(capacity.highWaterBytes < capacity.mapBytes);
    CHECK(capacity.diskBytes > 0);
  }

  TEST_CASE("MusicLibrary - managed capacity opens a fresh library at the 2 GiB floor")
  {
    auto const temp = ao::test::TempDir{};

    // No pinned map size, so the library's own floor decides. LMDB would
    // otherwise hand a new database 1 MiB, which one scan passes.
    auto libraryRes = MusicLibrary::open(temp.path(), temp.path() / "managed-db");
    REQUIRE(libraryRes);
    CHECK(libraryRes->storageCapacity().mapBytes == kManagedMapFloorBytes);
  }

  TEST_CASE("MusicLibrary - managed capacity raises a smaller recorded map to the floor")
  {
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "smaller-db";

    {
      // Creating the library commits its header, which records the pinned map.
      auto libraryRes = openTestMusicLibrary(temp.path(), databasePath);
      REQUIRE(libraryRes);
      REQUIRE(libraryRes->storageCapacity().mapBytes == kTestMusicLibraryMapBytes);
    }

    // As an earlier build's smaller map would be, such as the 1 GiB it gave a
    // library on a Windows volume without sparse files.
    auto libraryRes = MusicLibrary::open(temp.path(), databasePath, MusicLibrary::Options{.flushCommits = false});
    REQUIRE(libraryRes);
    CHECK(libraryRes->storageCapacity().mapBytes == kManagedMapFloorBytes);
  }

  TEST_CASE("MusicLibrary - a pinned map size stays pinned across reopening")
  {
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "pinned-db";

    {
      auto libraryRes = openTestMusicLibrary(temp.path(), databasePath);
      REQUIRE(libraryRes);
      REQUIRE(libraryRes->storageCapacity().mapBytes == kTestMusicLibraryMapBytes);
    }

    // Reopening pinned must not inherit-and-grow, or a test could never hold a
    // library at a capacity it means to reach.
    auto libraryRes = openTestMusicLibrary(temp.path(), databasePath);
    REQUIRE(libraryRes);
    CHECK(libraryRes->storageCapacity().mapBytes == kTestMusicLibraryMapBytes);
  }

  TEST_CASE("MusicLibrary - opens each named database once per library admission")
  {
    auto const temp = ao::test::TempDir{};

    {
      auto const library = makeTestMusicLibrary(temp.path(), temp.path());
      CHECK(detail::openValidationMetrics().namedDatabaseOpens == 7);
    }

    auto const reopened = makeTestMusicLibrary(temp.path(), temp.path());
    CHECK(detail::openValidationMetrics().namedDatabaseOpens == 7);
  }

  TEST_CASE("MusicLibrary - admits only the exact current main catalog")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("missing named database")
    {
      dropNamedDatabase(temp.path(), "resources");
      requireCorruptLibrary(temp.path());
    }

    SECTION("unknown named database")
    {
      {
        auto environment = openEnvironment(temp.path(), {.flags = MDB_NOTLS, .maxDatabases = 8});
        auto transaction = beginWriteTransaction(environment);
        std::ignore = openIntegerKeyDatabase(transaction, "future_extension");
        REQUIRE(transaction.commit());
      }

      requireCorruptLibrary(temp.path());
    }

    SECTION("ordinary main-database row")
    {
      addOrdinaryMainCatalogRow(temp.path(), "ordinary");
      requireCorruptLibrary(temp.path());
    }

    SECTION("wrong named-database key flags")
    {
      dropNamedDatabase(temp.path(), "resources", RawKeyKind::Byte);
      requireCorruptLibrary(temp.path());
    }

    SECTION("wrong metadata key flags retain exact diagnostics without reopening")
    {
      auto const header = [&]
      {
        auto const library = makeTestMusicLibrary(temp.path(), temp.path());
        return library.metadataHeader();
      }();
      dropNamedDatabase(temp.path(), "meta", RawKeyKind::Byte);
      createRawBlobRow(
        temp.path(), "meta", utility::bytes::view(kMetadataHeaderRecordId), utility::bytes::view(header));

      auto const res = openTestMusicLibrary(temp.path(), temp.path());

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
      CHECK(res.error().message == "Named database 'meta' has flags 0x0 (expected 0x8)");
      CHECK(detail::openValidationMetrics().namedDatabaseOpens == 1);
    }
  }

  TEST_CASE("MusicLibrary - does not mistake an ordinary meta row for the metadata database")
  {
    auto const temp = ao::test::TempDir{};
    addOrdinaryMainCatalogRow(temp.path(), "meta");
    requireCorruptLibrary(temp.path());
  }

  TEST_CASE("MusicLibrary - rejects persisted data without metadata")
  {
    auto const temp = ao::test::TempDir{};
    createRawIntegerRow(temp.path(), "dictionary", 1, createStringData("orphaned"));

    requireCorruptLibrary(temp.path());
  }

  TEST_CASE("MusicLibrary - rejects non-NFC dictionary rows")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());
    createRawIntegerRow(temp.path(), "dictionary", 1, createStringData("Dvor\u030Ca\u0301k"));

    requireCorruptLibrary(temp.path());
  }

  TEST_CASE("MusicLibrary - rejects a database whose pages cannot hold the longest manifest key")
  {
    auto const temp = ao::test::TempDir{};

    {
      auto* rawEnvironment = static_cast<MDB_env*>(nullptr);
      REQUIRE(::mdb_env_create(&rawEnvironment) == MDB_SUCCESS);
      auto const environmentPtr =
        std::unique_ptr<MDB_env, decltype(&::mdb_env_close)>{rawEnvironment, &::mdb_env_close};
      // An existing database keeps the page size it was created with.
      REQUIRE(::mdb_env_set_pagesize(environmentPtr.get(), 1'024) == MDB_SUCCESS);
      REQUIRE(::mdb_env_open(environmentPtr.get(), temp.path().string().c_str(), MDB_NOTLS, 0644) == MDB_SUCCESS);
      REQUIRE(::mdb_env_get_maxkeysize(environmentPtr.get()) < 1'976);
    }

    auto const res = openTestMusicLibrary(temp.path(), temp.path());
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotSupported);
    CHECK(res.error().message.contains("may take 1976 bytes"));
  }

  TEST_CASE("MusicLibrary - refuses a library version other than the current one")
  {
    auto const temp = ao::test::TempDir{};

    SECTION("future version is refused without touching the header")
    {
      createLibraryMetadataHeader(temp.path(), kLibraryVersion + 1);
      auto const readHeaderBytes = [&]
      {
        auto optBytes = lmdb::test::readExistingIntegerKeyRecord(temp.path(), "meta", kMetadataHeaderRecordId);
        REQUIRE(optBytes);
        return std::move(*optBytes);
      };
      auto const before = readHeaderBytes();

      auto const res = openTestMusicLibrary(temp.path(), temp.path());
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotSupported);
      CHECK(detail::openValidationMetrics().namedDatabaseOpens == 1);
      CHECK(res.error().message.contains("version 2 (current 1)"));
      CHECK(res.error().message.contains("a newer version of Aobus created or upgraded this library"));
      CHECK(res.error().message.contains("Open it with that version or a later one"));
      CHECK(res.error().message.contains("this build has not changed it"));
      CHECK(res.error().message.contains("Rebuilding it from media files loses the tags, lists, and custom fields"));
      CHECK(readHeaderBytes() == before);
    }

    SECTION("future version takes precedence over current metadata key flags")
    {
      auto const header = MetadataHeader{.magic = kMetadataMagic, .libraryVersion = kLibraryVersion + 1};
      createRawBlobRow(
        temp.path(), "meta", utility::bytes::view(kMetadataHeaderRecordId), utility::bytes::view(header));

      auto const res = openTestMusicLibrary(temp.path(), temp.path());

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotSupported);
      CHECK(detail::openValidationMetrics().namedDatabaseOpens == 1);
    }

    SECTION("version zero is a corrupt header rather than an older library")
    {
      createLibraryMetadataHeader(temp.path(), 0);

      auto const res = openTestMusicLibrary(temp.path(), temp.path());
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
      CHECK(res.error().message.contains("records version 0, which no Aobus build writes"));
    }
  }

  TEST_CASE("MusicLibrary - future schema is rejected before current exact-shape checks")
  {
    auto const temp = ao::test::TempDir{};
    auto header = [&]
    {
      auto const library = makeTestMusicLibrary(temp.path(), temp.path());
      return library.metadataHeader();
    }();
    header.libraryVersion = kLibraryVersion + 1U;
    auto enlargedHeader = std::vector<std::byte>(sizeof(header) + 24U, std::byte{0x5a});
    std::memcpy(enlargedHeader.data(), &header, sizeof(header));
    updateRawIntegerRow(temp.path(), "meta", kMetadataHeaderRecordId, enlargedHeader);

    {
      auto environment = openEnvironment(temp.path(), {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = beginWriteTransaction(environment);
      std::ignore = openByteKeyDatabase(transaction, "future_extension");
      REQUIRE(transaction.commit());
    }

    auto const res = openTestMusicLibrary(temp.path(), temp.path());
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotSupported);
  }

  TEST_CASE("MusicLibrary - validates the staged metadata header admission rules")
  {
    auto const temp = ao::test::TempDir{};
    auto header = [&]
    {
      auto const library = makeTestMusicLibrary(temp.path(), temp.path());
      return library.metadataHeader();
    }();

    SECTION("shorter than stable prefix")
    {
      updateRawIntegerRow(temp.path(), "meta", kMetadataHeaderRecordId, utility::bytes::view(header).first(7));
      requireCorruptOpen(temp.path(), "Library metadata header is shorter than the stable 8-byte prefix");
    }

    SECTION("wrong magic")
    {
      header.magic ^= 1U;
      updateRawIntegerRow(temp.path(), "meta", kMetadataHeaderRecordId, utility::bytes::view(header));
      requireCorruptLibrary(temp.path());
    }

    SECTION("short current-version header with a valid prefix")
    {
      auto const bytes = utility::bytes::view(header);
      updateRawIntegerRow(temp.path(), "meta", kMetadataHeaderRecordId, bytes.first(bytes.size() - 1U));
      requireCorruptOpen(temp.path(), "Invalid library metadata header size 39 (expected 40)");
    }

    SECTION("long current-version header with a valid prefix")
    {
      auto bytes = std::array<std::byte, sizeof(header) + 1U>{};
      std::memcpy(bytes.data(), &header, sizeof(header));
      updateRawIntegerRow(temp.path(), "meta", kMetadataHeaderRecordId, bytes);
      requireCorruptOpen(temp.path(), "Invalid library metadata header size 41 (expected 40)");
    }

    SECTION("nonzero current-version flags")
    {
      header.flags = 1;
      updateRawIntegerRow(temp.path(), "meta", kMetadataHeaderRecordId, utility::bytes::view(header));
      requireCorruptLibrary(temp.path());
    }

    SECTION("nonzero reserved word")
    {
      header.reserved = 1;
      updateRawIntegerRow(temp.path(), "meta", kMetadataHeaderRecordId, utility::bytes::view(header));
      requireCorruptOpen(temp.path(), "Library metadata header has nonzero reserved bytes 0x00000001");
    }

    SECTION("nil library id")
    {
      header.libraryId = {};
      updateRawIntegerRow(temp.path(), "meta", kMetadataHeaderRecordId, utility::bytes::view(header));
      requireCorruptOpen(temp.path(), "Library metadata header has the nil library id");
    }
  }

  TEST_CASE("MusicLibrary - a fresh header carries zero reserved bytes and a non-nil id")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    auto const optBytes = readExistingIntegerKeyRecord(temp.path(), "meta", kMetadataHeaderRecordId);
    REQUIRE(optBytes);
    REQUIRE(optBytes->size() == sizeof(MetadataHeader));
    auto header = MetadataHeader{};
    std::memcpy(&header, optBytes->data(), sizeof(header));
    CHECK(header.reserved == 0);
    CHECK_FALSE(isNilLibraryId(header.libraryId));
  }

  TEST_CASE("MusicLibrary - admits only the current metadata record set and revision range")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("unknown metadata record")
    {
      createRawIntegerRow(temp.path(), "meta", 99, createStringData("unknown"));
      requireCorruptLibrary(temp.path());
    }

    SECTION("revision with wrong size")
    {
      auto const bytes = std::array<std::byte, sizeof(std::uint64_t) - 1U>{};
      createRawIntegerRow(temp.path(), "meta", kLibraryRevisionRecordId, bytes);
      requireCorruptLibrary(temp.path());
    }

    SECTION("persisted revision zero")
    {
      constexpr std::uint64_t kZeroRevision = 0;
      createRawIntegerRow(temp.path(), "meta", kLibraryRevisionRecordId, utility::bytes::view(kZeroRevision));
      requireCorruptLibrary(temp.path());
    }

    SECTION("reserved maximum revision")
    {
      constexpr auto kReservedRevision = std::numeric_limits<std::uint64_t>::max();
      createRawIntegerRow(temp.path(), "meta", kLibraryRevisionRecordId, utility::bytes::view(kReservedRevision));
      requireCorruptLibrary(temp.path());
    }

    SECTION("missing id space")
    {
      {
        auto environment = openEnvironment(temp.path(), {.flags = MDB_NOTLS, .maxDatabases = 8});
        auto transaction = beginWriteTransaction(environment);
        auto const database = openIntegerKeyDatabase(transaction, "meta");
        REQUIRE(database.writer(transaction).tryDelete(kIdSpaceRecordId));
        REQUIRE(transaction.commit());
      }

      requireCorruptOpen(temp.path(), "Metadata database has no id space record");
    }

    SECTION("id space with wrong size")
    {
      auto const bytes = std::array<std::byte, sizeof(IdSpace) + 4U>{};
      updateRawIntegerRow(temp.path(), "meta", kIdSpaceRecordId, bytes);
      requireCorruptOpen(temp.path(), "Library id space record has size 12 (expected 8)");
    }

    SECTION("id space with a List mark above the maximum List id")
    {
      auto const idSpace = IdSpace{.lastTrackId = 0, .lastListId = kMaxListId + 1U};
      updateRawIntegerRow(temp.path(), "meta", kIdSpaceRecordId, utility::bytes::view(idSpace));
      requireCorruptOpen(
        temp.path(),
        std::format("Library id space's last List id {} is above the maximum List id {}", kMaxListId + 1U, kMaxListId));
    }
  }

  TEST_CASE("MusicLibrary - the id space covers every stored Track, List, and saved-order id")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());
    auto const lowerMarks = [&temp](std::uint32_t const lastTrackId, std::uint32_t const lastListId)
    {
      auto const idSpace = IdSpace{.lastTrackId = lastTrackId, .lastListId = lastListId};
      updateRawIntegerRow(temp.path(), "meta", kIdSpaceRecordId, utility::bytes::view(idSpace));
    };

    SECTION("Track above the last Track id")
    {
      createRawTrackPair(temp.path(), TrackId{2}, "track.flac");
      createRawManifestRow(temp.path(), "track.flac", TrackId{2});
      lowerMarks(1, 0);
      requireCorruptOpen(temp.path(), "Track 2 is above the id space's last Track id 1");
    }

    SECTION("List above the last List id")
    {
      auto const payload = ao::test::requireValue(ListBuilder::makeEmpty().serialize());
      createRawIntegerRow(temp.path(), "lists", 2, payload);
      lowerMarks(0, 1);
      requireCorruptOpen(temp.path(), "List 2 is above the id space's last List id 1");
    }

    SECTION("List keyed by the reserved maximum id")
    {
      auto const payload = ao::test::requireValue(ListBuilder::makeEmpty().serialize());
      createRawIntegerRow(temp.path(), "lists", std::numeric_limits<std::uint32_t>::max(), payload);
      // Keep the mark admissible so the key itself is what open rejects.
      lowerMarks(0, kMaxListId);
      requireCorruptOpen(temp.path(), "List database contains the reserved id 4294967295");
    }

    SECTION("saved order above the last Track id")
    {
      coverRawIdSpace(temp.path(), 4, 0);
      auto builder = ListBuilder::makeEmpty();
      builder.orderTrackIds().add(TrackId{5});
      createRawIntegerRow(temp.path(), "lists", 1, ao::test::requireValue(builder.serialize()));
      requireCorruptOpen(temp.path(), "List 1 orders Track 5, above the id space's last Track id 4");
    }

    SECTION("marks above every row open")
    {
      coverRawIdSpace(temp.path(), 10, 10);
      std::ignore = makeTestMusicLibrary(temp.path(), temp.path());
      CHECK(readRawIdSpace(temp.path()) == IdSpace{.lastTrackId = 10, .lastListId = 10});
    }
  }

  TEST_CASE("MusicLibrary - maximum valid committed revision opens")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());
    constexpr auto kMaximumValidRevision = std::numeric_limits<std::uint64_t>::max() - 1U;
    createRawIntegerRow(temp.path(), "meta", kLibraryRevisionRecordId, utility::bytes::view(kMaximumValidRevision));

    auto const library = makeTestMusicLibrary(temp.path(), temp.path());
    auto const read = library.readTransaction();
    CHECK(library.libraryRevision(read) == kMaximumValidRevision);
  }

  TEST_CASE("MusicLibrary - Track and manifest admission work grows linearly")
  {
    auto const measure = [](std::size_t const trackCount)
    {
      auto const temp = ao::test::TempDir{};

      {
        auto library = makeTestMusicLibrary(temp.path(), temp.path());
        auto transaction = writeTransaction(library);
        auto createRes = transaction.apply(
          [trackCount](LibraryWrite& write) -> Result<>
          {
            auto writer = write.tracks();

            for (std::size_t index = 0; index < trackCount; ++index)
            {
              auto const uri = std::format("linear-{}.flac", index);
              auto track = TrackBuilder::makeEmpty();
              track.property().uri(uri);

              if (auto res = writer.create(track, FileManifestBuilder::makeEmpty()); !res)
              {
                return makeFailure(res.error());
              }
            }

            return {};
          });
        REQUIRE(createRes);
        REQUIRE(transaction.commit());
      }

      [[maybe_unused]] auto const reopened = makeTestMusicLibrary(temp.path(), temp.path());
      return detail::openValidationMetrics();
    };

    constexpr std::size_t kN = 24;
    auto const atN = measure(kN);
    auto const atTwoN = measure(kN * 2U);

    CHECK(atN.trackCursorRows == kN);
    CHECK(atN.manifestPointReads == kN);
    CHECK(atTwoN.trackCursorRows == 2U * atN.trackCursorRows);
    CHECK(atTwoN.manifestPointReads == 2U * atN.manifestPointReads);
  }

  TEST_CASE("MusicLibrary - admission reports StorageFull when the pinned map cannot fit the schema")
  {
    auto const temp = ao::test::TempDir{};
    auto const database = temp.path() / "tiny-db";
    constexpr std::size_t kUnusableMapSize = std::size_t{8} * 1024;

    SECTION("opening a session")
    {
      auto const res = MusicLibrary::open(temp.path(), database, {.pinnedMapBytes = kUnusableMapSize});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::StorageFull);
    }

    SECTION("applying initialization")
    {
      auto const res =
        MusicLibrary::initialize(database, InitializationMode::Apply, {.pinnedMapBytes = kUnusableMapSize});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::StorageFull);
    }
  }

  TEST_CASE("MusicLibrary - injected validation read fault remains a recoverable open result")
  {
    auto const temp = ao::test::TempDir{};
    auto const injection = lmdb::detail::ReadFaultInjection{MDB_PANIC};

    auto const res = openTestMusicLibrary(temp.path(), temp.path());

    REQUIRE_FALSE(res);
    CHECK(injection.hasBeenConsumed());
    CHECK(res.error().code == Error::Code::IoError);
    CHECK(res.error().message.contains("mdb_stat"));
  }

  TEST_CASE("MusicLibrary - a native validation miss is not evidence of a missing library")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());
    auto const options = MusicLibrary::Options{
      .pinnedMapBytes = kTestMusicLibraryMapBytes,
      .schemaPolicy = LibrarySchemaPolicy::RequireExisting,
    };
    auto const injection = lmdb::detail::ReadFaultInjection{MDB_NOTFOUND};

    SECTION("opening a session")
    {
      auto catalog = InitialLibraryCatalog::Nonempty;
      auto const res = MusicLibrary::open(temp.path(), temp.path(), options, &catalog);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
      CHECK(res.error().message.contains("mdb_stat"));
      CHECK(catalog == InitialLibraryCatalog::Unchecked);
    }

    SECTION("previewing initialization")
    {
      auto const res = MusicLibrary::initialize(temp.path(), InitializationMode::Preview, kInitializationOptions);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
    }

    CHECK(injection.hasBeenConsumed());
  }

  TEST_CASE("MusicLibrary - rejects invalid persisted dictionary state")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("dictionary ids must be dense from one")
    {
      createRawIntegerRow(temp.path(), "dictionary", 2, createStringData("gap"));
      requireCorruptLibrary(temp.path());
    }

    SECTION("dictionary keys must have the native 32-bit width")
    {
      auto const shortKey = std::array{std::byte{1}, std::byte{0}};
      createRawIntegerKeyRow(temp.path(), "dictionary", shortKey, createStringData("short"));
      requireCorruptLibrary(temp.path());
    }

    SECTION("dictionary text must be unique")
    {
      createRawIntegerRow(temp.path(), "dictionary", 1, createStringData("duplicate"));
      createRawIntegerRow(temp.path(), "dictionary", 2, createStringData("duplicate"));
      requireCorruptLibrary(temp.path());
    }
  }

  TEST_CASE("MusicLibrary - rejects invalid persisted Track state")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("Track keys must be nonzero")
    {
      createRawIntegerRow(temp.path(), "tracks_hot", 0, makeHotData());
      createRawIntegerRow(temp.path(), "tracks_cold", 0, makeColdData());
      requireCorruptLibrary(temp.path());
    }

    SECTION("Track payloads must be canonical")
    {
      auto const invalidHot = std::array{std::byte{0x42}};
      createRawIntegerRow(temp.path(), "tracks_hot", 1, invalidHot);
      createRawIntegerRow(temp.path(), "tracks_cold", 1, makeColdData());
      requireCorruptLibrary(temp.path());
    }

    SECTION("Track dictionary references must resolve")
    {
      constexpr auto kTrackUri = std::string_view{"track.flac"};
      createRawIntegerRow(temp.path(), "tracks_hot", 1, makeHotData(TrackHotHeader{.artistId = DictionaryId{1}}));
      createRawIntegerRow(temp.path(), "tracks_cold", 1, makeColdData({}, kTrackUri));
      createRawManifestRow(temp.path(), kTrackUri, TrackId{1});
      requireCorruptOpen(
        temp.path(), "Track 1 failed persisted validation: Track record contains an unresolved metadata dictionary id");
    }
  }

  TEST_CASE("MusicLibrary - requires a strict Track and manifest bijection")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("Track is missing its manifest")
    {
      createRawTrackPair(temp.path(), TrackId{1}, "a.flac");
      requireCorruptLibrary(temp.path());
    }

    SECTION("manifest names a missing Track")
    {
      createRawManifestRow(temp.path(), "a.flac", TrackId{1});
      requireCorruptLibrary(temp.path());
    }

    SECTION("manifest URI does not match its Track")
    {
      createRawTrackPair(temp.path(), TrackId{1}, "a.flac");
      createRawManifestRow(temp.path(), "b.flac", TrackId{1});
      requireCorruptLibrary(temp.path());
    }

    SECTION("manifest is bound to the wrong Track id")
    {
      createRawTrackPair(temp.path(), TrackId{1}, "a.flac");
      createRawManifestRow(temp.path(), "a.flac", TrackId{2});
      requireCorruptLibrary(temp.path());
    }

    SECTION("two Tracks participate in the same URI")
    {
      createRawTrackPair(temp.path(), TrackId{1}, "shared.flac");
      createRawTrackPair(temp.path(), TrackId{2}, "shared.flac");
      createRawManifestRow(temp.path(), "shared.flac", TrackId{1});
      createRawManifestRow(temp.path(), "extra.flac", TrackId{2});
      requireCorruptLibrary(temp.path());
    }

    SECTION("two manifests participate in the same Track id")
    {
      createRawTrackPair(temp.path(), TrackId{1}, "a.flac");
      createRawTrackPair(temp.path(), TrackId{2}, "b.flac");
      createRawManifestRow(temp.path(), "a.flac", TrackId{1});
      createRawManifestRow(temp.path(), "b.flac", TrackId{1});
      requireCorruptLibrary(temp.path());
    }
  }

  TEST_CASE("MusicLibrary - rejects missing referenced Resources")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());
    createRawTrackPair(temp.path(), TrackId{1}, "covered.flac", ResourceId{1});
    createRawManifestRow(temp.path(), "covered.flac", TrackId{1});

    requireCorruptLibrary(temp.path());
  }

  TEST_CASE("MusicLibrary - rejects invalid persisted List state")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("List keys must be nonzero")
    {
      auto const validPayload = ao::test::requireValue(ListBuilder::makeEmpty().serialize());
      createRawIntegerRow(temp.path(), "lists", 0, validPayload);
      requireCorruptLibrary(temp.path());
    }

    SECTION("List keys must have the native 32-bit width")
    {
      auto const shortKey = std::array{std::byte{1}, std::byte{0}};
      auto const validPayload = ao::test::requireValue(ListBuilder::makeEmpty().serialize());
      createRawIntegerKeyRow(temp.path(), "lists", shortKey, validPayload);
      requireCorruptLibrary(temp.path());
    }

    SECTION("List payloads must have the exact canonical layout")
    {
      auto const invalidPayload = std::array{std::byte{0x42}};
      createRawIntegerRow(temp.path(), "lists", 1, invalidPayload);
      requireCorruptLibrary(temp.path());
      checkInitializationRejected(temp.path(), Error::Code::CorruptData);
    }

    SECTION("saved-order Track ids must be nonzero")
    {
      auto builder = ListBuilder::makeEmpty();
      builder.orderTrackIds().add(TrackId{1});
      auto payload = ao::test::requireValue(builder.serialize());
      constexpr std::uint32_t kZeroTrackId = 0;
      std::memcpy(payload.data() + kListHeaderSize, &kZeroTrackId, sizeof(kZeroTrackId));
      createRawIntegerRow(temp.path(), "lists", 1, payload);
      requireCorruptLibrary(temp.path());
    }

    SECTION("saved-order Track ids must be unique")
    {
      auto builder = ListBuilder::makeEmpty();
      builder.orderTrackIds().add(TrackId{1}).add(TrackId{2});
      auto payload = ao::test::requireValue(builder.serialize());
      constexpr std::uint32_t kDuplicateTrackId = 1;
      std::memcpy(payload.data() + kListHeaderSize + sizeof(TrackId), &kDuplicateTrackId, sizeof(kDuplicateTrackId));
      createRawIntegerRow(temp.path(), "lists", 1, payload);
      requireCorruptLibrary(temp.path());
    }

    SECTION("parent must exist")
    {
      auto const payload = ao::test::requireValue(ListBuilder::makeEmpty().parentId(ListId{2}).serialize());
      createRawIntegerRow(temp.path(), "lists", 1, payload);
      requireCorruptLibrary(temp.path());
    }

    SECTION("parent graph must be acyclic")
    {
      auto const first = ao::test::requireValue(ListBuilder::makeEmpty().parentId(ListId{2}).serialize());
      auto const second = ao::test::requireValue(ListBuilder::makeEmpty().parentId(ListId{1}).serialize());
      createRawIntegerRow(temp.path(), "lists", 1, first);
      createRawIntegerRow(temp.path(), "lists", 2, second);
      requireCorruptLibrary(temp.path());
    }
  }

  TEST_CASE("MusicLibrary - accepts opaque invalid List filter text")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());
    constexpr auto kInvalidFilter = "((( not application grammar";
    auto const payload = ao::test::requireValue(ListBuilder::makeEmpty().filter(kInvalidFilter).serialize());
    createRawIntegerRow(temp.path(), "lists", 1, payload);

    auto libraryRes = openTestMusicLibrary(temp.path(), temp.path());

    REQUIRE(libraryRes);
    auto const transaction = libraryRes->readTransaction();
    auto const optList = libraryRes->lists().reader(transaction).get(ListId{1});
    REQUIRE(optList);
    CHECK(optList->filter() == kInvalidFilter);
  }

  TEST_CASE("MusicLibrary - retains stale saved-order Track ids")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());
    // Track 999 was allocated and deleted, so its rank outlives it.
    coverRawIdSpace(temp.path(), 999, 0);
    auto builder = ListBuilder::makeEmpty();
    builder.orderTrackIds().add(TrackId{999});
    auto const payload = ao::test::requireValue(builder.serialize());
    createRawIntegerRow(temp.path(), "lists", 1, payload);

    auto const library = makeTestMusicLibrary(temp.path(), temp.path());
    auto const read = library.readTransaction();
    auto const optList = library.lists().reader(read).get(ListId{1});
    REQUIRE(optList);
    REQUIRE(optList->orderTrackIds().size() == 1);
    CHECK(optList->orderTrackIds()[0] == TrackId{999});
  }

  TEST_CASE("MusicLibrary - rejects malformed or unreachable Resource descriptors")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("Resource key has the wrong width")
    {
      auto const shortKey = std::array{std::byte{1}, std::byte{0}};
      auto const payload = std::array{std::byte{0x42}};
      createRawIntegerKeyRow(temp.path(), "resources", shortKey, payload);
      requireCorruptLibrary(temp.path());
    }

    SECTION("Resource id zero is reserved")
    {
      auto const payload = std::array{std::byte{0x42}};
      createRawIntegerRow(temp.path(), "resources", 0, payload);
      requireCorruptLibrary(temp.path());
    }

    SECTION("Resource value must be exactly a descriptor")
    {
      createRawIntegerRow(temp.path(), "resources", 1, std::span<std::byte const>{});
      requireCorruptLibrary(temp.path());
    }

    SECTION("Resource value shorter than a descriptor is rejected")
    {
      auto const row = resourceDescriptorRow(1, 0);
      createRawIntegerRow(temp.path(), "resources", 1, std::span<std::byte const>{row}.first(row.size() - 1));
      requireCorruptLibrary(temp.path());
    }

    SECTION("Resource value longer than a descriptor is rejected")
    {
      auto wide = std::array<std::byte, kResourceDescriptorSize + 1>{};
      auto const row = resourceDescriptorRow(1, 0);
      std::ranges::copy(row, wide.begin());
      createRawIntegerRow(temp.path(), "resources", 1, wide);
      requireCorruptLibrary(temp.path());
    }

    SECTION("two rows carrying one digest are rejected")
    {
      auto const row = resourceDescriptorRow(7, 0);
      createRawIntegerRow(temp.path(), "resources", 7, row);
      createRawIntegerRow(temp.path(), "resources", 8, row);
      requireCorruptLibrary(temp.path());
    }

    SECTION("a row unreachable from its digest's initial key is rejected")
    {
      // A probe from 42 stops at the empty 43, so the row at 44 is invisible to
      // it and the next create for that digest would write a second row.
      createRawIntegerRow(temp.path(), "resources", 44, resourceDescriptorRow(42, 0));
      requireCorruptLibrary(temp.path());
    }
  }

  TEST_CASE("MusicLibrary - accepts reachable Resource collision clusters")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("a long collision cluster is accepted")
    {
      constexpr std::uint32_t kHomeKey = 100;
      constexpr std::uint32_t kClusterLength = 16;

      for (std::uint32_t offset = 0; offset < kClusterLength; ++offset)
      {
        createRawIntegerRow(temp.path(),
                            "resources",
                            kHomeKey + offset,
                            resourceDescriptorRow(kHomeKey, static_cast<std::uint8_t>(offset)));
      }

      auto const library = makeTestMusicLibrary(temp.path(), temp.path());
      auto const read = library.readTransaction();
      CHECK(library.resources().reader(read).get(ResourceId{kHomeKey + kClusterLength - 1}));
    }

    SECTION("a cluster spanning the wrap to the first key is accepted")
    {
      constexpr auto kLastKey = std::numeric_limits<std::uint32_t>::max();
      createRawIntegerRow(temp.path(), "resources", kLastKey, resourceDescriptorRow(kLastKey, 0));
      createRawIntegerRow(temp.path(), "resources", 1, resourceDescriptorRow(kLastKey, 1));
      createRawIntegerRow(temp.path(), "resources", 2, resourceDescriptorRow(kLastKey, 2));

      auto const library = makeTestMusicLibrary(temp.path(), temp.path());
      auto const read = library.readTransaction();
      CHECK(library.resources().reader(read).get(ResourceId{2}));
    }
  }

  TEST_CASE("MusicLibrary - accepts orphan Dictionary and unreferenced Resource rows")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    // An unreferenced descriptor is the expected steady state of a rescanned
    // library, not a fault: rows are append-only and nothing sweeps them.
    auto const row = resourceDescriptorRow(1, 0);
    createRawIntegerRow(temp.path(), "dictionary", 1, createStringData("unused"));
    createRawIntegerRow(temp.path(), "resources", 1, row);

    auto const library = makeTestMusicLibrary(temp.path(), temp.path());
    CHECK(library.dictionary().getOrDefault(DictionaryId{1}) == "unused");
    auto const read = library.readTransaction();
    auto const optResource = library.resources().reader(read).get(ResourceId{1});
    REQUIRE(optResource);
    CHECK(deriveResourceId(optResource->digest) == ResourceId{1});
  }

  TEST_CASE("MusicLibrary - rejects invalid persisted manifest state")
  {
    auto const temp = ao::test::TempDir{};
    initializeLibrary(temp.path());

    SECTION("manifest keys must be canonical library URIs")
    {
      auto const invalidKey = utility::bytes::view(std::string_view{"../x"});
      auto const validPayload = FileManifestBuilder::makeEmpty().trackId(TrackId{1}).serialize();
      createRawBlobRow(temp.path(), "file_manifest", invalidKey, validPayload);
      requireCorruptOpen(temp.path(), "File manifest key '../x' is not canonical");
    }

    // A later version's sub-file Track key continues its file's whole-file key
    // after a zero byte, so version 1 must refuse it as a manifest key, both
    // when the zero byte starts a new block after the URI and when it is the
    // URI's first padding byte. The message pins that the key check refuses it.
    auto const requireReservedKeyRefused = [&temp](std::string_view const reservedKey)
    {
      auto const validPayload = FileManifestBuilder::makeEmpty().trackId(TrackId{1}).serialize();
      createRawBlobRow(temp.path(), "file_manifest", utility::bytes::view(reservedKey), validPayload);
      requireCorruptOpen(temp.path(), "File manifest key is not minimally zero padded");
    };

    SECTION("a manifest key continued after a URI that fills its last block is reserved")
    {
      requireReservedKeyRefused(std::string_view{"song\0\0\0\0", 8});
    }

    SECTION("a manifest key continued after its URI's first padding byte is reserved")
    {
      requireReservedKeyRefused(std::string_view{"abc\0\x01\0\0\0", 8});
    }

    SECTION("manifest payloads must have the exact canonical layout")
    {
      auto const validKey = utility::bytes::view(std::string_view{"song"});
      auto const invalidPayload = std::array{std::byte{0x42}};
      createRawBlobRow(temp.path(), "file_manifest", validKey, invalidPayload);
      requireCorruptOpen(temp.path(), "File manifest payload has an invalid size");
    }

    SECTION("a correctly bound manifest cannot have a payload length without an audio signature")
    {
      constexpr auto kUri = std::string_view{"song"};
      createRawTrackPair(temp.path(), TrackId{1}, kUri);
      auto const payload = FileManifestBuilder::makeEmpty().trackId(TrackId{1}).audioPayloadLength(1).serialize();
      createRawBlobRow(temp.path(), "file_manifest", utility::bytes::view(kUri), payload);
      requireCorruptOpen(temp.path(), "File manifest payload contains an inconsistent audio identity");
    }
  }

  TEST_CASE("MusicLibrary - accessors return valid references")
  {
    auto const temp = ao::test::TempDir{};
    auto const ml = makeTestMusicLibrary(temp.path(), temp.path());

    CHECK_NOTHROW(ml.tracks());
    CHECK_NOTHROW(ml.lists());
    CHECK_NOTHROW(ml.resources());
    CHECK_NOTHROW(ml.dictionary());
    CHECK_NOTHROW(ml.manifest());
    CHECK(ml.rootPath() == temp.path());

    STATIC_REQUIRE(std::is_same_v<decltype(std::declval<MusicLibrary&>().tracks()), TrackStore const&>);
    STATIC_REQUIRE(std::is_same_v<decltype(std::declval<MusicLibrary&>().lists()), ListStore const&>);
    STATIC_REQUIRE(std::is_same_v<decltype(std::declval<MusicLibrary&>().resources()), ResourceStore const&>);
    STATIC_REQUIRE(std::is_same_v<decltype(std::declval<MusicLibrary&>().dictionary()), DictionaryStore const&>);
    STATIC_REQUIRE(std::is_same_v<decltype(std::declval<MusicLibrary&>().manifest()), FileManifestStore const&>);
    STATIC_REQUIRE(std::is_same_v<decltype(std::declval<MusicLibrary&>().metadataHeader()), MetadataHeader>);
  }

  TEST_CASE("WritableMusicLibrary - excludes another writer session until release", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");

    {
      auto firstWriterRes = WritableMusicLibrary::acquire(library);
      REQUIRE(firstWriterRes);

      auto secondWriterRes = WritableMusicLibrary::acquire(library);
      REQUIRE_FALSE(secondWriterRes);
      CHECK(secondWriterRes.error().code == Error::Code::Conflict);

      auto transaction = firstWriterRes->writeTransaction();
      REQUIRE(transaction.commit());
    }

    auto releasedWriterRes = WritableMusicLibrary::acquire(library);
    REQUIRE(releasedWriterRes);
  }

  TEST_CASE("MusicLibrary - one-shot initialization preserves a committed List and its revision")
  {
    auto const temp = ao::test::TempDir{};
    auto const& database = temp.path();
    auto const [libraryId, listId] = [&]
    {
      auto library = makeTestMusicLibrary(database, database);
      auto transaction = writeTransaction(library);
      auto const id = ao::test::requireValue(transaction.apply(
        [](LibraryWrite& write) { return write.lists().create(ListBuilder::makeEmpty().name("Favorites")); }));
      REQUIRE(transaction.commit());
      REQUIRE(library.libraryRevision(library.readTransaction()) == 1);
      return std::pair{library.metadataHeader().libraryId, id};
    }();

    for (auto const mode : {InitializationMode::Preview, InitializationMode::Apply})
    {
      CAPTURE(mode);
      REQUIRE(requireInitializationStatus(database, mode) == InitializationStatus::AlreadyInitialized);
      auto const library = ao::test::requireValue(
        MusicLibrary::open(database, database, {.schemaPolicy = LibrarySchemaPolicy::RequireExisting}));
      CHECK(library.metadataHeader().libraryId == libraryId);
      auto const read = library.readTransaction();
      CHECK(library.libraryRevision(read) == 1);
      auto const optList = library.lists().reader(read).get(listId);
      REQUIRE(optList);
      CHECK(optList->name() == "Favorites");
    }
  }

  TEST_CASE("MusicLibrary - one-shot initialization releases both locks on success and failure", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const& database = temp.path();
    auto const existing = MusicLibrary::Options{
      .pinnedMapBytes = kTestMusicLibraryMapBytes,
      .schemaPolicy = LibrarySchemaPolicy::RequireExisting,
    };
    auto const checkReleased = [&]
    {
      using Lock = detail::LockFile;

      for (auto const* name : {".aobus-writer.lock", ".aobus-open.lock"})
      {
        CAPTURE(name);
        CHECK(Lock::acquire(database / name, Lock::Mode::Exclusive, Lock::Creation::RequireExisting));
      }
    };

    SECTION("fresh and existing libraries")
    {
      REQUIRE(requireInitializationStatus(database, InitializationMode::Apply) == InitializationStatus::Initialized);
      checkReleased();
      auto const readId = [&]
      {
        auto const libraryRes = MusicLibrary::open(database, database, existing);
        REQUIRE(libraryRes);
        auto const read = libraryRes->readTransaction();
        CHECK(libraryRes->libraryRevision(read) == 0);
        return libraryRes->metadataHeader().libraryId;
      };
      auto const originalId = readId();

      for (auto const mode : {InitializationMode::Preview, InitializationMode::Apply})
      {
        CAPTURE(mode);
        REQUIRE(requireInitializationStatus(database, mode) == InitializationStatus::AlreadyInitialized);
        checkReleased();
        CHECK(readId() == originalId);
      }
    }

    SECTION("an incompatible version is not an existing or initializable library")
    {
      createLibraryMetadataHeader(database, kLibraryVersion + 1);

      for (auto const mode : {InitializationMode::Apply, InitializationMode::Preview})
      {
        CAPTURE(mode);
        auto const res = MusicLibrary::initialize(database, mode, kInitializationOptions);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::NotSupported);
        checkReleased();
      }
    }
  }

  TEST_CASE("WritableMusicLibrary - excludes a writer session in another process", "[concurrency]")
  {
    constexpr auto kTimeout = std::chrono::seconds{15};
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto writableRes = WritableMusicLibrary::acquire(library);
    REQUIRE(writableRes);
    auto const executablePath = ao::test::siblingProbeExecutablePath("ao_library_probe");
    REQUIRE_FALSE(executablePath.empty());
    auto const scenario = std::string{"writer-conflict:"} + temp.path().filename().string();
    auto const result = ao::test::runProbeProcess(executablePath, scenario, kTimeout);

    REQUIRE(result.hasSuccessfulExit());
    CHECK(result.standardOutput == "writer-conflict");
    CHECK(result.standardError.empty());
  }

  TEST_CASE("MusicLibrary - an exclusive open lock refuses opening until it is released", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "db";
    std::filesystem::create_directories(databasePath);

    {
      auto openLockRes =
        detail::LockFile::acquire(databasePath / ".aobus-open.lock", detail::LockFile::Mode::Exclusive);
      REQUIRE(openLockRes);

      auto const res = openTestMusicLibrary(temp.path(), databasePath);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::ResourceBusy);
      CHECK(res.error().message.contains("being upgraded or rolled back by another Aobus process"));
      auto const existingRes =
        MusicLibrary::open(temp.path(), databasePath, {.schemaPolicy = LibrarySchemaPolicy::RequireExisting});
      REQUIRE_FALSE(existingRes);
      CHECK(existingRes.error().code == Error::Code::ResourceBusy);

      checkInitializationRejected(databasePath, Error::Code::ResourceBusy);
      CHECK_FALSE(std::filesystem::exists(databasePath / ".aobus-writer.lock"));
      // The lock comes before the environment, so a refused open has not
      // touched LMDB beneath the exclusive holder.
      CHECK_FALSE(std::filesystem::exists(databasePath / "data.mdb"));
      CHECK_FALSE(std::filesystem::exists(databasePath / "lock.mdb"));
    }

    auto const missingRes =
      MusicLibrary::open(temp.path(), databasePath, {.schemaPolicy = LibrarySchemaPolicy::RequireExisting});
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().code == Error::Code::NotFound);
    CHECK(openTestMusicLibrary(temp.path(), databasePath));
  }

  TEST_CASE("MusicLibrary - an open library shares its open lock and refuses an exclusive holder", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const openLockPath = temp.path() / "db" / ".aobus-open.lock";
    auto const checkSharedOnly = [&]
    {
      CHECK(detail::LockFile::acquire(openLockPath, detail::LockFile::Mode::Shared));

      auto const exclusiveRes = detail::LockFile::acquire(openLockPath, detail::LockFile::Mode::Exclusive);
      REQUIRE_FALSE(exclusiveRes);
      CHECK(exclusiveRes.error().code == Error::Code::ResourceBusy);
    };

    {
      auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");

      SECTION("while it only reads")
      {
        checkSharedOnly();
      }

      SECTION("while it has a writer session")
      {
        auto writableRes = WritableMusicLibrary::acquire(library);
        REQUIRE(writableRes);
        checkSharedOnly();
      }

      SECTION("after its writer session ends")
      {
        REQUIRE(WritableMusicLibrary::acquire(library));
        checkSharedOnly();
      }
    }

    CHECK(detail::LockFile::acquire(openLockPath, detail::LockFile::Mode::Exclusive));
  }

#ifdef _WIN32
  TEST_CASE("MusicLibrary - Windows refuses to remove the lock files of an open library", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "db";
    auto library = makeTestMusicLibrary(temp.path(), databasePath);
    auto writableRes = WritableMusicLibrary::acquire(library);
    REQUIRE(writableRes);

    for (auto const& lockPath : {databasePath / ".aobus-open.lock", databasePath / ".aobus-writer.lock"})
    {
      auto ec = std::error_code{};
      CHECK_FALSE(std::filesystem::remove(lockPath, ec));
      CHECK(ec);
      CHECK(std::filesystem::exists(lockPath));
    }
  }
#endif

  TEST_CASE("MusicLibrary - a refused open releases its open lock", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};

    SECTION("a newer version is refused while the schema is admitted")
    {
      createLibraryMetadataHeader(temp.path(), kLibraryVersion + 1);

      auto const res = openTestMusicLibrary(temp.path(), temp.path());
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotSupported);
    }

    SECTION("an invalid Track row is refused while the stores are validated")
    {
      initializeLibrary(temp.path());
      createRawIntegerRow(temp.path(), "tracks_hot", 0, makeHotData());
      createRawIntegerRow(temp.path(), "tracks_cold", 0, makeColdData());

      auto const res = openTestMusicLibrary(temp.path(), temp.path());
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
    }

    // A leaked shared lock would not refuse a later open, only the exclusive
    // lock that an upgrade or rollback takes.
    CHECK(detail::LockFile::acquire(temp.path() / ".aobus-open.lock", detail::LockFile::Mode::Exclusive));
  }

  TEST_CASE("MusicLibrary - an exclusive open lock refuses opening in another process", "[concurrency]")
  {
    constexpr auto kTimeout = std::chrono::seconds{15};
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "db";
    std::filesystem::create_directories(databasePath);
    auto openLockRes = detail::LockFile::acquire(databasePath / ".aobus-open.lock", detail::LockFile::Mode::Exclusive);
    REQUIRE(openLockRes);
    auto const executablePath = ao::test::siblingProbeExecutablePath("ao_library_probe");
    REQUIRE_FALSE(executablePath.empty());
    auto const scenario = std::string{"open-busy:"} + temp.path().filename().string();
    auto const result = ao::test::runProbeProcess(executablePath, scenario, kTimeout);

    REQUIRE(result.hasSuccessfulExit());
    CHECK(result.standardOutput == "open-busy");
    CHECK(result.standardError.empty());
  }

  TEST_CASE("WritableMusicLibrary - active transaction retains the writer session")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto optTransaction = std::optional<WriteTransaction>{};

    {
      auto writerRes = WritableMusicLibrary::acquire(library);
      REQUIRE(writerRes);
      optTransaction.emplace(writerRes->writeTransaction());
    }

    auto activeTransactionWriterRes = WritableMusicLibrary::acquire(library);
    REQUIRE_FALSE(activeTransactionWriterRes);
    CHECK(activeTransactionWriterRes.error().code == Error::Code::Conflict);

    REQUIRE(optTransaction->commit());
    auto committedTransactionWriterRes = WritableMusicLibrary::acquire(library);
    REQUIRE(committedTransactionWriterRes);
  }

  TEST_CASE("WritableMusicLibrary - terminal transaction paths release the retained writer session")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");

    SECTION("abort by destruction")
    {
      {
        auto writerRes = WritableMusicLibrary::acquire(library);
        REQUIRE(writerRes);
        auto const transaction = writerRes->writeTransaction();
      }

      REQUIRE(WritableMusicLibrary::acquire(library));
    }

    SECTION("explicit abort")
    {
      auto optTransaction = std::optional<WriteTransaction>{};

      {
        auto writerRes = WritableMusicLibrary::acquire(library);
        REQUIRE(writerRes);
        optTransaction.emplace(writerRes->writeTransaction());
      }

      optTransaction->abort();
      REQUIRE(WritableMusicLibrary::acquire(library));
    }

    SECTION("commit failure")
    {
      auto optTransaction = std::optional<WriteTransaction>{};

      {
        auto writerRes = WritableMusicLibrary::acquire(library);
        REQUIRE(writerRes);
        optTransaction.emplace(writerRes->writeTransaction(WriteTransaction::Options{
          .optInjectedCommitFailure = Error{.code = Error::Code::IoError, .message = "injected failure"},
        }));
      }

      auto commitRes = optTransaction->commit();
      REQUIRE_FALSE(commitRes);
      CHECK(commitRes.error().code == Error::Code::IoError);
      REQUIRE(WritableMusicLibrary::acquire(library));
    }
  }
} // namespace ao::library::test
