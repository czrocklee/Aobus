// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/testing/PhysicalStoreTestSupport.h"

#include "library/FileManifestValidation.h"
#include "library/PhysicalStoreAccess.h"
#include "library/TrackWrite.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListStore.h>
#include <ao/library/ResourceStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackStore.h>
#include <ao/library/WriteTransaction.h>

#include <cstddef>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::library::detail
{
  bool PhysicalStoreAccess::tryOverwriteManifestRecordForTest(FileManifestStore const& store,
                                                              WriteTransaction& transaction,
                                                              std::string_view uri,
                                                              std::span<std::byte const> bytes)
  {
    auto const key = PaddedFileManifestKey{uri};
    auto writer = store._db.writer(transaction.native(*store._identity));
    auto const optRecord = writer.get(key.bytes());
    return optRecord && optRecord->size() == bytes.size() && writer.update(key.bytes(), bytes);
  }

  bool PhysicalStoreAccess::tryCorruptManifestKeyPaddingForTest(FileManifestStore const& store,
                                                                WriteTransaction& transaction,
                                                                std::string_view uri)
  {
    auto const key = PaddedFileManifestKey{uri};
    auto const bytes = key.bytes();
    auto writer = store._db.writer(transaction.native(*store._identity));
    auto const optRecord = writer.get(bytes);

    if (!optRecord || bytes.size() < uri.size() + 2)
    {
      return false;
    }

    auto corruptKey = std::vector<std::byte>{bytes.begin(), bytes.end()};
    corruptKey.back() = std::byte{1};
    auto const payload = std::vector<std::byte>{optRecord->begin(), optRecord->end()};
    return writer.tryDelete(bytes) && writer.create(corruptKey, payload);
  }
} // namespace ao::library::detail

namespace ao::library::test
{
  ListStore::Writer physicalWriter(ListStore const& store, LibraryWrite& write)
  {
    return detail::PhysicalStoreAccess::writer(store, write);
  }

  DictionaryStore::Writer& physicalDictionary(WriteTransaction& transaction)
  {
    return detail::PhysicalStoreAccess::dictionary(transaction);
  }

  DictionaryStore::Writer& physicalDictionary(LibraryWrite& write)
  {
    return detail::PhysicalStoreAccess::dictionary(write);
  }

  Result<std::pair<std::vector<std::byte>, std::vector<std::byte>>>
  physicalSerializeTrack(TrackBuilder const& builder, WriteTransaction& transaction, ResourceStore const& resources)
  {
    return detail::PhysicalStoreAccess::prepareTrack(builder, transaction, resources)
      .transform(
        [](auto const& prepared)
        {
          auto const& [hot, cold] = prepared;
          return std::pair{serializedBytes(hot), serializedBytes(cold)};
        });
  }

  Result<std::vector<std::byte>> physicalSerializeHotTrack(TrackBuilder const& builder, WriteTransaction& transaction)
  {
    return detail::PhysicalStoreAccess::prepareHotTrack(builder, transaction)
      .transform(serializedBytes<TrackBuilder::PreparedHot>);
  }

  Result<std::vector<std::byte>> physicalSerializeColdTrack(TrackBuilder const& builder,
                                                            WriteTransaction& transaction,
                                                            ResourceStore const& resources)
  {
    return detail::PhysicalStoreAccess::prepareColdTrack(builder, transaction, resources)
      .transform(serializedBytes<TrackBuilder::PreparedCold>);
  }

  bool tryRemoveColdTrackRecord(TrackStore const& store, WriteTransaction& transaction, TrackId const id)
  {
    return detail::PhysicalStoreAccess::tryRemoveColdTrackRecordForTest(store, transaction, id);
  }

  bool tryReplaceColdTrackRecord(TrackStore const& store,
                                 WriteTransaction& transaction,
                                 TrackId id,
                                 TrackBuilder const& builder,
                                 ResourceStore const& resources)
  {
    auto writer = detail::PhysicalStoreAccess::writer(store, transaction);
    auto const preparedRes = detail::PhysicalStoreAccess::prepareColdTrack(builder, transaction, resources);
    return preparedRes && updatePreparedColdTrackRecord(writer, id, *preparedRes);
  }

  bool tryRemoveManifestRecord(FileManifestStore const& store, WriteTransaction& transaction, std::string_view uri)
  {
    return detail::PhysicalStoreAccess::writer(store, transaction).tryRemove(uri);
  }
} // namespace ao::library::test
