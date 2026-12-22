// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/test/detail/AlacPacketDecoderFuzzEntry.h"
#include "testing/TestFixtureSupport.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <vector>

namespace ao::audio::test
{
  TEST_CASE("AlacPacketDecoderFuzzEntry - every seed replays through the fuzz entry")
  {
    auto const* const seedList = std::getenv("AOBUS_ALAC_FUZZ_SEEDS");
    REQUIRE(seedList != nullptr);
    auto const seeds = ao::test::resolveBazelRlocationPaths(std::string_view{seedList});
    REQUIRE_FALSE(seeds.empty());

    for (auto const& seed : seeds)
    {
      CAPTURE(seed.string());
      REQUIRE(std::filesystem::is_regular_file(seed));
      auto const content = ao::test::readFile(seed);
      REQUIRE(content.size() >= 24U);
      auto const bytes = std::vector<std::uint8_t>(content.begin(), content.end());

      CHECK(LLVMFuzzerTestOneInput(bytes.data(), bytes.size()) == 0);
    }
  }
} // namespace ao::audio::test
