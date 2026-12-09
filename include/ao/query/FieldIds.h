// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <cstdint>

namespace ao::query
{
  /**
   * Values are the internal query bytecode field ids. Presentation order comes
   * from the field catalog, but keep the enum grouped by query domain so
   * white-box tests and hand-built plans stay readable. Query bytecode is
   * runtime-only and not persisted; saved Lists store expression text and
   * recompile it when evaluated, so these ids are safe to reorder between
   * builds when the in-memory engine contract changes. Slot 8 is intentionally
   * left unused.
   */
  enum class Field : std::uint8_t
  {
    Title = 0,
    Uri = 1,

    Duration = 2,
    Bitrate = 3,
    SampleRate = 4,
    Channels = 5,
    BitDepth = 6,
    Codec = 7,

    ArtistId = 9,
    AlbumId = 10,
    GenreId = 11,
    AlbumArtistId = 12,
    ComposerId = 13,
    CoverArtId = 14,
    WorkId = 15,

    Year = 16,
    TrackNumber = 17,
    TrackTotal = 18,
    DiscNumber = 19,
    DiscTotal = 20,

    TagBloom = 21,
    TagCount = 22,
    Tag = 23,

    Custom = 24,

    MovementId = 25,
    MovementNumber = 26,
    MovementTotal = 27,
    // Member selectors, not scalar dictionary IDs.
    Conductor = 28,
    Ensemble = 29,
    Soloist = 30,

    RecordingDate = 31,
    Performer = 32,
    Credit = 33,
  };

  enum class AccessProfile : std::uint8_t
  {
    NoTrackData = 0,
    HotOnly = 1,
    ColdOnly = 2,
    HotAndCold = 3,
  };
} // namespace ao::query
