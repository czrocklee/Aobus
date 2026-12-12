// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/library/PlayStatsLayout.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace ao::library
{
  PlayStatsRecord makePlayStatsRecord(PlayStats const& stats) noexcept
  {
    auto const instant = static_cast<std::uint64_t>(stats.lastPlayedTime.time_since_epoch().count());
    return PlayStatsRecord{
      .playCount = stats.playCount,
      .lastPlayedTimeLo = static_cast<std::uint32_t>(instant),
      .lastPlayedTimeHi = static_cast<std::uint32_t>(instant >> 32U),
    };
  }

  std::optional<PlayStats> parsePlayStatsRecord(std::span<std::byte const> const row) noexcept
  {
    if (row.size() != sizeof(PlayStatsRecord))
    {
      return std::nullopt;
    }

    auto record = PlayStatsRecord{};
    std::memcpy(&record, row.data(), sizeof(record));
    auto const instant = (static_cast<std::uint64_t>(record.lastPlayedTimeHi) << 32U) | record.lastPlayedTimeLo;
    auto const stats = PlayStats{
      .playCount = record.playCount,
      .lastPlayedTime =
        std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{static_cast<std::int64_t>(instant)}},
    };

    if (!isStorablePlayStats(stats))
    {
      return std::nullopt;
    }

    return stats;
  }
} // namespace ao::library
