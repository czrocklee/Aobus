// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "runtime/library/LibraryWriteLane.h"
#include "test/library/TrackTestSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include "test/perf/report/PerformanceReport.h"
#include "test/runtime/AsyncTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "test/runtime/library/LibraryWriteLaneTestSupport.h"
#include <ao/Error.h>
#include <ao/async/LoopExecutor.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/TrackBuilder.h>
#include <ao/rt/Log.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    constexpr std::size_t kTrackCount = 50000;
    constexpr std::size_t kLookupLimit = 8;
    constexpr auto kRepresentativeAliasValues = std::to_array<std::string_view>({
      "周杰倫",
      "宇多田ヒカル",
      "行かないで",
      "ﾊﾝﾊﾞｰﾄ",
    });
    constexpr auto kRepresentativeQuickFilterFields = std::to_array({
      TrackField::Title,
      TrackField::Artist,
      TrackField::Album,
      TrackField::AlbumArtist,
      TrackField::Genre,
      TrackField::Composer,
      TrackField::Work,
    });

    struct Timing final
    {
      std::int64_t median = 0;
      std::int64_t percentile95 = 0;
      std::size_t resultSize = 0;
    };

    struct VocabularyTiming final
    {
      Timing snapshotAndAggregate;
      Timing tags;
      Timing customKeys;
      Timing artist;
      Timing work;
    };

    Timing summarize(std::span<std::int64_t> const samples, std::size_t resultSize)
    {
      auto measurement = Measurement{};
      setPercentiles(measurement, samples);
      return Timing{
        .median = measurement.medianNs,
        .percentile95 = measurement.percentile95Ns,
        .resultSize = resultSize,
      };
    }

    void resetSnapshot(async::Runtime& asyncRuntime,
                       async::LoopExecutor& executor,
                       LibraryWriteLane const& writeLane,
                       LibraryChanges const& changes)
    {
      auto const previousRevision = changes.appliedRevision();
      auto resetRes =
        runLoopTask(asyncRuntime,
                    executor,
                    executeInteractiveMutationAsync(
                      writeLane.captureSubmission(),
                      [](library::LibraryWrite&) -> Result<OperationOutcome<bool>>
                      { return Changed<bool>{.value = true, .changeSet = LibraryChangeSet{.libraryReset = true}}; }));
      REQUIRE(resetRes);
      REQUIRE(changes.appliedRevision() == previousRevision + 1U);
    }

    VocabularyTiming measureVocabularyRebuilds(CompletionService& service,
                                               async::Runtime& asyncRuntime,
                                               async::LoopExecutor& executor,
                                               LibraryWriteLane const& writeLane,
                                               LibraryChanges const& changes,
                                               std::size_t const warmups,
                                               std::size_t const measuredRuns)
    {
      auto aggregateSamples = std::vector<std::int64_t>{};
      auto tagSamples = std::vector<std::int64_t>{};
      auto customKeySamples = std::vector<std::int64_t>{};
      auto artistSamples = std::vector<std::int64_t>{};
      auto workSamples = std::vector<std::int64_t>{};
      aggregateSamples.reserve(measuredRuns);
      tagSamples.reserve(measuredRuns);
      customKeySamples.reserve(measuredRuns);
      artistSamples.reserve(measuredRuns);
      workSamples.reserve(measuredRuns);
      std::size_t aggregateSize = 0;
      std::size_t tagSize = 0;
      std::size_t customKeySize = 0;
      std::size_t artistSize = 0;
      std::size_t workSize = 0;

      auto const timedSize = [](auto&& read)
      {
        auto const start = std::chrono::steady_clock::now();
        auto const size = read().size();
        auto const elapsed =
          std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
        return std::pair{size, elapsed};
      };

      for (std::size_t run = 0; run < warmups + measuredRuns; ++run)
      {
        resetSnapshot(asyncRuntime, executor, writeLane, changes);
        auto const [currentAggregateSize, aggregateElapsed] = timedSize(
          [&]
          {
            return service.aggregateValues(TrackValueVocabularySpec{
              .fields = kRepresentativeQuickFilterFields,
              .includeTags = true,
            });
          });
        auto const [currentTagSize, tagElapsed] = timedSize([&] { return service.tags(); });
        auto const [currentCustomKeySize, customKeyElapsed] = timedSize([&] { return service.customKeys(); });
        auto const [currentArtistSize, artistElapsed] =
          timedSize([&] { return service.valuesFor(TrackField::Artist); });
        auto const [currentWorkSize, workElapsed] = timedSize([&] { return service.valuesFor(TrackField::Work); });
        aggregateSize = currentAggregateSize;
        tagSize = currentTagSize;
        customKeySize = currentCustomKeySize;
        artistSize = currentArtistSize;
        workSize = currentWorkSize;

        if (run >= warmups)
        {
          aggregateSamples.push_back(aggregateElapsed);
          tagSamples.push_back(tagElapsed);
          customKeySamples.push_back(customKeyElapsed);
          artistSamples.push_back(artistElapsed);
          workSamples.push_back(workElapsed);
        }
      }

      return VocabularyTiming{
        .snapshotAndAggregate = summarize(aggregateSamples, aggregateSize),
        .tags = summarize(tagSamples, tagSize),
        .customKeys = summarize(customKeySamples, customKeySize),
        .artist = summarize(artistSamples, artistSize),
        .work = summarize(workSamples, workSize),
      };
    }

    struct LookupExpectation final
    {
      std::string_view prefix;
      std::vector<std::string> displays;
    };

    LookupExpectation directLookup(std::size_t const limit)
    {
      auto expectation = LookupExpectation{"Track", {}};

      for (std::size_t index = 0; index < limit; ++index)
      {
        expectation.displays.push_back(std::format("Track {:05}", index));
      }

      return expectation;
    }

    LookupExpectation broadWordLookup()
    {
      auto expectation = LookupExpectation{"0", {}};

      // Each of these groups has ten words starting with 0, in descending frequency
      // (2,500, 1,000, 500). Album Artist has 1,000 such words at 50 votes each.
      for (auto const* const group : {"Mood", "Genre", "Tag"})
      {
        for (std::size_t index = 0; index < 10 && expectation.displays.size() < kCompletionResultLimit; ++index)
        {
          expectation.displays.push_back(std::format("{} {:02}", group, index));
        }
      }

      for (std::size_t index = 0; expectation.displays.size() < kCompletionResultLimit; ++index)
      {
        expectation.displays.push_back(std::format("Album Artist {:04}", index));
      }

      return expectation;
    }

    void checkLookup(LookupExpectation const& expectation,
                     std::optional<CompletionResult> const& optResult,
                     std::string_view const phase,
                     std::size_t const run)
    {
      CAPTURE(expectation.prefix, phase, run);

      if (expectation.displays.empty())
      {
        REQUIRE_FALSE(optResult);
        return;
      }

      REQUIRE(optResult);
      REQUIRE(optResult->items.size() == expectation.displays.size());

      for (std::size_t index = 0; index < expectation.displays.size(); ++index)
      {
        CAPTURE(index);
        CHECK(optResult->items[index].displayText == expectation.displays[index]);
      }
    }

    template<typename GetCompleter>
    Timing measureLookups(GetCompleter getCompleter,
                          std::string_view const phase,
                          LookupExpectation const& expectation,
                          std::size_t const limit,
                          std::size_t const warmups,
                          std::size_t const measuredRuns)
    {
      auto samples = std::vector<std::int64_t>{};
      samples.reserve(measuredRuns);
      std::size_t resultSize = 0;

      for (std::size_t run = 0; run < warmups + measuredRuns; ++run)
      {
        auto&& completer = getCompleter();
        auto const start = std::chrono::steady_clock::now();
        auto const optResult = completer.complete(expectation.prefix, expectation.prefix.size(), limit);
        auto const elapsed =
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();

        checkLookup(expectation, optResult, phase, run);
        resultSize = optResult ? optResult->items.size() : 0;

        if (run >= warmups)
        {
          samples.push_back(elapsed);
        }
      }

      return summarize(samples, resultSize);
    }
  } // namespace

  // Production baseline: elapsed-time thresholds remain a review decision.
  // The representative cardinalities populate every Quick-filter field, tags, and
  // additional non-search fields so the dictionary is larger than the live aggregate.
  TEST_CASE("CompletionVocabularyBaseline - shared snapshot rebuild and Quick-filter lookup at 50k tracks")
  {
    Log::initialize(LogLevel::Info);
    auto const samples = configuredCount("AOBUS_PERF_SAMPLES", 20, 1);
    auto const warmups = configuredCount("AOBUS_PERF_WARMUPS", 1, 0);
    auto measurements = std::vector<Measurement>{};
    auto libraryFixture = MusicLibraryFixture{};

    auto transaction = library::test::writeTransaction(libraryFixture.library());
    auto populateRes = transaction.apply(
      [&](library::LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();

        for (std::size_t index = 0; index < kTrackCount; ++index)
        {
          auto const spec = library::test::TrackSpec{
            .title = std::format("Track {:05}", index),
            .artist = std::format("Artist {:05}", index % (kTrackCount / 10)),
            .album = std::format("Album {:05}", index % (kTrackCount / 5)),
            .albumArtist = std::format("Album Artist {:04}", index % (kTrackCount / 50)),
            .genre = std::format("Genre {:02}", index % 50),
            .composer = std::format("Composer {:04}", index % (kTrackCount / 20)),
            .work = std::format("Work {:05}", index % (kTrackCount / 2)),
            .movement = std::format("Movement {:05}", index % (kTrackCount / 5)),
            .credits =
              {
                {
                  .name = std::format("Conductor {:03}", index % (kTrackCount / 100)),
                  .kind = library::CreditKind::Conductor,
                },
                {
                  .name = std::format("Ensemble {:04}", index % (kTrackCount / 50)),
                  .kind = library::CreditKind::Ensemble,
                },
                {
                  .name = std::format("Soloist {:05}", index % (kTrackCount / 10)),
                  .kind = library::CreditKind::Soloist,
                },
              },
            .uri = std::format("completion-baseline/{:06}.flac", index),
            .tags =
              {
                std::format("Tag {:02}", index % 100),
                std::format("Mood {:02}", index % 20),
                std::string{kRepresentativeAliasValues[index % kRepresentativeAliasValues.size()]},
              },
            .customMetadata = {{std::format("Custom Key {:02}", index % 20), "Value"}},
          };
          auto builder = library::TrackBuilder::makeEmpty();
          library::test::applyTrackSpec(builder, spec);

          if (auto createRes = writer.create(builder, library::FileManifestBuilder::makeEmpty()); !createRes)
          {
            return std::unexpected{createRes.error()};
          }
        }

        return {};
      });
    REQUIRE(populateRes);
    auto const historyCount = configuredCount("AOBUS_AUDIT_COMPLETION_HISTORY", 0, 0);

    for (std::size_t index = 0; index < historyCount; ++index)
    {
      REQUIRE(library::test::physicalDictionary(transaction).intern(std::format("Retired value {}", index)));
    }

    REQUIRE(transaction.commit());

    auto executor = async::LoopExecutor{};
    auto asyncRuntime = async::Runtime{executor};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto const writeLane = LibraryWriteLane{
      asyncRuntime.callbackExecutor(), library::test::requireWritableLibrary(libraryFixture.library()), changes};
    auto const aliasPolicyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{libraryFixture.library(), changes, nullptr, aliasPolicyPtr.get()};
    auto const vocabulary =
      measureVocabularyRebuilds(service, asyncRuntime, executor, writeLane, changes, warmups, samples);

    auto const addMeasurement = [&](std::string scenario, Timing const& timing, std::int64_t const unitNs)
    {
      measurements.push_back(Measurement{
        .capability = "completion-snapshot",
        .scenario = std::move(scenario),
        .dataset = std::format("{} tracks; {} retired strings; {} dictionary entries; {} results",
                               kTrackCount,
                               historyCount,
                               libraryFixture.library().dictionary().size(),
                               timing.resultSize),
        .inputCount = kTrackCount,
        .medianNs = timing.median * unitNs,
        .percentile95Ns = timing.percentile95 * unitNs,
      });
    };
    addMeasurement("cold-rebuild-and-aggregate", vocabulary.snapshotAndAggregate, 1000);
    addMeasurement("materialize-tags", vocabulary.tags, 1000);
    addMeasurement("materialize-custom-keys", vocabulary.customKeys, 1000);
    addMeasurement("materialize-artist", vocabulary.artist, 1000);
    addMeasurement("materialize-work", vocabulary.work, 1000);

    APP_LOG_INFO("=== Shared completion vocabulary snapshot: {} tracks ===", kTrackCount);
    APP_LOG_INFO("  rebuild + aggregate: median/p95 {} / {} us, {} values from {} dictionary entries",
                 vocabulary.snapshotAndAggregate.median,
                 vocabulary.snapshotAndAggregate.percentile95,
                 vocabulary.snapshotAndAggregate.resultSize,
                 libraryFixture.library().dictionary().size());
    APP_LOG_INFO("  in-memory tags:       median/p95 {} / {} us, {} values",
                 vocabulary.tags.median,
                 vocabulary.tags.percentile95,
                 vocabulary.tags.resultSize);
    APP_LOG_INFO("  in-memory custom keys: median/p95 {} / {} us, {} values",
                 vocabulary.customKeys.median,
                 vocabulary.customKeys.percentile95,
                 vocabulary.customKeys.resultSize);
    APP_LOG_INFO("  in-memory artist:     median/p95 {} / {} us, {} values",
                 vocabulary.artist.median,
                 vocabulary.artist.percentile95,
                 vocabulary.artist.resultSize);
    APP_LOG_INFO("  in-memory work:       median/p95 {} / {} us, {} values",
                 vocabulary.work.median,
                 vocabulary.work.percentile95,
                 vocabulary.work.resultSize);

    CHECK(vocabulary.tags.resultSize == 124);
    CHECK(vocabulary.customKeys.resultSize == 20);
    CHECK(vocabulary.artist.resultSize == kTrackCount / 10);
    CHECK(vocabulary.work.resultSize == kTrackCount / 2);
    REQUIRE(vocabulary.snapshotAndAggregate.resultSize == 93674);

    auto const direct = directLookup(kLookupLimit);
    auto const word = LookupExpectation{"49999", {"Track 49999"}};
    auto const alias = LookupExpectation{"zhoujielun", {"周杰倫"}};
    auto const miss = LookupExpectation{"missing", {}};
    auto const lookupPrefixes = std::to_array<LookupExpectation>({
      direct,
      {
        "\"artist 049",
        {
          "Artist 04900",
          "Artist 04901",
          "Artist 04902",
          "Artist 04903",
          "Artist 04904",
          "Artist 04905",
          "Artist 04906",
          "Artist 04907",
        },
      },
      {
        "\"Work 2499",
        {
          "Work 24990",
          "Work 24991",
          "Work 24992",
          "Work 24993",
          "Work 24994",
          "Work 24995",
          "Work 24996",
          "Work 24997",
        },
      },
      word,
      alias,
      {"hikaru", {"宇多田ヒカル"}},
      {"kanaide", {"行かないで"}},
      {"hanbato", {"ﾊﾝﾊﾞｰﾄ"}},
      miss,
    });
    auto const recordLookup = [&](std::string_view phase,
                                  LookupExpectation const& expectation,
                                  auto getCompleter,
                                  std::size_t const limit = kLookupLimit)
    {
      auto const timing = measureLookups(getCompleter, phase, expectation, limit, warmups, samples);
      APP_LOG_INFO("  {} '{}': {} candidates; median/p95 {} / {} ns",
                   phase,
                   expectation.prefix,
                   timing.resultSize,
                   timing.median,
                   timing.percentile95);
      addMeasurement(std::format("{}/{}", phase, expectation.prefix), timing, 1);
    };

    for (auto const& expectation : std::array{direct, word, alias, miss})
    {
      recordLookup("first-lookup", expectation, [&] { return uimodel::TrackFilterCompleter{service}; });
    }

    // Even with zero warm-ups, invalidate a populated client before the first reset sample.
    auto completer = uimodel::TrackFilterCompleter{service};
    checkLookup(direct, completer.complete(direct.prefix, direct.prefix.size(), kLookupLimit), "prime", 0);
    recordLookup("after-reset-lookup",
                 direct,
                 [&] -> auto&
                 {
                   resetSnapshot(asyncRuntime, executor, writeLane, changes);
                   return completer;
                 });

    for (auto const& expectation : lookupPrefixes)
    {
      recordLookup("cached-lookup", expectation, [&] -> auto& { return completer; });
    }

    auto const desktopPhase = std::format("cached-lookup-limit-{}", kCompletionResultLimit);

    for (auto const& expectation : std::array{directLookup(kCompletionResultLimit), broadWordLookup(), alias, miss})
    {
      recordLookup(desktopPhase, expectation, [&] -> auto& { return completer; }, kCompletionResultLimit);
    }

    writeReport(measurements, warmups, samples);
  }

  TEST_CASE("QuickFilterPreparationBaseline - first results and a published title edit at 50k tracks")
  {
    using Clock = std::chrono::steady_clock;
    auto const samples = configuredCount("AOBUS_PERF_SAMPLES", 20, 1);
    auto const warmups = configuredCount("AOBUS_PERF_WARMUPS", 1, 0);
    auto fixture = MusicLibraryFixture{};
    auto const target = fixture.addTrack(library::test::TrackSpec{.title = "A Zhou Live", .artist = "周杰倫"});
    auto transaction = library::test::writeTransaction(fixture.library());
    auto const populateRes = transaction.apply(
      [&](library::LibraryWrite& write) -> Result<>
      {
        for (std::size_t index = 1; index < kTrackCount; ++index)
        {
          auto const spec = library::test::TrackSpec{
            .title = std::format("Track {:05} Live", index),
            .artist = std::format("王菲{:04}", index % (kTrackCount / 10)),
            .uri = std::format("quick/{:05}.flac", index),
          };
          library::test::addTrack(fixture.library(), write, spec);
        }

        return {};
      });
    REQUIRE(populateRes);
    REQUIRE(transaction.commit());

    auto executor = async::LoopExecutor{};
    auto changes = makeLibraryChanges(executor, fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes, executor};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto const original = LookupExpectation{"zhou", {"A Zhou Live", "周杰倫"}};
    auto const edited = LookupExpectation{"zhou", {"A Zhou Encore", "周杰倫"}};
    auto live = LookupExpectation{"live", {"A Zhou Live"}};

    for (std::size_t index = 1; index < kCompletionResultLimit; ++index)
    {
      live.displays.push_back(std::format("Track {:05} Live", index));
    }

    auto afterEdit = live;
    afterEdit.displays.erase(afterEdit.displays.begin());
    afterEdit.displays.emplace_back("Track 00064 Live");
    auto timings = std::map<std::string, std::vector<std::int64_t>>{};

    for (std::size_t run = 0; run < warmups + samples; ++run)
    {
      if (run != 0)
      {
        REQUIRE(commands.updateMetadata(std::array{target}, MetadataPatch{.optTitle = "A Zhou Live"}));
      }

      auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
      service.enableQuickPreparation(commands.runtime(), i18n::createIcuCompletionAliasPolicy());
      auto const measure = [&](uimodel::TrackFilterCompleter& client,
                               std::string_view phase,
                               LookupExpectation const& expected,
                               bool expectPending)
      {
        CAPTURE(run, phase);
        auto response = CompletionResponse{};
        auto lastQueryEnd = Clock::time_point{};
        auto optFirst = std::optional<Clock::time_point>{};
        auto optPartial = std::optional<CompletionResult>{};
        auto const query = [&]
        {
          response = client.query(expected.prefix, expected.prefix.size(), kCompletionResultLimit);
          lastQueryEnd = Clock::now();

          if (!optFirst && response.optResult && !response.optResult->items.empty())
          {
            optFirst = lastQueryEnd;

            if (!response.isFinal)
            {
              optPartial = std::move(response.optResult);
            }
          }
        };
        auto const subscription = service.onQuickReady(query);
        auto const start = Clock::now();
        query();
        auto const initialQueryEnd = lastQueryEnd;
        bool const pending = !response.isFinal;
        bool const settled = tryRunLoopUntil(executor, [&] { return response.isFinal; });

        REQUIRE(settled);
        REQUIRE(pending == expectPending);
        REQUIRE(optFirst);
        REQUIRE_FALSE(response.optAliasError);

        if (optPartial)
        {
          checkLookup({expected.prefix, {expected.displays.front()}}, optPartial, phase, run);
        }

        checkLookup(expected, response.optResult, phase, run);

        if (run >= warmups)
        {
          auto const record = [&](std::string_view stage, Clock::time_point end)
          {
            timings[std::format("{}/{}/{}", phase, expected.prefix, stage)].push_back(
              std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
          };
          record("return", initialQueryEnd);

          if (pending)
          {
            record("first-usable", *optFirst);
            record("final", lastQueryEnd);
          }
        }
      };

      auto client = uimodel::TrackFilterCompleter{service};
      measure(client, "fresh-service", original, true);
      auto other = uimodel::TrackFilterCompleter{service};
      measure(other, "new-client", original, false);
      measure(client, "ready", live, false);
      REQUIRE(commands.updateMetadata(std::array{target}, MetadataPatch{.optTitle = "A Zhou Encore"}));
      measure(client, "published-edit", edited, true);
      measure(client, "ready-after-edit", afterEdit, false);
    }

    auto measurements = std::vector<Measurement>{};

    for (auto& [scenario, elapsed] : timings)
    {
      auto& measurement = measurements.emplace_back();
      measurement.capability = "quick-filter-preparation";
      measurement.scenario = scenario;
      measurement.dataset = "50k tracks; 5k numbered Han artists; Live title suffix; limit 64";
      measurement.inputCount = kTrackCount;
      setPercentiles(measurement, elapsed);
    }

    writeReport(measurements, warmups, samples);
  }
} // namespace ao::rt::test
