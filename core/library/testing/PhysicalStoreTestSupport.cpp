// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/testing/PhysicalStoreTestSupport.h"

#include "library/PhysicalStoreAccess.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListStore.h>
#include <ao/library/ResourceStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackStore.h>
#include <ao/library/WriteTransaction.h>

#include <cstddef>
#include <utility>
#include <vector>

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
    return detail::PhysicalStoreAccess::serializeTrack(builder, transaction, resources);
  }

  Result<std::vector<std::byte>> physicalSerializeHotTrack(TrackBuilder const& builder, WriteTransaction& transaction)
  {
    return detail::PhysicalStoreAccess::serializeHotTrack(builder, transaction);
  }

  Result<std::vector<std::byte>> physicalSerializeColdTrack(TrackBuilder const& builder,
                                                            WriteTransaction& transaction,
                                                            ResourceStore const& resources)
  {
    return detail::PhysicalStoreAccess::serializeColdTrack(builder, transaction, resources);
  }

  bool tryRemoveColdTrackRecord(TrackStore const& store, WriteTransaction& transaction, TrackId const id)
  {
    return detail::PhysicalStoreAccess::tryRemoveColdTrackRecordForTest(store, transaction, id);
  }
} // namespace ao::library::test
