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
#include <ao/library/MusicLibrary.h>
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
  namespace
  {
    QuickFilterMatches awaitPreparedMatches(ManualExecutor& executor,
                                            CompletionService& service,
                                            QuickFilterMatcher& matcher,
                                            std::string_view prefix,
                                            std::size_t limit)
    {
      auto matches = matcher.query(prefix, limit);
      REQUIRE(matches.status.isPending());
      CHECK(matches.items.empty());
      auto const subscription = service.onQuickReady([&] { matches = matcher.query(prefix, limit); });
      REQUIRE(executor.tryDrainUntil([&] { return !matches.status.isPending(); }));
      REQUIRE(matches.status.isDefinitive());
      return matches;
    }
  } // namespace

  TEST_CASE("QuickFilterMatcher - stopping never-enabled preparation keeps synchronous queries available")
  {
    auto const bindRuntime = GENERATE(false, true);
    CAPTURE(bindRuntime);
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("Blue Moon");
    auto executor = ManualExecutor{};
    auto const changes = makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 1};
    auto service = CompletionService{fixture.library(), changes, nullptr, nullptr, bindRuntime ? &runtime : nullptr};
    auto matcher = QuickFilterMatcher{service};
    std::size_t notifications = 0;
    auto const before = service.onQuickReady([&] { ++notifications; });
    CHECK_FALSE(static_cast<bool>(before));

    service.stopQuickPreparation();

    auto const after = service.onQuickReady([&] { ++notifications; });
    CHECK_FALSE(static_cast<bool>(after));
    auto const matches = matcher.query("blue", 1);
    CHECK(matches.status.isDefinitive());
    REQUIRE(matches.items.size() == 1);
    checkCompletionItem(matches.items.front(), "Blue Moon", "\"Blue Moon\"", CompletionDetailKind::Frequency, 1, 0);
    CHECK(notifications == 0);
  }

  TEST_CASE("QuickFilterMatcher - refreshes titles and artist aliases after a reset-only rebuild through tags")
  {
    auto fixture = MusicLibraryFixture{};
    auto const id =
      fixture.addTrack(library::test::TrackSpec{.title = "Alpha Song", .artist = "周杰倫", .tags = {"Original"}});
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
    auto matcher = QuickFilterMatcher{service};
    REQUIRE(insertTexts(matcher.complete("Alpha", 8)) == std::vector<std::string>{"\"Alpha Song\""});
    REQUIRE(insertTexts(matcher.complete("zhoujielun", 8)) == std::vector<std::string>{"\"周杰倫\""});

    fixture.updateTrack(id,
                        [](library::test::TrackSpec& spec)
                        {
                          spec.title = "Bravo Tune";
                          spec.artist = "王菲";
                          spec.tags = {"Replaced"};
                        });
    auto const revision = fixture.library().libraryRevision(fixture.library().readTransaction());
    LibraryChangesAccess::publish(changes, LibraryChangeSet{.libraryRevision = revision, .libraryReset = true});
    auto const tags = service.tags();
    REQUIRE(tags.size() == 1);
    REQUIRE(tags.front().value == "Replaced");

    CHECK(matcher.complete("zhoujielun", 8).empty());
    CHECK(insertTexts(matcher.complete("wangfei", 8)) == std::vector<std::string>{"\"王菲\""});
    CHECK(matcher.complete("Alpha", 8).empty());
    CHECK(insertTexts(matcher.complete("Tune", 8)) == std::vector<std::string>{"\"Bravo Tune\""});
  }

  TEST_CASE("QuickFilterMatcher - a published insertion adds a second match to the same prefix")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("Alpha Song");
    auto changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto matcher = QuickFilterMatcher{service};
    REQUIRE(insertTexts(matcher.complete("alp", 8)) == std::vector<std::string>{"\"Alpha Song\""});

    addTrackAndPublish(fixture.library(), changes, library::test::TrackSpec{.title = "Alpine Song"});

    CHECK(insertTexts(matcher.complete("alp", 8)) == std::vector<std::string>{"\"Alpha Song\"", "\"Alpine Song\""});
  }

  TEST_CASE("QuickFilterMatcher - clients share literal and alias turns but retire their subscriptions independently",
            "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto const withNul = std::string{"周\0杰", 7};
    fixture.addTrack(
      library::test::TrackSpec{.title = "Zhou Direct", .artist = "周杰倫", .album = "Live Zhou", .tags = {"周杰倫"}});
    fixture.addTrack(library::test::TrackSpec{
      .title = withNul,
      .artist = "王菲1234567890",
      .album = "王菲1234567891",
      .albumArtist = "Field Album Artist",
      .genre = "Field Genre",
      .composer = "Field Composer",
      .work = "Field Work",
    });
    auto executor = ManualExecutor{};
    auto const changes = makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 2};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &runtime};
    service.enableQuickPreparation(i18n::createIcuCompletionAliasPolicy());
    auto first = QuickFilterMatcher{service};
    auto second = QuickFilterMatcher{service};
    auto results = std::vector<QuickFilterMatches>{};
    auto aliasOnly = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(first.query("zhou", 8)); });
    auto retiring = service.onQuickReady([&] { aliasOnly.push_back(second.query("zhoujie", 8)); });

    auto const pending = first.query("zhou", 8);
    CHECK(pending.status.isPending());
    CHECK(pending.items.empty());
    CHECK(second.query("zhoujie", 8).status.isPending());
    auto const synchronous = first.complete("zhou", 8);
    CHECK(insertTexts(synchronous) == std::vector<std::string>{"\"Zhou Direct\"", "\"Live Zhou\"", "\"周杰倫\""});

    REQUIRE(executor.tryDrainUntil([&] { return !results.empty(); }));
    CHECK(results.front().status.isPending());
    CHECK(insertTexts(results.front().items) == std::vector<std::string>{"\"Zhou Direct\"", "\"Live Zhou\""});
    REQUIRE(aliasOnly.size() == 1);
    CHECK(aliasOnly.front().status.isPending());
    CHECK(aliasOnly.front().items.empty());
    auto const capped = second.query("zhou", 1);
    CHECK(capped.status.isDefinitive());
    CHECK(insertTexts(capped.items) == std::vector<std::string>{"\"Zhou Direct\""});
    CHECK(second.query("zh", 8).status.isDefinitive());
    retiring.reset();

    REQUIRE(executor.tryDrainUntil([&] { return !results.back().status.isPending(); }));
    CHECK(results.size() == 2);
    CHECK(aliasOnly.size() == 1);
    auto const& ready = results.back();
    CHECK(ready.status.isDefinitive());
    REQUIRE(ready.items.size() == 3);
    CHECK(insertTexts(ready.items) == insertTexts(synchronous));
    checkCompletionItem(ready.items.back(), "周杰倫", "\"周杰倫\"", CompletionDetailKind::Frequency, 2, 2);
    auto const literal = second.query(withNul, 8);
    REQUIRE(literal.items.size() == 1);
    CHECK(literal.items.front().displayText == withNul);
    CHECK(
      insertTexts(second.query("field", 8).items) ==
      std::vector<std::string>{"\"Field Album Artist\"", "\"Field Composer\"", "\"Field Genre\"", "\"Field Work\""});
    CHECK(insertTexts(second.query("wangfei1234567891", 8).items) == std::vector<std::string>{"\"王菲1234567891\""});
    CHECK(second.query("wangfei1234567892", 8).items.empty());
  }

  TEST_CASE("QuickFilterMatcher - a read ahead of publication waits for the applied revision", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 1};
    auto service = CompletionService{fixture.library(), changes, nullptr, nullptr, &runtime};
    service.enableQuickPreparation(nullptr);
    auto matcher = QuickFilterMatcher{service};
    auto results = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(matcher.query("ahead", 8)); });

    auto const id = fixture.addTrack("Ahead");
    REQUIRE(matcher.query("ahead", 8).status.isPending());
    REQUIRE(executor.tryWaitUntilQueued());
    REQUIRE(executor.tryRunOne());
    CHECK(results.empty());
    auto const pending = matcher.query("ahead", 8);
    CHECK(pending.status.isPending());
    CHECK(pending.items.empty());

    LibraryChangesAccess::publish(changes, {.libraryRevision = changes.appliedRevision() + 1, .tracksInserted = {id}});
    REQUIRE(executor.tryDrainUntil([&] { return !results.empty(); }));
    CHECK(results.front().status.isDefinitive());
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
    auto service = CompletionService{fixture.library(), changes, nullptr, nullptr, &runtime};
    service.enableQuickPreparation(nullptr);
    auto matcher = QuickFilterMatcher{service};
    query = [&] { return matcher.query("blue", 8); };
    auto results = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(query()); });
    REQUIRE(query().status.isPending());
    REQUIRE(executor.tryDrainUntil([&] { return !results.empty(); }));
    REQUIRE(results.front().status.isDefinitive());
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

    SECTION("Reset without track IDs")
    {
      fixture.updateTrack(id, [](library::test::TrackSpec& spec) { spec.title = "Blue Water"; });
      auto const revision = fixture.library().libraryRevision(fixture.library().readTransaction());
      LibraryChangesAccess::publish(changes, {.libraryRevision = revision, .libraryReset = true});
      publication.runUntilIdle();
      expected = {"\"Blue Water\""};
    }

    CAPTURE(stopBeforeWakeup);
    CHECK(during.status.isPending());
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
    CHECK(results.front().status.isDefinitive());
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
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &runtime};
    service.enableQuickPreparation(i18n::createIcuCompletionAliasPolicy());
    auto matcher = QuickFilterMatcher{service};
    auto results = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(matcher.query("zhou", 8)); });
    REQUIRE(matcher.query("zhou", 8).status.isPending());
    REQUIRE(executor.tryWaitUntilQueued());

    SECTION("Literal publication queued")
    {
      CHECK(results.empty());
    }

    SECTION("Alias publication queued")
    {
      REQUIRE(executor.tryRunOne());
      REQUIRE(results.size() == 1);
      REQUIRE(results.front().status.isPending());
      results.clear();
      REQUIRE(executor.tryWaitUntilQueued());
    }

    addTrackAndPublish(
      fixture.library(), changes, library::test::TrackSpec{.title = "Zhou Live", .artist = "周杰倫"}, publication);
    auto const pending = matcher.query("zhou", 8);
    CHECK(pending.status.isPending());
    CHECK(pending.items.empty());
    REQUIRE(executor.tryDrainUntil([&] { return !results.empty() && !results.back().status.isPending(); }));
    CHECK(results.back().status.isDefinitive());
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
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &runtime};
    service.enableQuickPreparation(std::make_unique<GatedPolicy>(gate));
    auto matcher = QuickFilterMatcher{service};
    auto results = std::vector<QuickFilterMatches>{};
    auto const subscription = service.onQuickReady([&] { results.push_back(matcher.query("zhou", 8)); });
    auto releaseGuard = utility::ScopedRegistration{[&] { gate.barrier.release(); }};
    REQUIRE(matcher.query("zhou", 8).status.isPending());
    REQUIRE(executor.tryDrainUntil([&] { return gate.active.load() || gate.ranOnOwner; }));
    REQUIRE_FALSE(gate.ranOnOwner);
    REQUIRE(results.size() == 1);
    REQUIRE(results.front().status.isPending());

    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "周迅"}));
    // With one worker held in the policy, the other must pass this checkpoint without publishing a replacement.
    runtime.spawn(runtime.resumeOnWorkerAsync()).get();
    executor.runUntilIdle();
    REQUIRE(results.size() == 1);
    CHECK_FALSE(gate.overlap.load());
    releaseGuard.reset();

    REQUIRE(executor.tryDrainUntil([&] { return !results.back().status.isPending(); }));
    CHECK(results.back().status.isDefinitive());
    CHECK_FALSE(gate.ranOnOwner);
    CHECK_FALSE(gate.overlap.load());
    REQUIRE(results.size() == 3);
    CHECK(results[1].status.isPending());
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
      auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &runtime};
      service.enableQuickPreparation(i18n::createIcuCompletionAliasPolicy());
      subscription = service.onQuickReady([&] { ++notifications; });
      auto matcher = QuickFilterMatcher{service};
      REQUIRE(matcher.query("zhou", 8).status.isPending());
      REQUIRE(executor.tryWaitUntilQueued());

      SECTION("Destroy with a literal result queued")
      {
        CHECK(notifications == 0);
      }

      SECTION("Stop from the literal readiness observer")
      {
        auto literal = QuickFilterMatches{};
        auto const stop = service.onQuickReady(
          [&]
          {
            literal = matcher.query("zhou", 8);
            service.stopQuickPreparation();
          });
        bool notifiedAfterStop = false;
        auto const later = service.onQuickReady([&] { notifiedAfterStop = true; });
        REQUIRE(executor.tryRunOne());
        CHECK(literal.status.isPending());
        CHECK(insertTexts(literal.items) == std::vector<std::string>{"\"Zhou Live\""});
        CHECK_FALSE(notifiedAfterStop);
        REQUIRE(notifications == 1);
        notifications = 0;
        auto const stopped = matcher.query("zhou", 8);
        CHECK(stopped.status.isDefinitive());
        CHECK(stopped.items.empty());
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
        CHECK(stopped.status.isDefinitive());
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
      FailSecondPolicy(Error::Code failure, std::atomic<std::size_t>& calls)
        : _failure{failure}, _calls{calls}
      {
      }

      bool canHaveAliases(std::string_view text) const noexcept override { return text == "周杰倫" || text == "周迅"; }

      Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view text) const override
      {
        if (++_calls == 2)
        {
          output = {"incomplete"};
          return makeError(_failure, "Transform unavailable");
        }

        output = {text == "周杰倫" ? "zhoujielun" : "zhouxun"};
        return {};
      }

    private:
      Error::Code _failure;
      std::atomic<std::size_t>& _calls;
    };

    auto const failure = GENERATE(Error::Code::InitFailed, Error::Code::ResourceExhausted);
    CAPTURE(failure);
    auto calls = std::atomic<std::size_t>{0};
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Zhou Live", .artist = "周杰倫", .album = "周迅"});
    auto const id = fixture.addTrack("Before");
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes, executor};
    auto runtime = async::Runtime{executor, 1};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &runtime};
    service.enableQuickPreparation(std::make_unique<FailSecondPolicy>(failure, calls));
    auto matcher = QuickFilterMatcher{service};
    auto const settle = [&]
    {
      auto matches = matcher.query("zhou", 8);
      REQUIRE(matches.status.isPending());
      auto const subscription = service.onQuickReady([&] { matches = matcher.query("zhou", 8); });
      REQUIRE(executor.tryDrainUntil([&] { return !matches.status.isPending(); }));
      return matches;
    };

    auto const failed = settle();
    CHECK_FALSE(failed.status.isPending());
    CHECK(failed.status.aliasError() == failure);
    CHECK(calls.load() == 2);
    CHECK(insertTexts(failed.items) == std::vector<std::string>{"\"Zhou Live\""});
    CHECK(matcher.query("incomplete", 8).items.empty());
    CHECK(matcher.query("zh", 8).status.isDefinitive());

    auto const checkRecovery = [&]
    {
      auto const recovered = settle();
      CHECK(recovered.status.isDefinitive());
      CHECK(insertTexts(recovered.items) == std::vector<std::string>{"\"Zhou Live\"", "\"周杰倫\"", "\"周迅\""});
      CHECK(matcher.query("incomplete", 8).items.empty());
      CHECK(calls.load() == (failure == Error::Code::ResourceExhausted ? 4U : 3U));
    };

    SECTION("Reset")
    {
      addTrackAndPublishReset(fixture.library(), changes, library::test::TrackSpec{.title = "Other"}, executor);
      checkRecovery();
    }

    SECTION("Title edit after a failed build")
    {
      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "After"}));
      checkRecovery();
      CHECK(matcher.query("before", 8).items.empty());
      CHECK(insertTexts(matcher.query("after", 8).items) == std::vector<std::string>{"\"After\""});
    }
  }

  TEST_CASE("QuickFilterMatcher - oversized requests return the 64 highest ranked matches", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto spec = library::test::TrackSpec{.title = "Session 65"};

    for (std::size_t number = 1; number <= 65; ++number)
    {
      spec.tags.push_back(std::format("Session {:02}", number));
    }

    fixture.addTrack(spec);
    auto executor = ManualExecutor{};
    auto const changes = makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 1};
    auto service = CompletionService{fixture.library(), changes, nullptr, nullptr, &runtime};
    service.enableQuickPreparation(nullptr);
    auto matcher = QuickFilterMatcher{service};
    auto const checkRanked = [&](std::vector<CompletionItem> const& items)
    {
      REQUIRE(items.size() == 64);
      checkCompletionItem(items.front(), "Session 65", "\"Session 65\"", CompletionDetailKind::Frequency, 2, 0);
      checkCompletionItem(items.back(), "Session 63", "\"Session 63\"", CompletionDetailKind::Frequency, 1, 63);
      CHECK(std::ranges::equal(
        std::span{items}.subspan(1), std::span{spec.tags}.first(63), {}, &CompletionItem::displayText));
    };

    checkRanked(matcher.complete("session", 65));
    checkRanked(awaitPreparedMatches(executor, service, matcher, "session", 65).items);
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

    constexpr auto kArtist = std::array{TrackField::Artist};
    auto const artists = service.aggregateValues({.fields = kArtist});
    REQUIRE(artists.size() == 1);
    REQUIRE(artists.front().value == "Blue Nile");

    CHECK(insertTexts(matcher.complete("blue", 3)) == expected);
    CHECK(insertTexts(matcher.complete("note", 1)) == std::vector<std::string>{"\"Blue Note\""});
  }
} // namespace ao::rt::test
