// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/library/MusicLibrary.h>

#include "library/FileManifestValidation.h"
#include "library/LibraryIdentity.h"
#include "library/ListRecordValidation.h"
#include "library/LockFile.h"
#include "library/MetadataStore.h"
#include "library/OpenValidationMetrics.h"
#include "library/TrackRecordValidation.h"
#include "library/WriterSessionLease.h"
#include "library/detail/LibraryError.h"
#include "lmdb/detail/TransactionFailure.h"
#include "lmdb/detail/UnvalidatedDatabase.h"
#include <ao/AudioScalars.h>
#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileManifestView.h>
#include <ao/library/LibraryInitialization.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListLayout.h>
#include <ao/library/ListStore.h>
#include <ao/library/ListView.h>
#include <ao/library/MetadataLayout.h>
#include <ao/library/ResourceLayout.h>
#include <ao/library/ResourceStore.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/library/WriteTransaction.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Environment.h>
#include <ao/lmdb/Transaction.h>
#include <ao/utility/AtomicFile.h>
#include <ao/utility/ByteView.h>
#include <ao/utility/FileAccessPath.h>
#include <ao/utility/FileAllocation.h>
#include <ao/utility/FilesystemInspection.h>
#include <ao/utility/Path.h>
#include <ao/utility/Sha256.h>
#include <ao/utility/String.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::library
{
  namespace
  {
    // Capacity a fresh database starts with. LMDB would otherwise start at its
    // own 1 MiB default, which a first scan passes immediately. Generous because
    // it costs no disk: the data file grows with the pages transactions use.
    constexpr std::uint64_t kLmdbMapFloor = std::uint64_t{2} * 1024 * 1024 * 1024;
    // Where growth stops. Reaching it would take a library far larger than any
    // real collection; the ceiling is here to bound the address space one open
    // library reserves, not because the figure is expected.
    constexpr std::uint64_t kLmdbMapCeiling = std::uint64_t{64} * 1024 * 1024 * 1024;
    constexpr std::uint32_t kLmdbMaxDatabases = 8; // Seven named stores plus one spare.
    constexpr std::uint32_t kLmdbFileMode = 0664;

    // Every process holds this file's shared lock for as long as it has the
    // environment open, readers and writers alike, beside the writer lease. An
    // upgrade or rollback takes it exclusively, so neither can run while any
    // other process has the library open (decision 0020). The file has no
    // payload, and no operation moves or removes it.
    constexpr std::string_view kOpenLockFileName = ".aobus-open.lock";

    Result<detail::LockFile> acquireOpenLock(std::filesystem::path const& databasePath,
                                             detail::LockFile::Creation const creation)
    {
      auto lockRes = detail::LockFile::acquire(
        databasePath / utility::pathFromUtf8(kOpenLockFileName), detail::LockFile::Mode::Shared, creation);

      if (!lockRes && lockRes.error().code == Error::Code::ResourceBusy)
      {
        return makeFailure(lockRes.error(),
                           "The library at {} is being upgraded or rolled back by another Aobus process; "
                           "open it again when that has finished",
                           utility::quoteDiagnosticPath(databasePath));
      }

      return lockRes;
    }

    std::unexpected<Error> storageFailure(Error error)
    {
      // Only the data-file gate and an empty main catalog can establish absence.
      // A native miss during validation must not authorize initialization.
      if (error.code == Error::Code::NotFound)
      {
        error.code = Error::Code::CorruptData;
      }

      return makeFailure(std::move(error));
    }

    enum class AdmissionPurpose : std::uint8_t
    {
      Session,
      Initialization,
    };

    constexpr auto kDataFileName = std::string_view{"data.mdb"};
    constexpr auto kLmdbLockFileName = std::string_view{"lock.mdb"};
    constexpr auto kStorageFileNames = std::array{
      kDataFileName,
      kOpenLockFileName,
      detail::WriterSessionLease::kFileName,
      kLmdbLockFileName,
    };

    Result<> checkLmdbLockFile(std::filesystem::path const& path)
    {
      // LMDB can rewrite lock.mdb even during a preview or before an open fails.
      auto ec = std::error_code{};

      if (auto const entry = std::filesystem::symlink_status(path, ec);
          !ec && std::filesystem::is_regular_file(entry) && std::filesystem::hard_link_count(path, ec) == 1)
      {
        return {};
      }

      if (ec)
      {
        return makeFailure(
          Error::Code::IoError, "Cannot inspect {}: {}", utility::quoteDiagnosticPath(path), ec.message());
      }

      return makeFailure(Error::Code::IoError,
                         "LMDB lock file must not be a symbolic link or have other hard links: {}",
                         utility::quoteDiagnosticPath(path));
    }

    Result<> checkStorageFiles(std::filesystem::path const& databasePath, LibrarySchemaPolicy const policy)
    {
      auto existing = std::vector<std::filesystem::path>{};
      existing.reserve(kStorageFileNames.size());
      bool hasNonemptyData = false;

      for (auto const name : kStorageFileNames)
      {
        auto path = databasePath / utility::pathFromUtf8(name);
        auto const typeRes = utility::inspectFileType(path);

        if (!typeRes)
        {
          return makeFailure(typeRes.error());
        }

        if (*typeRes == std::filesystem::file_type::not_found)
        {
          continue;
        }

        if (*typeRes != std::filesystem::file_type::regular)
        {
          return makeFailure(Error::Code::IoError, "Not a regular file: {}", utility::quoteDiagnosticPath(path));
        }

        // Creating or writing any one of these files must not supply another's payload.
        for (auto const& other : existing)
        {
          auto ec = std::error_code{};

          if (std::filesystem::equivalent(path, other, ec))
          {
            return makeFailure(Error::Code::IoError,
                               "Library files must be distinct: {} and {}",
                               utility::quoteDiagnosticPath(path),
                               utility::quoteDiagnosticPath(other));
          }

          if (ec)
          {
            return makeFailure(Error::Code::IoError,
                               "Cannot compare {} and {}: {}",
                               utility::quoteDiagnosticPath(path),
                               utility::quoteDiagnosticPath(other),
                               ec.message());
          }
        }

        if (name == kLmdbLockFileName)
        {
          if (auto res = checkLmdbLockFile(path); !res)
          {
            return res;
          }
        }

        if (name == kDataFileName)
        {
          auto const sizeRes = utility::readableFileSize(path);

          if (!sizeRes)
          {
            return makeFailure(sizeRes.error());
          }

          hasNonemptyData = *sizeRes != 0;
        }

        existing.push_back(std::move(path));
      }

      if (policy == LibrarySchemaPolicy::RequireExisting && !hasNonemptyData)
      {
        return makeFailure(Error::Code::NotFound, "no existing library database: data.mdb is missing or empty");
      }

      return {};
    }

    Result<> checkDataFile(std::filesystem::path const& databasePath,
                           LibrarySchemaPolicy const policy,
                           AdmissionPurpose const purpose)
    {
      auto res = checkStorageFiles(databasePath, policy);

      if (purpose == AdmissionPurpose::Session || res || res.error().code != Error::Code::NotFound)
      {
        return res;
      }

      auto probeRes = detail::lockWriterFile(
        databasePath, detail::LockFile::Mode::Shared, detail::LockFile::Creation::RequireExisting);

      if (!probeRes)
      {
        if (probeRes.error().code != Error::Code::NotFound)
        {
          return makeFailure(std::move(probeRes.error()));
        }

        return res;
      }

      // Only a preview needs a single observation of missing data and writer availability.
      return checkStorageFiles(databasePath, policy);
    }

    struct AdmissionLocks final
    {
      detail::LockFile openLock;
      std::optional<detail::LockFile> optWriterLock = std::nullopt;
    };

    Result<AdmissionLocks> acquireAdmissionLocks(std::filesystem::path const& databasePath,
                                                 LibrarySchemaPolicy const policy,
                                                 AdmissionPurpose const purpose)
    {
      using Creation = detail::LockFile::Creation;

      if (auto res = utility::validateDirectoryPath(databasePath); !res)
      {
        return makeFailure(std::move(res.error()));
      }

      if (policy != LibrarySchemaPolicy::RequireExisting)
      {
        auto ec = std::error_code{};
        std::filesystem::create_directories(databasePath, ec);

        if (ec)
        {
          return makeFailure(Error::Code::IoError,
                             "Cannot create directory {}: {}",
                             utility::quoteDiagnosticPath(databasePath),
                             ec.message());
        }
      }

      auto lockRes = acquireOpenLock(databasePath, Creation::RequireExisting);

      if (!lockRes && lockRes.error().code == Error::Code::NotFound)
      {
        // A replacement may have created the permanent lock while we inspected the files.
        // Even a negative result is final only if the lock is still absent.
        auto res = checkDataFile(databasePath, policy, purpose);
        lockRes = acquireOpenLock(databasePath, res ? Creation::CreateIfMissing : Creation::RequireExisting);

        if (!res && !lockRes && lockRes.error().code == Error::Code::NotFound)
        {
          return makeFailure(std::move(res.error()));
        }
      }

      if (!lockRes)
      {
        return makeFailure(std::move(lockRes.error()));
      }

      if (auto res = checkDataFile(databasePath, policy, purpose); !res)
      {
        return makeFailure(std::move(res.error()));
      }

      auto locks = AdmissionLocks{.openLock = std::move(*lockRes)};

      if (purpose == AdmissionPurpose::Initialization)
      {
        auto const mode = policy == LibrarySchemaPolicy::RequireExisting ? detail::LockFile::Mode::Shared
                                                                         : detail::LockFile::Mode::Exclusive;
        auto writerRes = detail::lockWriterFile(databasePath, mode);

        if (!writerRes)
        {
          return makeFailure(std::move(writerRes.error()));
        }

        locks.optWriterLock.emplace(std::move(*writerRes));
      }

      return locks;
    }

    std::uint32_t environmentFlagsFor(MusicLibrary::Options const& options)
    {
      return options.flushCommits ? lmdb::kEnvNoTls : lmdb::kEnvNoTls | lmdb::kEnvNoSync;
    }

    std::chrono::sys_time<std::chrono::milliseconds> currentTimestamp()
    {
      return std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now());
    }

    Result<std::array<std::byte, 16>> generateLibraryId()
    {
      try
      {
        auto random = std::random_device{};
        auto bytes = std::array<std::byte, 16>{};

        // A nil id is reserved, so the draw repeats in the negligible case that
        // every byte came out zero.
        while (isNilLibraryId(bytes))
        {
          std::ranges::generate(bytes, [&random] { return static_cast<std::byte>(random()); });
        }

        return bytes;
      }
      catch (std::runtime_error const& error)
      {
        return makeFailure(Error::Code::IoError, "Failed to obtain library identity entropy: {}", error.what());
      }
    }

    Result<MetadataHeader> makeMetadataHeader()
    {
      auto const timestamp = currentTimestamp();
      auto libraryIdRes = generateLibraryId();

      if (!libraryIdRes)
      {
        return makeFailure(libraryIdRes.error());
      }

      return MetadataHeader{
        .magic = kMetadataMagic,
        .libraryVersion = kLibraryVersion,
        .flags = 0,
        .reserved = 0,
        .createdTime = timestamp,
        .libraryId = *libraryIdRes,
      };
    }

    constexpr auto kCurrentDatabaseNames = std::to_array<std::string_view>(
      {"meta", "tracks_hot", "tracks_cold", "lists", "resources", "dictionary", "file_manifest"});

    struct MetadataPrefix final
    {
      std::uint32_t magic = 0;
      std::uint32_t libraryVersion = 0;
    };

    static_assert(sizeof(MetadataPrefix) == 8);

    struct SchemaDatabases final
    {
      lmdb::IntegerKeyDatabase metadata;
      lmdb::IntegerKeyDatabase tracksHot;
      lmdb::IntegerKeyDatabase tracksCold;
      lmdb::IntegerKeyDatabase lists;
      lmdb::IntegerKeyDatabase resources;
      lmdb::IntegerKeyDatabase dictionary;
      lmdb::ByteKeyDatabase manifest;
    };

    Result<std::span<std::byte const>> loadMetadataHeaderBytes(lmdb::detail::UnvalidatedDatabase const& database,
                                                               lmdb::ReadTransaction const& transaction)
    {
      auto const optBytes = database.getRaw(transaction, utility::bytes::view(kMetadataHeaderRecordId));

      if (!optBytes)
      {
        return makeFailure(Error::Code::CorruptData, "Library metadata header was not found");
      }

      return *optBytes;
    }

    Result<MetadataPrefix> validateMetadataPrefix(std::span<std::byte const> const bytes)
    {
      if (bytes.size() < sizeof(MetadataPrefix))
      {
        return makeFailure(Error::Code::CorruptData,
                           "Library metadata header is shorter than the stable {}-byte prefix",
                           sizeof(MetadataPrefix));
      }

      auto prefix = MetadataPrefix{};
      std::memcpy(&prefix, bytes.data(), sizeof(prefix));

      if (prefix.magic != kMetadataMagic)
      {
        return makeFailure(Error::Code::CorruptData,
                           "Invalid library metadata magic 0x{:08x} (expected 0x{:08x})",
                           prefix.magic,
                           kMetadataMagic);
      }

      return prefix;
    }

    Result<MetadataHeader> validateCurrentMetadataHeader(std::span<std::byte const> const bytes)
    {
      if (bytes.size() != sizeof(MetadataHeader))
      {
        return makeFailure(Error::Code::CorruptData,
                           "Invalid library metadata header size {} (expected {})",
                           bytes.size(),
                           sizeof(MetadataHeader));
      }

      auto header = MetadataHeader{};
      std::memcpy(&header, bytes.data(), sizeof(header));

      if (header.flags != 0)
      {
        return makeFailure(
          Error::Code::CorruptData, "Library metadata header has unsupported flags 0x{:08x}", header.flags);
      }

      if (header.reserved != 0)
      {
        return makeFailure(
          Error::Code::CorruptData, "Library metadata header has nonzero reserved bytes 0x{:08x}", header.reserved);
      }

      if (isNilLibraryId(header.libraryId))
      {
        return makeFailure(Error::Code::CorruptData, "Library metadata header has the nil library id");
      }

      return header;
    }

    // LMDB 1.0 keys a named database's main-catalog entry by its name and terminating NUL.
    bool matchesCatalogKey(std::span<std::byte const> const key, std::string_view const expected) noexcept
    {
      return key.size() == expected.size() + 1 && key.back() == std::byte{0} &&
             std::ranges::equal(key.first(expected.size()), std::as_bytes(std::span<char const>{expected}));
    }

    bool isCatalogEmpty(lmdb::ByteKeyDatabase const& mainDatabase, lmdb::WriteTransaction const& transaction)
    {
      return mainDatabase.reader(transaction).entryCount() == 0;
    }

    Result<> requireMetadataCatalogEntry(lmdb::ByteKeyDatabase const& mainDatabase,
                                         lmdb::WriteTransaction const& transaction)
    {
      for (auto const& [key, value] : mainDatabase.reader(transaction))
      {
        std::ignore = value;

        if (matchesCatalogKey(key, "meta"))
        {
          return {};
        }
      }

      return makeFailure(Error::Code::CorruptData, "Nonempty library environment has no meta database");
    }

    Result<> validateCurrentCatalog(lmdb::ByteKeyDatabase const& mainDatabase,
                                    lmdb::WriteTransaction const& transaction)
    {
      auto seen = std::array<bool, kCurrentDatabaseNames.size()>{};
      std::size_t count = 0;

      for (auto const& [key, value] : mainDatabase.reader(transaction))
      {
        std::ignore = value;
        ++count;
        bool matched = false;

        for (std::size_t index = 0; index < kCurrentDatabaseNames.size(); ++index)
        {
          if (matchesCatalogKey(key, kCurrentDatabaseNames[index]))
          {
            seen[index] = true;
            matched = true;
            break;
          }
        }

        if (!matched)
        {
          return makeFailure(Error::Code::CorruptData, "Library main catalog contains an unknown entry");
        }
      }

      if (count != kCurrentDatabaseNames.size() || !std::ranges::all_of(seen, std::identity{}))
      {
        return makeFailure(Error::Code::CorruptData, "Library main catalog does not contain the exact current schema");
      }

      return {};
    }

    Result<lmdb::IntegerKeyDatabase> openIntegerKeySchemaDatabase(lmdb::WriteTransaction& transaction,
                                                                  bool const create,
                                                                  std::string const& name)
    {
      detail::recordOpenValidationNamedDatabaseOpen();
      return create ? lmdb::IntegerKeyDatabase::open(transaction, name)
                    : lmdb::IntegerKeyDatabase::openExisting(transaction, name);
    }

    Result<lmdb::ByteKeyDatabase> openByteKeySchemaDatabase(lmdb::WriteTransaction& transaction,
                                                            bool const create,
                                                            std::string const& name)
    {
      detail::recordOpenValidationNamedDatabaseOpen();
      return create ? lmdb::ByteKeyDatabase::open(transaction, name)
                    : lmdb::ByteKeyDatabase::openExisting(transaction, name);
    }

    Result<SchemaDatabases> openSchemaWithMetadata(lmdb::WriteTransaction& transaction,
                                                   bool const create,
                                                   lmdb::IntegerKeyDatabase metadata)
    {
      auto tracksHotRes = openIntegerKeySchemaDatabase(transaction, create, "tracks_hot");
      auto tracksColdRes = openIntegerKeySchemaDatabase(transaction, create, "tracks_cold");
      auto listsRes = openIntegerKeySchemaDatabase(transaction, create, "lists");
      auto resourcesRes = openIntegerKeySchemaDatabase(transaction, create, "resources");
      auto dictionaryRes = openIntegerKeySchemaDatabase(transaction, create, "dictionary");
      auto manifestRes = openByteKeySchemaDatabase(transaction, create, "file_manifest");

      if (!tracksHotRes)
      {
        return makeFailure(tracksHotRes.error());
      }

      if (!tracksColdRes)
      {
        return makeFailure(tracksColdRes.error());
      }

      if (!listsRes)
      {
        return makeFailure(listsRes.error());
      }

      if (!resourcesRes)
      {
        return makeFailure(resourcesRes.error());
      }

      if (!dictionaryRes)
      {
        return makeFailure(dictionaryRes.error());
      }

      if (!manifestRes)
      {
        return makeFailure(manifestRes.error());
      }

      return SchemaDatabases{
        .metadata = std::move(metadata),
        .tracksHot = std::move(*tracksHotRes),
        .tracksCold = std::move(*tracksColdRes),
        .lists = std::move(*listsRes),
        .resources = std::move(*resourcesRes),
        .dictionary = std::move(*dictionaryRes),
        .manifest = std::move(*manifestRes),
      };
    }

    Result<SchemaDatabases> openSchema(lmdb::WriteTransaction& transaction, bool const create)
    {
      auto metadataRes = openIntegerKeySchemaDatabase(transaction, create, "meta");

      if (!metadataRes)
      {
        return makeFailure(metadataRes.error());
      }

      return openSchemaWithMetadata(transaction, create, std::move(*metadataRes));
    }

    struct AdmittedSchema final
    {
      MetadataHeader header;
      IdSpace idSpace;
      SchemaDatabases databases;
    };

    Result<IdSpace> validateMetadataDatabase(lmdb::IntegerKeyDatabase const& database,
                                             lmdb::ReadTransaction const& transaction);

    Result<AdmittedSchema> createFreshSchema(lmdb::WriteTransaction& transaction)
    {
      auto schemaRes = openSchema(transaction, true);

      if (!schemaRes)
      {
        return makeFailure(schemaRes.error());
      }

      auto headerRes = makeMetadataHeader();

      if (!headerRes)
      {
        return makeFailure(headerRes.error());
      }

      auto const idSpace = IdSpace{};
      auto metadataWriter = schemaRes->metadata.writer(transaction);

      if (auto createRes = metadataWriter.create(kMetadataHeaderRecordId, utility::bytes::view(*headerRes)); !createRes)
      {
        return makeFailure(createRes.error());
      }

      if (auto createRes = metadataWriter.create(kIdSpaceRecordId, utility::bytes::view(idSpace)); !createRes)
      {
        return makeFailure(createRes.error());
      }

      return AdmittedSchema{.header = *headerRes, .idSpace = idSpace, .databases = std::move(*schemaRes)};
    }

    Result<AdmittedSchema> admitCurrentSchema(lmdb::ByteKeyDatabase const& mainDatabase,
                                              lmdb::WriteTransaction& transaction)
    {
      if (auto metadataEntryRes = requireMetadataCatalogEntry(mainDatabase, transaction); !metadataEntryRes)
      {
        return makeFailure(metadataEntryRes.error());
      }

      detail::recordOpenValidationNamedDatabaseOpen();
      auto rawMetadataRes = lmdb::detail::UnvalidatedDatabase::openExisting(transaction, "meta");

      if (!rawMetadataRes)
      {
        return makeFailure(rawMetadataRes.error());
      }

      auto headerBytesRes = loadMetadataHeaderBytes(*rawMetadataRes, transaction);

      if (!headerBytesRes)
      {
        return makeFailure(headerBytesRes.error());
      }

      auto prefixRes = validateMetadataPrefix(*headerBytesRes);

      if (!prefixRes)
      {
        return makeFailure(prefixRes.error());
      }

      // Version 1 is the first layout any release writes, so a stored version
      // other than the current one is newer or one no build writes. The first
      // format change adds the upgrade path for older versions here.
      static_assert(kLibraryVersion == 1, "an older stored library version needs the upgrade path of decision 0020");

      if (prefixRes->libraryVersion > kLibraryVersion)
      {
        return makeFailure(Error::Code::NotSupported,
                           "Unsupported library version {} (current {}): a newer version of Aobus created "
                           "or upgraded this library. Open it with that version or a later one; this build "
                           "has not changed it. Rebuilding it from media files loses the tags, lists, and "
                           "custom fields stored only in it.",
                           prefixRes->libraryVersion,
                           kLibraryVersion);
      }

      if (prefixRes->libraryVersion != kLibraryVersion)
      {
        return makeFailure(Error::Code::CorruptData,
                           "Library metadata header records version {}, which no Aobus build writes",
                           prefixRes->libraryVersion);
      }

      if (auto catalogRes = validateCurrentCatalog(mainDatabase, transaction); !catalogRes)
      {
        return makeFailure(catalogRes.error());
      }

      auto headerRes = validateCurrentMetadataHeader(*headerBytesRes);

      if (!headerRes)
      {
        return makeFailure(headerRes.error());
      }

      auto metadataRes = std::move(*rawMetadataRes).intoIntegerKey("meta");

      if (!metadataRes)
      {
        return makeFailure(metadataRes.error());
      }

      auto schemaRes = openSchemaWithMetadata(transaction, false, std::move(*metadataRes));

      if (!schemaRes)
      {
        return makeFailure(schemaRes.error());
      }

      auto idSpaceRes = validateMetadataDatabase(schemaRes->metadata, transaction);

      if (!idSpaceRes)
      {
        return makeFailure(idSpaceRes.error());
      }

      return AdmittedSchema{.header = *headerRes, .idSpace = *idSpaceRes, .databases = std::move(*schemaRes)};
    }

    Result<std::uint32_t> decodePersistedId(lmdb::IntegerKeyDatabase::Reader::KeyView const key,
                                            std::string_view const database)
    {
      if (key.size() != sizeof(std::uint32_t))
      {
        return makeFailure(Error::Code::CorruptData, "{} contains a {}-byte integer key", database, key.size());
      }

      std::uint32_t value = 0;
      std::memcpy(&value, key.data(), sizeof(value));
      return value;
    }

    Result<IdSpace> validateIdSpaceRecord(std::span<std::byte const> const payload)
    {
      if (payload.size() != sizeof(IdSpace))
      {
        return makeFailure(Error::Code::CorruptData,
                           "Library id space record has size {} (expected {})",
                           payload.size(),
                           sizeof(IdSpace));
      }

      auto idSpace = IdSpace{};
      std::memcpy(&idSpace, payload.data(), sizeof(idSpace));

      // No writer allocates a List id above the ceiling, so a higher mark is
      // corrupt rather than an exhausted id space.
      if (idSpace.lastListId > kMaxListId)
      {
        return makeFailure(Error::Code::CorruptData,
                           "Library id space's last List id {} is above the maximum List id {}",
                           idSpace.lastListId,
                           kMaxListId);
      }

      return idSpace;
    }

    Result<IdSpace> validateMetadataDatabase(lmdb::IntegerKeyDatabase const& database,
                                             lmdb::ReadTransaction const& transaction)
    {
      auto const reader = database.reader(transaction);
      bool foundHeader = false;
      auto optIdSpace = std::optional<IdSpace>{};

      for (auto const& [key, payload] : reader)
      {
        auto idRes = decodePersistedId(key, "Metadata database");

        if (!idRes)
        {
          return makeFailure(idRes.error());
        }

        if (*idRes == kMetadataHeaderRecordId)
        {
          // The version gate already point-read and validated this value in this snapshot.
          foundHeader = true;
          continue;
        }

        if (*idRes == kIdSpaceRecordId)
        {
          auto idSpaceRes = validateIdSpaceRecord(payload);

          if (!idSpaceRes)
          {
            return makeFailure(idSpaceRes.error());
          }

          optIdSpace = *idSpaceRes;
          continue;
        }

        if (*idRes != kLibraryRevisionRecordId)
        {
          return makeFailure(Error::Code::CorruptData, "Metadata database contains unknown record {}", *idRes);
        }

        std::uint64_t revision = 0;

        if (payload.size() != sizeof(revision))
        {
          return makeFailure(Error::Code::CorruptData,
                             "Library revision record has size {} (expected {})",
                             payload.size(),
                             sizeof(revision));
        }

        std::memcpy(&revision, payload.data(), sizeof(revision));

        if (revision == 0 || revision == std::numeric_limits<std::uint64_t>::max())
        {
          return makeFailure(Error::Code::CorruptData, "Library revision record contains reserved value {}", revision);
        }
      }

      if (!foundHeader)
      {
        return makeFailure(Error::Code::CorruptData, "Metadata database has no header record");
      }

      if (!optIdSpace)
      {
        return makeFailure(Error::Code::CorruptData, "Metadata database has no id space record");
      }

      return *optIdSpace;
    }

    /// Enough of a digest to spread rows across buckets; the set compares the
    /// whole value, so a truncated hash costs a collision and never a wrong
    /// answer.
    struct ResourceDigestHash final
    {
      std::size_t operator()(utility::Sha256Digest const& digest) const noexcept
      {
        std::size_t value = 0;

        for (std::size_t byteIndex = 0; byteIndex < sizeof(std::size_t); ++byteIndex)
        {
          value = (value << 8U) | static_cast<std::size_t>(digest.bytes[byteIndex]);
        }

        return value;
      }
    };

    /// One row as the resource gate needs it: where it sits, and where its
    /// digest says a probe for it begins.
    struct ResourceRowPlacement final
    {
      std::uint32_t key = 0;
      std::uint32_t homeKey = 0;
    };

    /// A maximal span of occupied keys. `ResourceStore::Writer::create` stops at
    /// the first empty slot, so a row is findable only when its home key and its
    /// stored key fall in one of these, with the stored key at or after the home
    /// key.
    struct OccupiedKeyRun final
    {
      std::uint32_t first = 0;
      std::uint32_t last = 0;
    };

    /**
     * @p placements arrives in key order because the resource database is
     * integer-keyed, so one pass is enough.
     */
    std::vector<OccupiedKeyRun> collectOccupiedKeyRuns(std::vector<ResourceRowPlacement> const& placements)
    {
      auto runs = std::vector<OccupiedKeyRun>{};

      for (auto const& placement : placements)
      {
        if (!runs.empty() && runs.back().last + 1U == placement.key)
        {
          runs.back().last = placement.key;
          continue;
        }

        runs.push_back(OccupiedKeyRun{.first = placement.key, .last = placement.key});
      }

      return runs;
    }

    /**
     * @brief Whether a probe from @p homeKey reaches @p key.
     *
     * A probe walks upward from the home key and stops at the first empty slot,
     * so reachability is exactly "no gap in between". @p runs is ascending, and
     * @p runCursor advances with the ascending rows, which keeps the whole check
     * one pass plus a constant per row rather than a walk up each chain — a walk
     * would make one long collision cluster quadratic and break the admission
     * cost the open gate is measured against.
     *
     * The key space wraps from the maximum key to `1`, so a run ending at the
     * maximum and a run starting at `1` are one chain.
     */
    bool isReachableFromHomeKey(ResourceRowPlacement const& placement,
                                std::vector<OccupiedKeyRun> const& runs,
                                std::size_t& runCursor)
    {
      while (runCursor < runs.size() && runs[runCursor].last < placement.key)
      {
        ++runCursor;
      }

      AO_INVARIANT(runCursor < runs.size() && runs[runCursor].first <= placement.key,
                   "Resource {} is missing from the occupied-key runs built from the same rows",
                   placement.key);
      auto const& run = runs[runCursor];

      if (placement.homeKey >= run.first && placement.homeKey <= placement.key)
      {
        return true;
      }

      // The chain may enter this run by wrapping, which is only possible when
      // this run starts at the first valid key and another run ends at the last.
      auto const wraps =
        run.first == 1U && runs.back().last == std::numeric_limits<std::uint32_t>::max() && runs.size() > 1U;

      return wraps && placement.homeKey >= runs.back().first;
    }

    Result<> validateResourceDatabase(lmdb::IntegerKeyDatabase const& database,
                                      lmdb::ReadTransaction const& transaction)
    {
      auto const reader = database.reader(transaction);
      auto placements = std::vector<ResourceRowPlacement>{};
      placements.reserve(reader.entryCount());
      auto digests = std::unordered_set<utility::Sha256Digest, ResourceDigestHash>{};
      digests.reserve(reader.entryCount());

      for (auto const& [key, payload] : reader)
      {
        auto idRes = decodePersistedId(key, "Resource database");

        if (!idRes)
        {
          return makeFailure(idRes.error());
        }

        if (*idRes == 0)
        {
          return makeFailure(Error::Code::CorruptData, "Resource database contains the reserved id zero");
        }

        auto const optDescriptor = parseResourceDescriptor(payload);

        if (!optDescriptor)
        {
          return makeFailure(Error::Code::CorruptData,
                             "Resource {} holds {} bytes rather than a {}-byte descriptor",
                             *idRes,
                             payload.size(),
                             kResourceDescriptorSize);
        }

        if (!digests.insert(optDescriptor->digest).second)
        {
          return makeFailure(Error::Code::CorruptData,
                             "Resource {} repeats the digest {}",
                             *idRes,
                             utility::sha256Hex(optDescriptor->digest));
        }

        placements.push_back(
          ResourceRowPlacement{.key = *idRes, .homeKey = deriveResourceId(optDescriptor->digest).raw()});
      }

      auto const runs = collectOccupiedKeyRuns(placements);
      std::size_t runCursor = 0;

      for (auto const& placement : placements)
      {
        if (!isReachableFromHomeKey(placement, runs, runCursor))
        {
          return makeFailure(Error::Code::CorruptData,
                             "Resource {} is unreachable from its digest's initial key {}, so a later write "
                             "would store the same content twice",
                             placement.key,
                             placement.homeKey);
        }
      }

      return {};
    }

    Result<> validateManifestDatabase(lmdb::ByteKeyDatabase const& database, lmdb::ReadTransaction const& transaction)
    {
      auto const reader = database.reader(transaction);

      for (auto const& [key, payload] : reader)
      {
        if (auto validationRes = validateFileManifestEntry(key, payload); !validationRes)
        {
          return makeFailure(validationRes.error());
        }
      }

      return {};
    }

    // Completes the Track pass's point bindings with an allocation-free carrier
    // traversal and weighted row count, proving that no manifest member is extra.
    Result<> validateCarrierMemberships(lmdb::IntegerKeyDatabase::Reader const& hotReader,
                                        lmdb::IntegerKeyDatabase::Reader const& coldReader,
                                        lmdb::ByteKeyDatabase::Reader const& manifestReader)
    {
      std::size_t memberCount = 0;

      for (auto const& [key, payload] : manifestReader)
      {
        auto const uriRes = validateFileManifestKey(key);
        AO_INVARIANT(uriRes, "Previously validated manifest key became invalid during admission");
        auto const manifest = FileManifestView{payload};
        memberCount += std::max(std::size_t{1}, static_cast<std::size_t>(manifest.segmentCount()));
        std::uint16_t previousOrdinal = 0;
        std::uint64_t previousEnd = 0;
        auto rate = SampleRate{};

        for (auto const id : manifest.segmentTrackIds())
        {
          auto const optHot = hotReader.get(id.raw());
          auto const optCold = coldReader.get(id.raw());

          if (!optHot || !optCold)
          {
            return makeFailure(Error::Code::CorruptData, "Carrier references a missing Track");
          }

          auto const view = TrackView{*optHot, *optCold};
          auto const optSegment = view.property().segment();

          if (!optSegment || view.property().uri() != *uriRes ||
              (previousOrdinal != 0 && rate != view.property().sampleRate()) ||
              optSegment->ordinal <= previousOrdinal || optSegment->startFrame < previousEnd ||
              optSegment->startFrame > manifest.totalFrames() ||
              optSegment->frameCount > manifest.totalFrames() - optSegment->startFrame)
          {
            return makeFailure(Error::Code::CorruptData, "Carrier membership, order, rate, or extent is invalid");
          }

          previousOrdinal = optSegment->ordinal;
          previousEnd = optSegment->startFrame + optSegment->frameCount;
          rate = view.property().sampleRate();
        }
      }

      if (memberCount != hotReader.entryCount())
      {
        return makeFailure(Error::Code::CorruptData, "Track and manifest membership counts disagree");
      }

      return {};
    }

    Result<> validateTrackDatabases(lmdb::IntegerKeyDatabase const& hotDatabase,
                                    lmdb::IntegerKeyDatabase const& coldDatabase,
                                    lmdb::IntegerKeyDatabase const& resourceDatabase,
                                    lmdb::ByteKeyDatabase const& manifestDatabase,
                                    lmdb::ReadTransaction const& transaction,
                                    DictionaryStore const& dictionary,
                                    std::uint32_t const lastTrackId)
    {
      auto const hotReader = hotDatabase.reader(transaction);
      auto const coldReader = coldDatabase.reader(transaction);
      auto const resourceReader = resourceDatabase.reader(transaction);
      auto const manifestReader = manifestDatabase.reader(transaction);

      auto hot = hotReader.begin();
      auto cold = coldReader.begin();
      auto const hotEnd = hotReader.end();
      auto const coldEnd = coldReader.end();

      while (hot != hotEnd && cold != coldEnd)
      {
        detail::recordOpenValidationTrackRow();
        auto const& [hotKey, hotPayload] = *hot;
        auto const& [coldKey, coldPayload] = *cold;
        auto hotIdRes = decodePersistedId(hotKey, "Hot Track database");
        auto coldIdRes = decodePersistedId(coldKey, "Cold Track database");

        if (!hotIdRes)
        {
          return makeFailure(hotIdRes.error());
        }

        if (!coldIdRes)
        {
          return makeFailure(coldIdRes.error());
        }

        if (*hotIdRes == 0 || *coldIdRes == 0 || *hotIdRes != *coldIdRes)
        {
          return makeFailure(Error::Code::CorruptData,
                             "Hot and cold Track keys do not form matching nonzero pairs: {} and {}",
                             *hotIdRes,
                             *coldIdRes);
        }

        if (*hotIdRes > lastTrackId)
        {
          return makeFailure(
            Error::Code::CorruptData, "Track {} is above the id space's last Track id {}", *hotIdRes, lastTrackId);
        }

        if (auto validationRes = validateSerializedTrackReferences(hotPayload, coldPayload, dictionary); !validationRes)
        {
          return makeFailure(validationRes.error(),
                             Error::Code::CorruptData,
                             "Track {} failed persisted validation: {}",
                             *hotIdRes,
                             validationRes.error().message);
        }

        auto const view = TrackView{hotPayload, coldPayload};

        for (auto const cover : view.coverArt())
        {
          if (!resourceReader.get(cover.resourceId.raw()))
          {
            return makeFailure(
              Error::Code::CorruptData, "Track {} references missing Resource {}", *hotIdRes, cover.resourceId.raw());
          }
        }

        auto const uri = view.property().uri();
        auto const manifestKey = detail::PaddedFileManifestKey{uri};
        detail::recordOpenValidationManifestPointRead();
        auto const optManifestPayload = manifestReader.get(manifestKey.bytes());

        if (!optManifestPayload)
        {
          return makeFailure(Error::Code::CorruptData, "Track {} has no file manifest row for '{}'", *hotIdRes, uri);
        }

        auto const manifestView = FileManifestView{*optManifestPayload};

        if (auto const isSegment = view.property().segment().has_value();
            !manifestView.isValid() ||
            (isSegment ? !std::ranges::contains(manifestView.segmentTrackIds(), TrackId{*hotIdRes})
                       : manifestView.segmentCount() != 0 || manifestView.trackId().raw() != *hotIdRes))
        {
          return makeFailure(
            Error::Code::CorruptData, "Track {} has a mismatched file manifest binding for '{}'", *hotIdRes, uri);
        }

        ++hot;
        ++cold;
      }

      if (hot != hotEnd || cold != coldEnd)
      {
        return makeFailure(Error::Code::CorruptData, "Hot and cold Track databases contain different key sets");
      }

      return validateCarrierMemberships(hotReader, coldReader, manifestReader);
    }

    /// One List row's key and record, including the id space rules that keep
    /// its key and saved order inside allocated ids.
    Result<> validateListRow(std::uint32_t const id, std::span<std::byte const> const payload, IdSpace const& idSpace)
    {
      if (id == 0 || id > kMaxListId)
      {
        return makeFailure(Error::Code::CorruptData, "List database contains the reserved id {}", id);
      }

      if (id > idSpace.lastListId)
      {
        return makeFailure(
          Error::Code::CorruptData, "List {} is above the id space's last List id {}", id, idSpace.lastListId);
      }

      if (auto validationRes = validateSerializedList(payload); !validationRes)
      {
        return makeFailure(validationRes.error(),
                           Error::Code::CorruptData,
                           "List {} failed persisted validation: {}",
                           id,
                           validationRes.error().message);
      }

      for (auto const trackId : ListView{payload}.orderTrackIds())
      {
        if (trackId.raw() > idSpace.lastTrackId)
        {
          return makeFailure(Error::Code::CorruptData,
                             "List {} orders Track {}, above the id space's last Track id {}",
                             id,
                             trackId.raw(),
                             idSpace.lastTrackId);
        }
      }

      return {};
    }

    Result<> validateListDatabase(lmdb::IntegerKeyDatabase const& database,
                                  lmdb::ReadTransaction const& transaction,
                                  IdSpace const& idSpace)
    {
      auto const reader = database.reader(transaction);
      enum class Color : std::uint8_t
      {
        White,
        Gray,
        Black,
      };
      struct Node final
      {
        std::uint32_t parentId = 0;
        Color color = Color::White;
      };
      auto nodes = std::unordered_map<std::uint32_t, Node>{};
      nodes.reserve(reader.entryCount());

      for (auto const& [key, payload] : reader)
      {
        auto idRes = decodePersistedId(key, "List database");

        if (!idRes)
        {
          return makeFailure(idRes.error());
        }

        if (auto rowRes = validateListRow(*idRes, payload, idSpace); !rowRes)
        {
          return rowRes;
        }

        auto const [it, inserted] = nodes.emplace(*idRes, Node{.parentId = ListView{payload}.parentId().raw()});
        std::ignore = it;
        AO_INVARIANT(inserted, "LMDB yielded a duplicate List key");
      }

      for (auto const& [id, node] : nodes)
      {
        if (node.parentId != 0 && !nodes.contains(node.parentId))
        {
          return makeFailure(Error::Code::CorruptData, "List {} references missing parent {}", id, node.parentId);
        }
      }

      auto path = std::vector<std::uint32_t>{};
      path.reserve(nodes.size());

      for (auto const& [startId, startNode] : nodes)
      {
        if (startNode.color != Color::White)
        {
          continue;
        }

        path.clear();
        auto currentId = startId;

        while (currentId != 0)
        {
          auto& current = nodes.at(currentId);

          if (current.color == Color::Black)
          {
            break;
          }

          if (current.color == Color::Gray)
          {
            return makeFailure(Error::Code::CorruptData, "List parent graph contains a cycle through {}", currentId);
          }

          current.color = Color::Gray;
          path.push_back(currentId);
          currentId = current.parentId;
        }

        for (auto const id : path)
        {
          nodes.at(id).color = Color::Black;
        }
      }

      return {};
    }
  } // namespace

  struct MusicLibrary::Impl final
  {
    // Close the environment before releasing the writer guard, then the open lock.
    AdmissionLocks locks;
    std::filesystem::path const musicRoot;
    std::filesystem::path const databasePath;
    lmdb::Environment env;
    lmdb::WriteTransaction initializationTransaction;
    MetadataHeader const admittedHeader;
    detail::LibraryIdentity identity;
    MetadataStore metadataStore;
    TrackStore tracks;
    ListStore lists;
    ResourceStore resources;
    DictionaryStore dictionary;
    FileManifestStore manifest;

    Impl(AdmissionLocks locks,
         std::filesystem::path musicRoot,
         std::filesystem::path databasePath,
         lmdb::Environment env,
         lmdb::WriteTransaction initializationTransaction,
         MetadataHeader metadataHeader,
         lmdb::IntegerKeyDatabase metadataDb,
         lmdb::IntegerKeyDatabase tracksHotDb,
         lmdb::IntegerKeyDatabase tracksColdDb,
         lmdb::IntegerKeyDatabase listsDb,
         lmdb::IntegerKeyDatabase resourcesDb,
         lmdb::IntegerKeyDatabase dictionaryDb,
         lmdb::ByteKeyDatabase manifestDb)
      : locks{std::move(locks)}
      , musicRoot{std::move(musicRoot)}
      , databasePath{std::move(databasePath)}
      , env{std::move(env)}
      , initializationTransaction{std::move(initializationTransaction)}
      , admittedHeader{metadataHeader}
      , metadataStore{std::move(metadataDb)}
      , tracks{std::move(tracksHotDb), std::move(tracksColdDb), identity}
      , lists{std::move(listsDb), identity}
      , resources{std::move(resourcesDb), identity}
      , dictionary{std::move(dictionaryDb), this->initializationTransaction, identity}
      , manifest{std::move(manifestDb), identity}
    {
    }

    static Result<std::unique_ptr<Impl>> admit(AdmissionPurpose purpose,
                                               std::filesystem::path musicRoot,
                                               std::filesystem::path databasePath,
                                               Options const& options,
                                               InitialLibraryCatalog& initialCatalog);

    static Result<std::unique_ptr<Impl>> create(AdmissionLocks locks,
                                                std::filesystem::path musicRoot,
                                                std::filesystem::path databasePath,
                                                Options const& options,
                                                InitialLibraryCatalog& initialCatalog)
    {
      auto envRes =
        lmdb::Environment::open(databasePath,
                                lmdb::Environment::Options{
                                  .flags = environmentFlagsFor(options),
                                  .mode = kLmdbFileMode,
                                  .maxDatabases = kLmdbMaxDatabases,
                                  .maxReaders = options.maxReaders,
                                  .pinnedMapBytes = options.pinnedMapBytes,
                                  .capacity = {.minimumMapBytes = kLmdbMapFloor, .maximumMapBytes = kLmdbMapCeiling},
                                });

      if (!envRes)
      {
        return makeFailure(envRes.error());
      }

      // LMDB derives its key limit from the page size the environment was
      // created with, so a database with smaller pages, or an LMDB build with
      // a smaller fixed limit, could not store every valid manifest key.
      if (auto const maxKeySize = envRes->maxKeySize(); maxKeySize < detail::PaddedFileManifestKey::kCapacity)
      {
        return makeFailure(Error::Code::NotSupported,
                           "LMDB accepts keys of at most {} bytes in this database, but a library manifest "
                           "key may take {} bytes",
                           maxKeySize,
                           detail::PaddedFileManifestKey::kCapacity);
      }

      auto initializationTransactionRes = lmdb::WriteTransaction::begin(*envRes);

      if (!initializationTransactionRes)
      {
        return makeFailure(initializationTransactionRes.error());
      }

      auto mainDatabaseRes = lmdb::ByteKeyDatabase::main(*initializationTransactionRes);

      if (!mainDatabaseRes)
      {
        return makeFailure(std::move(mainDatabaseRes.error()));
      }

      auto const mainDatabase = std::move(*mainDatabaseRes);
      auto const catalogEmpty = isCatalogEmpty(mainDatabase, *initializationTransactionRes);

      initialCatalog = catalogEmpty ? InitialLibraryCatalog::Empty : InitialLibraryCatalog::Nonempty;

      if (catalogEmpty && options.schemaPolicy == LibrarySchemaPolicy::RequireExisting)
      {
        return makeFailure(Error::Code::NotFound, "No existing library schema");
      }

      auto admittedSchemaRes = catalogEmpty ? createFreshSchema(*initializationTransactionRes)
                                            : admitCurrentSchema(mainDatabase, *initializationTransactionRes);

      if (!admittedSchemaRes)
      {
        return makeFailure(admittedSchemaRes.error());
      }

      auto const admittedSchema = std::move(*admittedSchemaRes);
      auto const& schema = admittedSchema.databases;

      auto implPtr = std::make_unique<Impl>(std::move(locks),
                                            std::move(musicRoot),
                                            std::move(databasePath),
                                            std::move(*envRes),
                                            std::move(*initializationTransactionRes),
                                            admittedSchema.header,
                                            schema.metadata,
                                            schema.tracksHot,
                                            schema.tracksCold,
                                            schema.lists,
                                            schema.resources,
                                            schema.dictionary,
                                            schema.manifest);

      if (auto validationRes = validateResourceDatabase(schema.resources, implPtr->initializationTransaction);
          !validationRes)
      {
        return makeFailure(validationRes.error());
      }

      if (auto validationRes = validateManifestDatabase(schema.manifest, implPtr->initializationTransaction);
          !validationRes)
      {
        return makeFailure(validationRes.error());
      }

      if (auto validationRes = validateTrackDatabases(schema.tracksHot,
                                                      schema.tracksCold,
                                                      schema.resources,
                                                      schema.manifest,
                                                      implPtr->initializationTransaction,
                                                      implPtr->dictionary,
                                                      admittedSchema.idSpace.lastTrackId);
          !validationRes)
      {
        return makeFailure(validationRes.error());
      }

      if (auto validationRes =
            validateListDatabase(schema.lists, implPtr->initializationTransaction, admittedSchema.idSpace);
          !validationRes)
      {
        return makeFailure(validationRes.error());
      }

      if (auto res = implPtr->initializationTransaction.commit(); !res)
      {
        return makeFailure(std::move(res.error()));
      }

      return implPtr;
    }
  };

  MusicLibrary::~MusicLibrary() = default;
  MusicLibrary::MusicLibrary(MusicLibrary&&) noexcept = default;
  MusicLibrary& MusicLibrary::operator=(MusicLibrary&&) noexcept = default;

  Result<MusicLibrary> MusicLibrary::open(std::filesystem::path musicRoot, std::filesystem::path databasePath)
  {
    return open(std::move(musicRoot), std::move(databasePath), Options{});
  }

  Result<MusicLibrary> MusicLibrary::open(std::filesystem::path musicRoot,
                                          std::filesystem::path databasePath,
                                          Options options,
                                          InitialLibraryCatalog* initialCatalog)
  {
    auto catalog = InitialLibraryCatalog::Unchecked;
    auto res = Impl::admit(AdmissionPurpose::Session, std::move(musicRoot), std::move(databasePath), options, catalog);

    if (initialCatalog != nullptr)
    {
      *initialCatalog = catalog;
    }

    if (!res)
    {
      return makeFailure(std::move(res.error()));
    }

    auto library = MusicLibrary{};
    library._implPtr = std::move(*res);
    return library;
  }

  Result<InitializationStatus> MusicLibrary::initialize(std::filesystem::path databasePath,
                                                        InitializationMode const mode,
                                                        InitializationOptions const options)
  {
    auto catalog = InitialLibraryCatalog::Unchecked;
    auto const storage = Options{
      .pinnedMapBytes = options.pinnedMapBytes,
      .flushCommits = options.flushCommits,
      .schemaPolicy = mode == InitializationMode::Preview ? LibrarySchemaPolicy::RequireExisting
                                                          : LibrarySchemaPolicy::InitializeIfEmpty,
    };
    auto res = Impl::admit(AdmissionPurpose::Initialization, {}, std::move(databasePath), storage, catalog);

    if (!res)
    {
      if (mode == InitializationMode::Preview && res.error().code == Error::Code::NotFound)
      {
        return InitializationStatus::WouldInitialize;
      }

      return makeFailure(std::move(res.error()));
    }

    return catalog == InitialLibraryCatalog::Empty ? InitializationStatus::Initialized
                                                   : InitializationStatus::AlreadyInitialized;
  }

  Result<std::unique_ptr<MusicLibrary::Impl>> MusicLibrary::Impl::admit(AdmissionPurpose const purpose,
                                                                        std::filesystem::path musicRoot,
                                                                        std::filesystem::path databasePath,
                                                                        Options const& options,
                                                                        InitialLibraryCatalog& initialCatalog)
  {
    try
    {
      detail::resetOpenValidationMetrics();
      auto locksRes = acquireAdmissionLocks(databasePath, options.schemaPolicy, purpose);

      if (!locksRes)
      {
        return makeFailure(std::move(locksRes.error()));
      }

      auto implRes =
        create(std::move(*locksRes), std::move(musicRoot), std::move(databasePath), options, initialCatalog);

      if (implRes || (options.schemaPolicy == LibrarySchemaPolicy::RequireExisting &&
                      initialCatalog == InitialLibraryCatalog::Empty))
      {
        return implRes;
      }

      return storageFailure(std::move(implRes.error()));
    }
    catch (lmdb::detail::TransactionFailure const& failure)
    {
      return storageFailure(failure.error());
    }
    catch (detail::LibraryException const& failure)
    {
      return storageFailure(failure.error());
    }
    catch (std::filesystem::filesystem_error const& ex)
    {
      return makeFailure(
        Error::Code::IoError, "Cannot access {}: {}", utility::quoteDiagnosticPath(ex.path1()), ex.code().message());
    }
  }

  ReadTransaction MusicLibrary::readTransaction() const
  {
    auto transactionRes = lmdb::ReadTransaction::begin(_implPtr->env);

    if (!transactionRes)
    {
      AO_FATAL("Failed to begin library read transaction: {}", transactionRes.error().message);
    }

    // A supported writer in another process may have appended dictionary ids
    // since open. Admit that snapshot's tail before exposing any Track views.
    _implPtr->dictionary.refresh(_implPtr->dictionary._database.reader(*transactionRes));
    auto headerRes = _implPtr->metadataStore.load(*transactionRes);
    AO_INVARIANT(headerRes, "Library metadata header failed after open validation: {}", headerRes.error().message);
    auto const revision = _implPtr->metadataStore.revision(*transactionRes);
    return ReadTransaction{std::move(*transactionRes), _implPtr->identity, *headerRes, revision};
  }

  WriteTransaction MusicLibrary::beginWriteTransaction(WriteTransaction::Options options,
                                                       std::shared_ptr<void const> writerSessionAnchorPtr)
  {
    auto transactionRes = WriteTransaction::begin(_implPtr->env,
                                                  _implPtr->tracks,
                                                  _implPtr->lists,
                                                  _implPtr->resources,
                                                  _implPtr->dictionary,
                                                  _implPtr->manifest,
                                                  _implPtr->metadataStore,
                                                  _implPtr->identity,
                                                  std::move(options),
                                                  std::move(writerSessionAnchorPtr));

    if (!transactionRes)
    {
      AO_FATAL("Failed to begin library write transaction: {}", transactionRes.error().message);
    }

    return std::move(*transactionRes);
  }

  std::uint64_t MusicLibrary::libraryRevision(ReadTransaction const& transaction) const
  {
    AO_EXPECTS(transaction._identity == &_implPtr->identity, "Read transaction belongs to a different MusicLibrary");
    return transaction._libraryRevision;
  }

  std::uint64_t MusicLibrary::libraryRevision(WriteTransaction const& transaction) const
  {
    return transaction.libraryRevision(_implPtr->identity);
  }

  std::uint64_t MusicLibrary::libraryRevision(LibraryWrite const& write) const
  {
    write._transaction->requireOperationActive();
    return write._transaction->libraryRevision(_implPtr->identity);
  }

  TrackStore const& MusicLibrary::tracks() const
  {
    return _implPtr->tracks;
  }

  ListStore const& MusicLibrary::lists() const
  {
    return _implPtr->lists;
  }

  ResourceStore const& MusicLibrary::resources() const
  {
    return _implPtr->resources;
  }

  DictionaryStore const& MusicLibrary::dictionary() const
  {
    return _implPtr->dictionary;
  }

  FileManifestStore const& MusicLibrary::manifest() const
  {
    return _implPtr->manifest;
  }

  MetadataHeader MusicLibrary::metadataHeader() const
  {
    return _implPtr->admittedHeader;
  }

  MetadataHeader MusicLibrary::metadataHeader(ReadTransaction const& transaction) const
  {
    AO_EXPECTS(transaction._identity == &_implPtr->identity, "Read transaction belongs to a different MusicLibrary");
    return transaction._metadataHeader;
  }

  MetadataHeader MusicLibrary::metadataHeader(WriteTransaction const& transaction) const
  {
    return transaction.metadataHeader(_implPtr->identity);
  }

  MetadataHeader MusicLibrary::metadataHeader(LibraryWrite const& write) const
  {
    write._transaction->requireOperationActive();
    return write._transaction->metadataHeader(_implPtr->identity);
  }

  std::filesystem::path const& MusicLibrary::rootPath() const
  {
    return _implPtr->musicRoot;
  }

  std::filesystem::path const& MusicLibrary::databasePath() const
  {
    return _implPtr->databasePath;
  }

  Result<> MusicLibrary::validateExportDestination(std::filesystem::path const& path) const
  {
    if (!utility::hasValidPathEncoding(path))
    {
      return makeFailure(Error::Code::IoError, "Invalid export path encoding");
    }

    auto const targetRes = utility::atomicReplacementPath(path);

    if (!targetRes)
    {
      return makeFailure(targetRes.error());
    }

    namespace fs = std::filesystem;
    auto const& target = *targetRes;
    auto parent = target;
    parent.remove_filename();

    try
    {
      if (!fs::is_directory(parent))
      {
        return makeFailure(Error::Code::IoError,
                           "Export directory does not exist: {}",
                           utility::quoteDiagnosticPath(utility::ordinaryFilePath(parent)));
      }

      // A relative storage link can resolve differently through a bind mount, and the first writer
      // can create its lock after this check. Protect the names without relying on their referents.
      auto const filename = utility::pathToUtf8(target.filename());
      auto const reserved = std::ranges::contains(kStorageFileNames, filename) ||
                            utility::isEqualIgnoringAsciiCase(filename, detail::WriterSessionLease::kFileName);

      if (reserved && fs::equivalent(parent, databasePath()))
      {
        return makeFailure(
          Error::Code::InvalidInput, "Reserved open library file name: {}", utility::quoteDiagnosticPath(path));
      }

      auto const typeRes = utility::inspectReferentType(target);

      if (!typeRes)
      {
        return makeFailure(
          typeRes.error(), "Cannot inspect {}: {}", utility::quoteDiagnosticPath(path), typeRes.error().message);
      }

      if (*typeRes == fs::file_type::not_found)
      {
        return {};
      }

      if (*typeRes == fs::file_type::directory)
      {
        return makeFailure(
          Error::Code::InvalidInput, "Export target is a directory: {}", utility::quoteDiagnosticPath(path));
      }

      for (auto const name : kStorageFileNames)
      {
        auto const file = databasePath() / utility::pathFromUtf8(name);

        if (name == detail::WriterSessionLease::kFileName && !fs::exists(file))
        {
          continue;
        }

        if (fs::equivalent(target, file))
        {
          return makeFailure(Error::Code::InvalidInput,
                             "Export target refers to an open library file: {}",
                             utility::quoteDiagnosticPath(path));
        }
      }

      return {};
    }
    catch (std::filesystem::filesystem_error const& ex)
    {
      auto const first = utility::quoteDiagnosticPath(utility::ordinaryFilePath(ex.path1()));

      if (!ex.path2().empty())
      {
        return makeFailure(Error::Code::IoError,
                           "Cannot compare {} and {}: {}",
                           first,
                           utility::quoteDiagnosticPath(utility::ordinaryFilePath(ex.path2())),
                           ex.code().message());
      }

      return makeFailure(Error::Code::IoError, "Cannot inspect {}: {}", first, ex.code().message());
    }
  }

  MusicLibrary::StorageCapacity MusicLibrary::storageCapacity() const
  {
    auto const capacity = _implPtr->env.capacity();
    std::uint64_t diskBytes = 0;

    for (auto const name : kStorageFileNames)
    {
      diskBytes += utility::allocatedFileBytes(databasePath() / utility::pathFromUtf8(name));
    }

    return StorageCapacity{
      .mapBytes = capacity.mapBytes,
      .highWaterBytes = capacity.highWaterBytes,
      .diskBytes = diskBytes,
    };
  }
} // namespace ao::library
