// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/library/PlayStatsLayout.h>

#include <ao/utility/ByteView.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace ao::library::test
{
  namespace
  {
    using Instant = std::chrono::sys_time<std::chrono::milliseconds>;

    constexpr auto kPlayed =
      PlayStats{.playCount = 3, .lastPlayedTime = Instant{std::chrono::milliseconds{1'700'000'000'000}}};
  } // namespace

  TEST_CASE("PlayStatsLayout - splits the instant into halves at fixed offsets")
  {
    auto const stats =
      PlayStats{.playCount = 7, .lastPlayedTime = Instant{std::chrono::milliseconds{0x0000'0001'0000'0002}}};
    auto const record = makePlayStatsRecord(stats);

    CHECK(record.playCount == 7);
    CHECK(record.lastPlayedTimeLo == 2);
    CHECK(record.lastPlayedTimeHi == 1);
    CHECK(parsePlayStatsRecord(utility::bytes::view(record)) == stats);
  }

  TEST_CASE("PlayStatsLayout - parsing admits only stored-row values of the exact size")
  {
    auto const valid = makePlayStatsRecord(kPlayed);
    auto const bytes = utility::bytes::view(valid);

    CHECK(parsePlayStatsRecord(bytes) == kPlayed);
    CHECK_FALSE(parsePlayStatsRecord(bytes.first(kPlayStatsRecordSize - 1)));

    auto longer = std::array<std::byte, kPlayStatsRecordSize + 1>{};
    std::ranges::copy(bytes, longer.begin());
    CHECK_FALSE(parsePlayStatsRecord(longer));

    auto zeroCount = valid;
    zeroCount.playCount = 0;
    CHECK_FALSE(parsePlayStatsRecord(utility::bytes::view(zeroCount)));

    auto epoch = valid;
    epoch.lastPlayedTimeLo = 0;
    epoch.lastPlayedTimeHi = 0;
    CHECK_FALSE(parsePlayStatsRecord(utility::bytes::view(epoch)));

    // The high bit makes the signed instant negative, which is before the epoch.
    auto beforeEpoch = valid;
    beforeEpoch.lastPlayedTimeHi = 0x8000'0000U;
    CHECK_FALSE(parsePlayStatsRecord(utility::bytes::view(beforeEpoch)));

    auto const widest =
      PlayStats{.playCount = std::numeric_limits<std::uint32_t>::max(), .lastPlayedTime = Instant::max()};
    CHECK(parsePlayStatsRecord(utility::bytes::view(makePlayStatsRecord(widest))) == widest);
  }
} // namespace ao::library::test
