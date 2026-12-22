// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/library/Credits.h>
#include <ao/library/TrackLayout.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackFieldValue.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ao::rt
{
  enum class SelectionKind : std::uint8_t
  {
    None,
    Single,
    Multiple,
  };

  // One field read across a selection: a value when every track agrees, or the
  // mixed flag when they do not.
  template<typename T>
  struct AggregateValue final
  {
    std::optional<T> optValue{};
    bool mixed = false;
  };

  struct CustomMetadataItem final
  {
    std::string key{};
    AggregateValue<std::string> value{};
    bool presentOnAll = false;
    bool presentOnAny = false;
  };

  struct TrackDetailSnapshot final
  {
    SelectionKind selectionKind = SelectionKind::None;
    std::uint64_t libraryRevision = 0;
    std::vector<TrackId> trackIds{};

    ResourceId singleCoverArtId{kInvalidResourceId};
    // Only a single loaded Track has a segment; multi-selection never invents a range.
    std::optional<library::TrackSegment> optSegment{};
    std::array<AggregateValue<TrackFieldRawValue>, kTrackFieldCount> fields{};
    // Complete owning sections compare names, roles, order and multiplicity.
    // Empty is a common value; absent means no track was loaded. Section
    // position supplies the kind, and every contained entry agrees with it.
    std::array<AggregateValue<std::vector<library::Credit>>, library::kCreditKindCount> credits{};
    std::vector<CustomMetadataItem> customMetadata{};
    std::vector<DictionaryId> commonTagIds{};
  };
} // namespace ao::rt
