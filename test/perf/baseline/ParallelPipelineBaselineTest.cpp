// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors
//
// Serial versus runtime-partitioned projection rebuilds, projection re-sorts,
// and smart-list membership scans. Synthetic measurement with no
// machine-dependent pass/fail thresholds; each policy's result is checked
// against the serial result.

#include "runtime/RuntimeOperationProbe.h"
#include "runtime/source/SmartListEvaluator.h"
#include "runtime/source/SmartListSource.h"
#include "test/TestFixtureSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include "test/perf/report/PerformanceReport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "test/runtime/source/TrackSourceTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/ChunkRunner.h>
#include <ao/async/Runtime.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    constexpr std::size_t kDefaultSamples = 7;
    constexpr std::size_t kDefaultWarmups = 1;
    // Small enough for the serial-only regime, around both partition
    // thresholds, and at a large-library scale.
    constexpr auto kTrackCounts = std::to_array<std::size_t>({1'024, 4'096, 8'192, 32'768, 100'000});
    // Bounded on the caller plus three workers, like a four-core machine.
    constexpr std::size_t kSmallPoolWorkers = 3;

    // Comparison-heavy predicate: every instruction runs for every track.
    constexpr std::string_view kHeavyPredicate =
      "$year >= 1990 && $year <= 2024 && $trackNumber >= 1 && $trackNumber <= 20 && "
      "$discNumber >= 1 && @duration >= 1m && $title ~ 'Track' && $artist ~ 'Artist' && "
      "$genre ~ 'Genre' && $album ~ 'Album'";
    // Selective caseless substring search over two text fields.
    constexpr std::string_view kSubstringPredicate = "$title ~ '0042' or $artist ~ 'artist 0042'";

    struct ParallelBench final
    {
      static constexpr std::uint64_t kPinnedMapBytes = std::uint64_t{2} * 1024 * 1024 * 1024;

      ao::test::TempDir tempDir;
      library::MusicLibrary musicLibrary{ao::test::requireValue(
        library::MusicLibrary::open(tempDir.path(),
                                    tempDir.path(),
                                    library::MusicLibrary::Options{.pinnedMapBytes = kPinnedMapBytes}))};
      std::vector<TrackId> ids;
    };

    void populate(ParallelBench& bench, std::size_t const trackCount)
    {
      bench.ids.reserve(trackCount);
      auto transaction = library::test::writeTransaction(bench.musicLibrary);
      auto const populateRes = transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          for (std::size_t index = 0; index < trackCount; ++index)
          {
            auto const spec = library::test::TrackSpec{
              .title = index % 5 == 0 ? std::format("The Track {:06d}", index) : std::format("Track {:06d}", index),
              .artist = std::format("Artist {:04d}", index % ((trackCount / 50) + 1)),
              .album = std::format("Album {:04d}", index % ((trackCount / 12) + 1)),
              .albumArtist = std::format("Artist {:04d}", index % ((trackCount / 50) + 1)),
              .genre = std::format("Genre {:02d}", index % 20),
              .uri = std::format(".aobus-test/parallel-{}.flac", index),
              .year = static_cast<std::uint16_t>(1990 + (index % 35)),
              .discNumber = static_cast<std::uint16_t>(1 + (index % 3)),
              .trackNumber = static_cast<std::uint16_t>(1 + (index % 20)),
              .duration = std::chrono::minutes{3} + std::chrono::seconds{static_cast<std::int64_t>(index % 240)},
            };
            bench.ids.push_back(library::test::addTrack(bench.musicLibrary, write, spec));
          }

          return {};
        });
      REQUIRE(populateRes);
      REQUIRE(transaction.commit());
    }

    struct Policy final
    {
      std::string name;
      async::ChunkRunner runner{};
    };

    // Times run() alone; setup() and verify() stay outside the timed region.
    template<typename Setup, typename Run, typename Verify>
    std::vector<std::int64_t> sample(std::size_t const warmups,
                                     std::size_t const samples,
                                     Setup const& setup,
                                     Run const& run,
                                     Verify const& verify)
    {
      auto elapsed = std::vector<std::int64_t>{};
      elapsed.reserve(samples);

      for (std::size_t iteration = 0; iteration < warmups + samples; ++iteration)
      {
        auto state = setup();
        auto const start = std::chrono::steady_clock::now();
        run(*state);
        auto const end = std::chrono::steady_clock::now();
        verify(*state);

        if (iteration >= warmups)
        {
          elapsed.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
        }
      }

      return elapsed;
    }

    void reportPartitioning(std::string_view const dataset,
                            std::string_view const capability,
                            std::string_view const scenario,
                            Policy const& policy,
                            bool const partitioned)
    {
      std::println(
        "  {} {} {} {}: {}", dataset, capability, scenario, policy.name, partitioned ? "partitioned" : "serial path");
    }

    std::vector<TrackId> projectionOrder(TrackListProjection const& projection)
    {
      auto order = std::vector<TrackId>{};
      order.reserve(projection.size());

      for (std::size_t index = 0; index < projection.size(); ++index)
      {
        order.push_back(projection.trackIdAt(index));
      }

      return order;
    }

    struct SmartListRun final
    {
      std::unique_ptr<SmartListEvaluator> evaluatorPtr;
      std::unique_ptr<SmartListSource> sourcePtr;
    };
  } // namespace

  TEST_CASE("PerformanceReview - partitioned projection rebuild and smart-list scan")
  {
    auto const samples = configuredCount("AOBUS_PERF_SAMPLES", kDefaultSamples, 1);
    auto const warmups = configuredCount("AOBUS_PERF_WARMUPS", kDefaultWarmups, 0);
    auto executor = InlineExecutor{};
    // The production runtime default: one worker per hardware thread.
    auto fullRuntime = async::Runtime{executor};
    auto smallRuntime = async::Runtime{executor, kSmallPoolWorkers};
    auto const fullThreads = std::max(1U, std::thread::hardware_concurrency());
    auto policies = std::vector{
      Policy{.name = "serial", .runner = {}},
      Policy{.name = std::format("runtime-{}w", fullThreads), .runner = fullRuntime.chunkRunner()},
    };

    if (fullThreads != kSmallPoolWorkers)
    {
      policies.push_back(
        Policy{.name = std::format("runtime-{}w", kSmallPoolWorkers), .runner = smallRuntime.chunkRunner()});
    }

    auto measurements = std::vector<Measurement>{};

    for (auto const trackCount : kTrackCounts)
    {
      auto bench = ParallelBench{};
      populate(bench, trackCount);
      auto const dataset = std::format("synthetic-{}", trackCount);
      auto const sourcePtr = std::make_shared<MutableTrackSource>();
      sourcePtr->setInitial(bench.ids);

      // Source order needs no sort keys or headings, the least work per row to
      // spread over chunks.
      for (auto const& [scenario, spec] : std::to_array<std::pair<std::string_view, TrackPresentationSpec>>({
             {"albums-preset", builtinTrackPresentationPreset(BuiltinPreset::Albums).spec},
             {"songs-preset", builtinTrackPresentationPreset(BuiltinPreset::Songs).spec},
             {"source-order", TrackPresentationSpec{}},
           }))
      {
        auto const expectedOrder = projectionOrder(
          TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, bench.musicLibrary, spec, nullptr, {}});

        for (auto const& policy : policies)
        {
          std::uint64_t parallelRebuilds = 0;
          auto elapsed = sample(
            warmups,
            samples,
            [] { return std::make_unique<std::optional<TrackListProjection>>(); },
            [&](std::optional<TrackListProjection>& projection)
            {
              projection.emplace(
                ViewId{1}, TrackSourceLease{sourcePtr}, bench.musicLibrary, spec, nullptr, policy.runner);
            },
            [&](std::optional<TrackListProjection> const& projection)
            {
              parallelRebuilds =
                ::ao::rt::detail::RuntimeOperationProbe::counts(*projection).parallelProjectionRebuilds;
              REQUIRE(projectionOrder(*projection) == expectedOrder);
            });

          REQUIRE((policy.runner.isParallel() || parallelRebuilds == 0));
          reportPartitioning(dataset, "projection-construct", scenario, policy, parallelRebuilds > 0);
          auto measurement = Measurement{.capability = "projection-construct",
                                         .optPolicy = policy.name,
                                         .scenario = std::string{scenario},
                                         .dataset = dataset,
                                         .inputCount = trackCount};
          setPercentiles(measurement, elapsed);
          measurements.push_back(std::move(measurement));
        }

        if (spec.sortBy.empty())
        {
          continue;
        }

        // Reversing every term, or giving them a new precedence, keeps the sort
        // fields, so setPresentation() re-sorts the entries the projection has
        // instead of rebuilding them. Reversed chunks merge without
        // interleaving; a new primary key interleaves every chunk.
        auto reversedSpec = spec;

        for (auto& term : reversedSpec.sortBy)
        {
          term.ascending = !term.ascending;
        }

        auto reprioritizedSpec = spec;
        std::ranges::rotate(reprioritizedSpec.sortBy, std::next(reprioritizedSpec.sortBy.begin()));

        for (auto const& [capability, resortSpec] :
             {std::pair{std::string_view{"projection-resort"}, reversedSpec},
              std::pair{std::string_view{"projection-reprioritize"}, reprioritizedSpec}})
        {
          auto const expectedResortOrder = projectionOrder(
            TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, bench.musicLibrary, resortSpec, nullptr, {}});
          REQUIRE(expectedResortOrder != expectedOrder);

          for (auto const& policy : policies)
          {
            auto elapsed = sample(
              warmups,
              samples,
              [&]
              {
                return std::make_unique<TrackListProjection>(
                  ViewId{1}, TrackSourceLease{sourcePtr}, bench.musicLibrary, spec, nullptr, policy.runner);
              },
              [&](TrackListProjection& projection) { projection.setPresentation(resortSpec); },
              [&](TrackListProjection const& projection)
              {
                REQUIRE(::ao::rt::detail::RuntimeOperationProbe::counts(projection).fullProjectionRebuilds == 1);
                REQUIRE(projectionOrder(projection) == expectedResortOrder);
              });

            auto measurement = Measurement{.capability = std::string{capability},
                                           .optPolicy = policy.name,
                                           .scenario = std::string{scenario},
                                           .dataset = dataset,
                                           .inputCount = trackCount};
            setPercentiles(measurement, elapsed);
            measurements.push_back(std::move(measurement));
          }
        }
      }

      for (auto const& [scenario, expression] : std::to_array<std::pair<std::string_view, std::string_view>>({
             {"match-all", ""},
             {"heavy-predicate", kHeavyPredicate},
             {"substring", kSubstringPredicate},
           }))
      {
        auto optExpectedMembers = std::optional<std::vector<TrackId>>{};

        for (auto const& policy : policies)
        {
          std::size_t partitionedScans = 0;
          auto members = std::vector<TrackId>{};
          auto elapsed = sample(
            warmups,
            samples,
            [&]
            {
              auto runPtr = std::make_unique<SmartListRun>();
              runPtr->evaluatorPtr = std::make_unique<SmartListEvaluator>(bench.musicLibrary, policy.runner);
              runPtr->sourcePtr = std::make_unique<SmartListSource>(TrackSourceLease{sourcePtr}, *runPtr->evaluatorPtr);

              if (!expression.empty())
              {
                runPtr->sourcePtr->setExpression(std::string{expression});
              }

              return runPtr;
            },
            [&](SmartListRun& run) { run.sourcePtr->reload(); },
            [&](SmartListRun const& run)
            {
              REQUIRE_FALSE(run.sourcePtr->hasError());
              partitionedScans =
                ::ao::rt::detail::RuntimeOperationProbe::counts(*run.evaluatorPtr).partitionedMembershipScans;
              members = sourceTrackIds(*run.sourcePtr);
            });

          if (!optExpectedMembers)
          {
            optExpectedMembers = members;
          }

          REQUIRE(members == *optExpectedMembers);
          REQUIRE((policy.runner.isParallel() || partitionedScans == 0));
          reportPartitioning(dataset, "smart-list-scan", scenario, policy, partitionedScans > 0);
          auto measurement = Measurement{.capability = "smart-list-scan",
                                         .optPolicy = policy.name,
                                         .scenario = std::string{scenario},
                                         .dataset = dataset,
                                         .inputCount = trackCount};
          setPercentiles(measurement, elapsed);
          measurements.push_back(std::move(measurement));
        }
      }
    }

    writeReport(measurements, warmups, samples);
  }
} // namespace ao::rt::test
