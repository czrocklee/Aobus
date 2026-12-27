// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/ListStore.h>

#include <cstddef>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::library
{
  class FileManifestStore;
  class LibraryWrite;
  class ResourceStore;
  class TrackBuilder;
  class TrackStore;
  class WriteTransaction;
}

namespace ao::library::test
{
  ListStore::Writer physicalWriter(ListStore const& store, LibraryWrite& write);
  DictionaryStore::Writer& physicalDictionary(WriteTransaction& transaction);
  DictionaryStore::Writer& physicalDictionary(LibraryWrite& write);

  template<typename Prepared>
  std::vector<std::byte> serializedBytes(Prepared const& prepared)
  {
    auto bytes = std::vector<std::byte>(prepared.size());
    prepared.writeTo(bytes);
    return bytes;
  }

  Result<std::pair<std::vector<std::byte>, std::vector<std::byte>>>
  physicalSerializeTrack(TrackBuilder const& builder, WriteTransaction& transaction, ResourceStore const& resources);
  Result<std::vector<std::byte>> physicalSerializeHotTrack(TrackBuilder const& builder, WriteTransaction& transaction);
  Result<std::vector<std::byte>> physicalSerializeColdTrack(TrackBuilder const& builder,
                                                            WriteTransaction& transaction,
                                                            ResourceStore const& resources);
  bool tryRemoveColdTrackRecord(TrackStore const& store, WriteTransaction& transaction, TrackId id);
  bool tryReplaceColdTrackRecord(TrackStore const& store,
                                 WriteTransaction& transaction,
                                 TrackId id,
                                 TrackBuilder const& builder,
                                 ResourceStore const& resources);
  bool tryRemoveManifestRecord(FileManifestStore const& store, WriteTransaction& transaction, std::string_view uri);
} // namespace ao::library::test
