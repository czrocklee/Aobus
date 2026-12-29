// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/MetadataStore.h"

#include "lmdb/detail/TransactionFailure.h"
#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/library/MetadataLayout.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Transaction.h>
#include <ao/utility/ByteView.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace ao::library
{
  Result<MetadataHeader> MetadataStore::load(lmdb::ReadTransaction const& transaction) const
  {
    auto const reader = _database.reader(transaction);
    auto const optBytes = reader.get(kMetadataHeaderRecordId);

    if (!optBytes)
    {
      return makeFailure(Error::Code::NotFound, "Library metadata header was not found");
    }

    if (optBytes->size() != sizeof(MetadataHeader))
    {
      return makeFailure(Error::Code::CorruptData,
                         "Invalid library metadata header size {} (expected {})",
                         optBytes->size(),
                         sizeof(MetadataHeader));
    }

    auto header = MetadataHeader{};
    std::memcpy(&header, optBytes->data(), sizeof(header));

    if (header.magic != kMetadataMagic || header.libraryVersion != kLibraryVersion || header.flags != 0 ||
        header.reserved != 0 || isNilLibraryId(header.libraryId))
    {
      return makeFailure(Error::Code::CorruptData, "Library metadata header changed after open validation");
    }

    return header;
  }

  std::uint64_t MetadataStore::revision(lmdb::ReadTransaction const& transaction) const
  {
    auto const optBytes = _database.reader(transaction).get(kLibraryRevisionRecordId);

    if (!optBytes)
    {
      return 0;
    }

    AO_INVARIANT(
      optBytes->size() == sizeof(std::uint64_t), "Library revision record size changed after open validation");

    std::uint64_t value = 0;
    std::memcpy(&value, optBytes->data(), sizeof(value));
    AO_INVARIANT(value != 0 && value != std::numeric_limits<std::uint64_t>::max(),
                 "Library revision record contains a reserved value after open validation");
    return value;
  }

  void MetadataStore::persistRevision(lmdb::WriteTransaction& transaction,
                                      std::uint64_t const candidateRevision,
                                      std::uint64_t const previousRevision) const
  {
    AO_INVARIANT(candidateRevision != 0 && candidateRevision != std::numeric_limits<std::uint64_t>::max(),
                 "Candidate library revision is reserved");
    AO_INVARIANT(candidateRevision == previousRevision + 1U, "Candidate library revision is not the exact successor");

    auto writer = _database.writer(transaction);
    auto res = previousRevision == 0 ? writer.create(kLibraryRevisionRecordId, utility::bytes::view(candidateRevision))
                                     : writer.update(kLibraryRevisionRecordId, utility::bytes::view(candidateRevision));

    if (!res)
    {
      lmdb::detail::throwTransactionFailure(std::move(res.error()));
    }
  }

  IdSpace MetadataStore::idSpace(lmdb::ReadTransaction const& transaction) const
  {
    auto const optBytes = _database.reader(transaction).get(kIdSpaceRecordId);
    AO_INVARIANT(
      optBytes && optBytes->size() == sizeof(IdSpace), "Library id space record changed after open validation");

    auto value = IdSpace{};
    std::memcpy(&value, optBytes->data(), sizeof(value));
    return value;
  }

  void MetadataStore::persistIdSpace(lmdb::WriteTransaction& transaction, IdSpace const& idSpace) const
  {
    if (auto res = _database.writer(transaction).update(kIdSpaceRecordId, utility::bytes::view(idSpace)); !res)
    {
      lmdb::detail::throwTransactionFailure(std::move(res.error()));
    }
  }
} // namespace ao::library
