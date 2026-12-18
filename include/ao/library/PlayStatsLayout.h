// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>

namespace ao::library
{
  /**
   * How often and how recently one Track has been played.
   *
   * A stored value always has `playCount >= 1` and `lastPlayedTime` after the
   * Unix epoch: a never-played Track has no row at all, so neither field has a
   * "none" value to spell.
   */
  struct PlayStats final
  {
    std::uint32_t playCount = 0;
    std::chrono::sys_time<std::chrono::milliseconds> lastPlayedTime{};

    bool operator==(PlayStats const&) const = default;
  };

  /** Whether @p stats satisfies the stored-row rules above. */
  constexpr bool isStorablePlayStats(PlayStats const& stats) noexcept
  {
    return stats.playCount >= 1 && stats.lastPlayedTime.time_since_epoch().count() >= 1;
  }

  /**
   * PlayStatsRecord - the persisted `play_stats` row, keyed by `TrackId`.
   *
   * The 64-bit instant is split into 32-bit halves, as `FileManifestHeader`
   * stores its 64-bit fields, so the row is 12 bytes with 4-byte alignment and
   * no padding.
   */
  struct PlayStatsRecord final
  {
    std::uint32_t playCount{};
    std::uint32_t lastPlayedTimeLo{};
    std::uint32_t lastPlayedTimeHi{};
  };

  constexpr std::size_t kPlayStatsRecordSize = 12;
  constexpr std::size_t kPlayStatsRecordAlignment = 4;

  static_assert(sizeof(PlayStatsRecord) == kPlayStatsRecordSize, "PlayStatsRecord must be exactly 12 bytes");
  static_assert(alignof(PlayStatsRecord) == kPlayStatsRecordAlignment, "PlayStatsRecord must have 4-byte alignment");
  static_assert(std::is_trivially_copyable_v<PlayStatsRecord>, "PlayStatsRecord must be trivially copyable");
  static_assert(std::is_standard_layout_v<PlayStatsRecord>, "PlayStatsRecord must have standard layout");
  static_assert(std::has_unique_object_representations_v<PlayStatsRecord>, "PlayStatsRecord must have no padding");
  static_assert(offsetof(PlayStatsRecord, playCount) == 0);
  static_assert(offsetof(PlayStatsRecord, lastPlayedTimeLo) ==
                offsetof(PlayStatsRecord, playCount) + sizeof(PlayStatsRecord::playCount));
  static_assert(offsetof(PlayStatsRecord, lastPlayedTimeHi) ==
                offsetof(PlayStatsRecord, lastPlayedTimeLo) + sizeof(PlayStatsRecord::lastPlayedTimeLo));

  PlayStatsRecord makePlayStatsRecord(PlayStats const& stats) noexcept;

  /** The stored value, or nullopt for a row of the wrong size or one that breaks the stored-row rules. */
  std::optional<PlayStats> parsePlayStatsRecord(std::span<std::byte const> row) noexcept;
} // namespace ao::library
