// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/completion/QuickFilterMatcher.h>

#include "test/library/TrackTestSupport.h"
#include "test/runtime/AsyncTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "test/runtime/completion/CompletionTestSupport.h"
#include "test/runtime/library/LibraryChangesTestAccess.h"
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <format>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ao::rt::test
{
  TEST_CASE("QuickFilterMatcher - zero limit leaves an unmaterialized aggregate untouched")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("Blue Moon");
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto const generation = service.aggregateGeneration();
    auto matcher = QuickFilterMatcher{service};

    CHECK(matcher.complete("blue", 0).empty());
    CHECK(service.aggregateGeneration() == generation);
    CHECK(insertTexts(matcher.complete("blue", 1)) == std::vector<std::string>{"\"Blue Moon\""});
    CHECK(service.aggregateGeneration() != generation);
  }

  TEST_CASE("QuickFilterMatcher - clients share literal and alias turns but retire their subscriptions independently",
            "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto const withNul = std::string{"周\0杰", 7};
    fixture.addTrack(
      library::test::TrackSpec{.title = "Zhou Direct", .artist = "周杰倫", .album = "Live Zhou", .tags = {"周杰倫"}});
    fixture.addTrack(library::test::TrackSpec{.title = withNul, .artist = "王菲1234567890", .album = "王菲1234567891"});
    auto executor = ManualExecutor{};
    auto const changes = makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 2};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
    service.enableQuickPreparation(runtime, i18n::createIcuCompletionAliasPolicy());
    auto first = QuickFilterMatcher{service};
    auto second = QuickFilterMatcher{service};
    auto results = std::vector<QuickFilterMatches>{};
    auto aliasOnly = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(first.query("zhou", 8)); });
    auto retiring = service.onQuickReady([&] { aliasOnly.push_back(second.query("zhoujie", 8)); });

    auto const pending = first.query("zhou", 8);
    CHECK_FALSE(pending.isFinal);
    CHECK(pending.items.empty());
    CHECK_FALSE(second.query("zhoujie", 8).isFinal);
    auto const synchronous = first.complete("zhou", 8);
    CHECK(insertTexts(synchronous) == std::vector<std::string>{"\"Zhou Direct\"", "\"Live Zhou\"", "\"周杰倫\""});

    REQUIRE(executor.tryDrainUntil([&] { return !results.empty(); }));
    CHECK_FALSE(results.front().isFinal);
    CHECK(insertTexts(results.front().items) == std::vector<std::string>{"\"Zhou Direct\"", "\"Live Zhou\""});
    REQUIRE(aliasOnly.size() == 1);
    CHECK_FALSE(aliasOnly.front().isFinal);
    CHECK(aliasOnly.front().items.empty());
    auto const capped = second.query("zhou", 1);
    CHECK(capped.isFinal);
    CHECK(insertTexts(capped.items) == std::vector<std::string>{"\"Zhou Direct\""});
    CHECK(second.query("zh", 8).isFinal);
    retiring.reset();

    REQUIRE(executor.tryDrainUntil([&] { return results.back().isFinal; }));
    CHECK(results.size() == 2);
    CHECK(aliasOnly.size() == 1);
    auto const& ready = results.back();
    CHECK_FALSE(ready.optAliasError);
    REQUIRE(ready.items.size() == 3);
    CHECK(insertTexts(ready.items) == insertTexts(synchronous));
    checkCompletionItem(ready.items.back(), "周杰倫", "\"周杰倫\"", CompletionDetailKind::Frequency, 2, 2);
    auto const literal = second.query(withNul, 8);
    REQUIRE(literal.items.size() == 1);
    CHECK(literal.items.front().displayText == withNul);
    CHECK(insertTexts(second.query("wangfei1234567891", 8).items) == std::vector<std::string>{"\"王菲1234567891\""});
    CHECK(second.query("wangfei1234567892", 8).items.empty());
  }

  TEST_CASE("QuickFilterMatcher - a read ahead of publication waits for the applied revision", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 1};
    auto service = CompletionService{fixture.library(), changes};
    service.enableQuickPreparation(runtime, nullptr);
    auto matcher = QuickFilterMatcher{service};
    auto results = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(matcher.query("ahead", 8)); });

    auto const id = fixture.addTrack("Ahead");
    REQUIRE_FALSE(matcher.query("ahead", 8).isFinal);
    REQUIRE(executor.tryWaitUntilQueued());
    REQUIRE(executor.tryRunOne());
    CHECK(results.empty());
    auto const pending = matcher.query("ahead", 8);
    CHECK_FALSE(pending.isFinal);
    CHECK(pending.items.empty());

    LibraryChangesAccess::publish(changes, {.libraryRevision = changes.appliedRevision() + 1, .tracksInserted = {id}});
    REQUIRE(executor.tryDrainUntil([&] { return !results.empty(); }));
    CHECK(results.front().isFinal);
    CHECK(insertTexts(results.front().items) == std::vector<std::string>{"\"Ahead\""});
  }

  TEST_CASE("QuickFilterMatcher - an earlier change observer gets a pending result and a wakeup after publication",
            "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto const id = fixture.addTrack("Blue Moon");
    auto publication = ManualExecutor{};
    auto changes = makeLibraryChanges(publication, fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes, publication};
    auto executor = ManualExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto query = std::function<QuickFilterMatches()>{};
    auto during = QuickFilterMatches{};
    auto const early = changes.onChanged([&](LibraryChangeSet const&) { during = query(); });
    auto service = CompletionService{fixture.library(), changes};
    service.enableQuickPreparation(runtime, nullptr);
    auto matcher = QuickFilterMatcher{service};
    query = [&] { return matcher.query("blue", 8); };
    auto results = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(query()); });
    REQUIRE_FALSE(query().isFinal);
    REQUIRE(executor.tryDrainUntil([&] { return !results.empty(); }));
    REQUIRE(results.front().isFinal);
    REQUIRE(insertTexts(results.front().items) == std::vector<std::string>{"\"Blue Moon\""});
    results.clear();

    auto expected = std::vector<std::string>{"\"Blue Moon\""};
    bool stopBeforeWakeup = false;

    SECTION("List-only change")
    {
      stopBeforeWakeup = GENERATE(false, true);
      REQUIRE(commands.runTask(commands.commands().createListAsync(ListDraft{.name = "Favorites"})));
    }

    SECTION("Track change")
    {
      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "Blue Sky"}));
      expected = {"\"Blue Sky\""};
    }

    CAPTURE(stopBeforeWakeup);
    CHECK_FALSE(during.isFinal);
    CHECK(during.items.empty());
    CHECK(results.empty());

    if (stopBeforeWakeup)
    {
      REQUIRE(executor.queuedCount() > 0);
      service.stopQuickPreparation();
      std::size_t freshNotifications = 0;
      auto const fresh = service.onQuickReady([&] { ++freshNotifications; });
      CHECK_FALSE(static_cast<bool>(fresh));
      executor.runUntilIdle();
      CHECK(results.empty());
      CHECK(freshNotifications == 0);
      return;
    }

    REQUIRE(executor.tryDrainUntil([&] { return !results.empty(); }));
    CHECK(results.front().isFinal);
    CHECK(insertTexts(results.front().items) == expected);
  }

  TEST_CASE("QuickFilterMatcher - a track change supersedes queued literal or alias results", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Zhou Live", .artist = "周杰倫"});
    auto publication = ManualExecutor{};
    auto changes = makeLibraryChanges(publication, fixture.library());
    auto executor = ManualExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
    service.enableQuickPreparation(runtime, i18n::createIcuCompletionAliasPolicy());
    auto matcher = QuickFilterMatcher{service};
    auto results = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(matcher.query("zhou", 8)); });
    REQUIRE_FALSE(matcher.query("zhou", 8).isFinal);
    REQUIRE(executor.tryWaitUntilQueued());

    SECTION("Literal publication queued")
    {
      CHECK(results.empty());
    }

    SECTION("Alias publication queued")
    {
      REQUIRE(executor.tryRunOne());
      REQUIRE(results.size() == 1);
      REQUIRE_FALSE(results.front().isFinal);
      results.clear();
      REQUIRE(executor.tryWaitUntilQueued());
    }

    addTrackAndPublish(
      fixture.library(), changes, library::test::TrackSpec{.title = "Zhou Live", .artist = "周杰倫"}, publication);
    auto const pending = matcher.query("zhou", 8);
    CHECK_FALSE(pending.isFinal);
    CHECK(pending.items.empty());
    REQUIRE(executor.tryDrainUntil([&] { return !results.empty() && results.back().isFinal; }));
    REQUIRE(results.size() == 2);
    REQUIRE(results.front().items.size() == 1);
    CHECK(results.front().items.front().detail.frequency == 2);
    REQUIRE(results.back().items.size() == 2);
    checkCompletionItem(results.back().items.back(), "周杰倫", "\"周杰倫\"", CompletionDetailKind::Frequency, 2, 1);
  }

  TEST_CASE("QuickFilterMatcher - a superseded alias derivation hands the policy back before rebuilding",
            "[concurrency]")
  {
    struct Gate final
    {
      ManualExecutor const& owner;
      AsyncBarrier barrier{};
      bool ranOnOwner = false;
      std::atomic_bool active{false};
      std::atomic_bool overlap{false};
    };

    class GatedPolicy final : public CompletionAliasPolicy
    {
    public:
      explicit GatedPolicy(Gate& gate)
        : _gate{gate}
      {
      }

      bool canHaveAliases(std::string_view text) const noexcept override
      {
        if (_gate.active.load())
        {
          _gate.overlap.store(true);
        }

        return text == "周杰倫" || text == "周迅";
      }

      Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view text) const override
      {
        if (_gate.owner.isCurrent())
        {
          _gate.ranOnOwner = true;
          return makeError(Error::Code::InvalidState, "Alias derivation ran on the owner");
        }

        if (_gate.active.exchange(true))
        {
          _gate.overlap.store(true);
          return makeError(Error::Code::InvalidState, "Concurrent alias derivation");
        }

        _gate.barrier.wait();
        output = {text == "周杰倫" ? "zhoujielun" : "zhouxun"};
        _gate.active.store(false);
        return {};
      }

    private:
      Gate& _gate;
    };

    auto const deadline = ScopedTestDeadline{};
    auto fixture = MusicLibraryFixture{};
    auto const id = fixture.addTrack("周杰倫");
    auto publication = ManualExecutor{};
    auto changes = makeLibraryChanges(publication, fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes, publication};
    auto executor = ManualExecutor{};
    auto gate = Gate{.owner = executor};
    auto runtime = async::Runtime{executor, 2};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
    service.enableQuickPreparation(runtime, std::make_unique<GatedPolicy>(gate));
    auto matcher = QuickFilterMatcher{service};
    auto results = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(matcher.query("zhou", 8)); });
    auto releaseGuard = utility::ScopedRegistration{[&] { gate.barrier.release(); }};
    REQUIRE_FALSE(matcher.query("zhou", 8).isFinal);
    REQUIRE(executor.tryDrainUntil([&] { return gate.active.load() || gate.ranOnOwner; }));
    REQUIRE_FALSE(gate.ranOnOwner);
    REQUIRE(results.size() == 1);
    REQUIRE_FALSE(results.front().isFinal);

    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "周迅"}));
    // With one worker held in the policy, the other must pass this checkpoint without publishing a replacement.
    runtime.spawn(runtime.resumeOnWorkerAsync()).get();
    executor.runUntilIdle();
    REQUIRE(results.size() == 1);
    CHECK_FALSE(gate.overlap.load());
    releaseGuard.reset();

    REQUIRE(executor.tryDrainUntil([&] { return results.back().isFinal; }));
    CHECK_FALSE(gate.ranOnOwner);
    CHECK_FALSE(gate.overlap.load());
    REQUIRE(results.size() == 3);
    CHECK_FALSE(results[1].isFinal);
    CHECK(insertTexts(results.back().items) == std::vector<std::string>{"\"周迅\""});
  }

  TEST_CASE("QuickFilterMatcher - shutdown retires queued readiness before the service or runtime exits",
            "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Zhou Live", .artist = "周杰倫"});
    auto executor = ManualExecutor{};
    auto const changes = makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 1};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    std::size_t notifications = 0;
    auto subscription = async::Subscription{};
    {
      auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
      service.enableQuickPreparation(runtime, i18n::createIcuCompletionAliasPolicy());
      subscription = service.onQuickReady([&] { ++notifications; });
      auto matcher = QuickFilterMatcher{service};
      REQUIRE_FALSE(matcher.query("zhou", 8).isFinal);
      REQUIRE(executor.tryWaitUntilQueued());

      SECTION("Destroy with a literal result queued")
      {
        CHECK(notifications == 0);
      }

      SECTION("Stop with aliases queued")
      {
        REQUIRE(executor.tryRunOne());
        REQUIRE(notifications == 1);
        REQUIRE(executor.tryWaitUntilQueued());
        notifications = 0;
        service.stopQuickPreparation();
        executor.runUntilIdle();
        auto const stopped = matcher.query("zhou", 8);
        CHECK(stopped.isFinal);
        CHECK(stopped.items.empty());
      }
    }

    executor.runUntilIdle();
    runtime.requestStop();
    runtime.join();
    executor.runUntilIdle();
    CHECK(notifications == 0);
  }

  TEST_CASE("QuickFilterMatcher - failed aliases leave literal matches and retry on the next build", "[concurrency]")
  {
    class FailSecondPolicy final : public CompletionAliasPolicy
    {
    public:
      bool canHaveAliases(std::string_view text) const noexcept override { return text == "周杰倫" || text == "周迅"; }

      Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view text) const override
      {
        ++_calls;

        if (_calls == 2)
        {
          output = {"incomplete"};
          return makeError(Error::Code::InitFailed, "Transform unavailable");
        }

        output = {text == "周杰倫" ? "zhoujielun" : "zhouxun"};
        return {};
      }

    private:
      mutable std::size_t _calls = 0;
    };

    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Zhou Live", .artist = "周杰倫", .album = "周迅"});
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 1};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
    service.enableQuickPreparation(runtime, std::make_unique<FailSecondPolicy>());
    auto matcher = QuickFilterMatcher{service};
    auto const settle = [&]
    {
      auto matches = matcher.query("zhou", 8);
      REQUIRE_FALSE(matches.isFinal);
      auto const subscription = service.onQuickReady([&] { matches = matcher.query("zhou", 8); });
      REQUIRE(executor.tryDrainUntil([&] { return matches.isFinal; }));
      return matches;
    };

    auto const failed = settle();
    CHECK(failed.optAliasError == Error::Code::InitFailed);
    CHECK(insertTexts(failed.items) == std::vector<std::string>{"\"Zhou Live\""});
    CHECK(matcher.query("incomplete", 8).items.empty());
    CHECK_FALSE(matcher.query("zh", 8).optAliasError);

    addTrackAndPublishReset(fixture.library(), changes, library::test::TrackSpec{.title = "Other"}, executor);
    auto const recovered = settle();
    CHECK_FALSE(recovered.optAliasError);
    CHECK(insertTexts(recovered.items) == std::vector<std::string>{"\"Zhou Live\"", "\"周杰倫\"", "\"周迅\""});
  }

  TEST_CASE("QuickFilterMatcher - oversized requests return the 64 highest ranked matches")
  {
    auto fixture = MusicLibraryFixture{};
    auto spec = library::test::TrackSpec{.title = "Session 65"};

    for (std::size_t number = 1; number <= 65; ++number)
    {
      spec.tags.push_back(std::format("Session {:02}", number));
    }

    fixture.addTrack(spec);
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto matcher = QuickFilterMatcher{service};

    auto const items = matcher.complete("session", 65);
    REQUIRE(items.size() == 64);
    checkCompletionItem(items.front(), "Session 65", "\"Session 65\"", CompletionDetailKind::Frequency, 2, 0);
    checkCompletionItem(items.back(), "Session 63", "\"Session 63\"", CompletionDetailKind::Frequency, 1, 63);
    CHECK(std::ranges::equal(
      std::span{items}.subspan(1), std::span{spec.tags}.first(63), {}, &CompletionItem::displayText));
  }

  TEST_CASE("QuickFilterMatcher - restores Quick fields and tags after another aggregate evicts them")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Blue Moon", .artist = "Blue Nile", .tags = {"Blue Note"}});
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto matcher = QuickFilterMatcher{service};
    auto const expected = std::vector<std::string>{"\"Blue Moon\"", "\"Blue Nile\"", "\"Blue Note\""};
    REQUIRE(insertTexts(matcher.complete("blue", 3)) == expected);
    auto const quickGeneration = service.aggregateGeneration();

    constexpr auto kArtist = std::array{TrackField::Artist};
    auto const artists = service.aggregateValues({.fields = kArtist});
    REQUIRE(artists.size() == 1);
    REQUIRE(artists.front().value == "Blue Nile");
    auto const artistGeneration = service.aggregateGeneration();
    REQUIRE(artistGeneration != quickGeneration);

    CHECK(matcher.complete("blue", 0).empty());
    CHECK(service.aggregateGeneration() == artistGeneration);
    CHECK(insertTexts(matcher.complete("blue", 3)) == expected);
    auto const restoredGeneration = service.aggregateGeneration();
    CHECK(restoredGeneration != artistGeneration);
    CHECK(restoredGeneration != quickGeneration);
    CHECK(insertTexts(matcher.complete("note", 1)) == std::vector<std::string>{"\"Blue Note\""});
    CHECK(service.aggregateGeneration() == restoredGeneration);
  }

  TEST_CASE("QuickFilterMatcher - words beyond 64 KiB in dictionary values compete with indexed words")
  {
    auto fixture = MusicLibraryFixture{};
    auto const artist = std::string(65'537, 'Z') + " Echo Echo";
    auto const tag = std::string(65'537, 'B') + " Echo";
    fixture.addTrack(
      library::test::TrackSpec{.title = "Echo Direct", .artist = artist, .album = "Ahead Echo", .tags = {tag}});
    fixture.addTrack(library::test::TrackSpec{.artist = artist});
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto matcher = QuickFilterMatcher{service};

    auto const limited = matcher.complete("echo", 2);
    REQUIRE(limited.size() == 2);
    CHECK(limited[0].displayText == "Echo Direct");
    CHECK(limited[1].displayText == artist);
    CHECK(limited[1].detail.frequency == 2);

    auto const all = matcher.complete("echo", 5);
    REQUIRE(all.size() == 4);
    CHECK(all[0].displayText == "Echo Direct");
    CHECK(all[1].displayText == artist);
    CHECK(all[2].displayText == "Ahead Echo");
    CHECK(all[3].displayText == tag);
  }

  TEST_CASE("QuickFilterMatcher - word table exhaustion preserves ranking and deduplication across the scan boundary")
  {
    auto fixture = MusicLibraryFixture{};
    // With 30 distinct keys per word tag, the 32 MiB table fits exactly 23,684 of 23,808 tags.
    // That is not a multiple of 48, so at least one group straddles the cutoff in any aggregate order.
    constexpr std::size_t kGroups = 496;
    constexpr std::size_t kPerInitial = 24;
    auto const appendWords = [](std::vector<std::string>& tags, char initial, std::size_t group)
    {
      for (std::size_t index = 0; index < kPerInitial; ++index)
      {
        tags.push_back(
          std::format("{}{}-a-b-c-d-e-f-g-h-i-j-k-l-m-n-o-p-q-r-s-t-u-v-w-x-y-z-0-1-ZhouJieLun{}a-ZhouJieLun{}b",
                      initial,
                      100 + index,
                      group,
                      group));
      }
    };

    for (auto const initial : {'A', 'Z', 'Z'})
    {
      auto spec = library::test::TrackSpec{.title = "", .artist = "", .album = ""};
      spec.tags.reserve(kGroups * (kPerInitial + 1));

      for (std::size_t group = 10'000; group < 10'000 + kGroups; ++group)
      {
        appendWords(spec.tags, initial, group);
        spec.tags.push_back("周杰倫" + std::to_string(group));
      }

      fixture.addTrack(spec);
    }

    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto const aliasPolicyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, aliasPolicyPtr.get()};
    auto matcher = QuickFilterMatcher{service};

    for (std::size_t group = 10'000; group < 10'000 + kGroups; ++group)
    {
      auto const prefix = "zhoujielun" + std::to_string(group);
      CAPTURE(prefix);
      auto expected = std::vector<std::string>{};
      expected.reserve((2 * kPerInitial) + 1);
      appendWords(expected, 'Z', group);
      appendWords(expected, 'A', group);
      expected.push_back("周杰倫" + std::to_string(group));

      auto const all = matcher.complete(prefix, expected.size() + 1);
      REQUIRE(std::ranges::equal(all, expected, {}, &CompletionItem::displayText));
      auto const limited = matcher.complete(prefix, 3);
      REQUIRE(std::ranges::equal(limited, std::span{expected}.first(3), {}, &CompletionItem::displayText));
    }
  }
} // namespace ao::rt::test
