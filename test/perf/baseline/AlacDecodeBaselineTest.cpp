// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/AlacDecoderSession.h"
#include "test/perf/baseline/PerformanceAllocation.h"
#include "test/perf/baseline/PerformanceInputs.h"
#include "test/perf/report/PerformanceReport.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    using audio::AlacDecoderSession;

    struct AlacFixture final
    {
      std::string_view name;
      std::uint64_t frames = 0;
    };

    // Reference-encoder streams of a music-like signal at frame length 4096,
    // native output only.
    constexpr auto kFixtures = std::to_array<AlacFixture>({
      {.name = "music-16-stereo", .frames = 176400},
      {.name = "music-24-stereo", .frames = 88200},
      {.name = "music-24-6ch", .frames = 44100},
    });

    std::filesystem::path fixturePath(std::string_view name)
    {
      return performanceInputPath(std::format("test/data/audio/alac/perf/{}.m4a", name));
    }

    // Returns null on failure, so a timed operation can open a session without
    // running an assertion.
    std::unique_ptr<AlacDecoderSession> tryOpenSession(std::filesystem::path const& path)
    {
      auto sessionRes = AlacDecoderSession::open(path, std::nullopt);
      return sessionRes ? std::move(*sessionRes) : nullptr;
    }

    std::unique_ptr<AlacDecoderSession> openSession(std::filesystem::path const& path)
    {
      auto sessionPtr = tryOpenSession(path);
      REQUIRE(sessionPtr != nullptr);
      return sessionPtr;
    }

    // Returns the decoded frame count, or nothing when a read fails.
    std::optional<std::uint64_t> decodeAll(AlacDecoderSession& session)
    {
      std::uint64_t frames = 0;

      while (true)
      {
        auto const blockRes = session.readNextBlock();

        if (!blockRes)
        {
          return std::nullopt;
        }

        frames += blockRes->frames;

        if (blockRes->endOfStream)
        {
          return frames;
        }
      }
    }

    // Timings are sampled with counting disabled; one extra operation records
    // the C++ allocations of the operation alone.
    template<typename Prepare, typename Operation, typename Validate>
    void measure(std::vector<Measurement>& measurements,
                 Measurement measurement,
                 std::size_t const warmups,
                 std::size_t const samples,
                 Prepare prepare,
                 Operation operation,
                 Validate validate)
    {
      auto elapsed = std::vector<std::int64_t>{};
      elapsed.reserve(samples);

      for (std::size_t run = 0; run < warmups + samples; ++run)
      {
        prepare();
        auto const start = std::chrono::steady_clock::now();
        operation();
        auto const duration =
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
        validate();

        if (run >= warmups)
        {
          elapsed.push_back(duration);
        }
      }

      prepare();
      auto allocationScope = AllocationSampleScope{};
      operation();
      auto const allocation = allocationScope.finish();
      validate();
      measurement.optAllocationMetric = Measurement::AllocationMetric{
        .scope = "one-extra-operation/replaced-cxx-new-only/no-malloc-calloc-native-mmap-rss",
        .calls = allocation.calls,
        .requestedBytes = allocation.requestedBytes,
      };
      setPercentiles(measurement, elapsed);
      measurements.push_back(std::move(measurement));
    }
  } // namespace

  TEST_CASE("AlacDecodeBaseline - native session open, first decode, and decode after rewind")
  {
    auto const samples = configuredCount("AOBUS_PERF_SAMPLES", 20, 1);
    auto const warmups = configuredCount("AOBUS_PERF_WARMUPS", 1, 0);
    auto measurements = std::vector<Measurement>{};

    for (auto const& fixture : kFixtures)
    {
      CAPTURE(fixture.name);
      auto const path = fixturePath(fixture.name);
      auto const dataset = std::format("alac-perf-v1/{}/frames={}", fixture.name, fixture.frames);
      auto sessionPtr = std::unique_ptr<AlacDecoderSession>{};
      auto optDecodedFrames = std::optional<std::uint64_t>{};

      measure(
        measurements,
        {.capability = "alac-decode", .scenario = "open-session", .dataset = dataset, .inputCount = fixture.frames},
        warmups,
        samples,
        [&] { sessionPtr.reset(); },
        [&] { sessionPtr = tryOpenSession(path); },
        [&] { REQUIRE(sessionPtr != nullptr); });

      measure(
        measurements,
        {
          .capability = "alac-decode",
          .scenario = "decode-fresh-session",
          .dataset = dataset,
          .inputCount = fixture.frames,
        },
        warmups,
        samples,
        [&] { sessionPtr = openSession(path); },
        [&] { optDecodedFrames = decodeAll(*sessionPtr); },
        [&] { REQUIRE(optDecodedFrames == fixture.frames); });

      measure(
        measurements,
        {
          .capability = "alac-decode",
          .scenario = "decode-after-rewind",
          .dataset = dataset,
          .inputCount = fixture.frames,
        },
        warmups,
        samples,
        [&] { REQUIRE(sessionPtr->seek(std::chrono::milliseconds{0})); },
        [&] { optDecodedFrames = decodeAll(*sessionPtr); },
        [&] { REQUIRE(optDecodedFrames == fixture.frames); });
    }

    REQUIRE(measurements.size() == 9);
    writeReport(measurements, warmups, samples);
  }
} // namespace ao::rt::test
