// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/completion/QuickFilterMatcher.h>

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/test/completion/CompletionTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "runtime/testing/library/LibraryChangesTestAccess.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/WriteTransaction.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/LibraryAuthoring.h>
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
#include <cstdint>
#include <format>
#include <functional>
#include <initializer_list>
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

  TEST_CASE("QuickFilterMatcher - bounded title edits repair a ready index and rebuilds restore repair eligibility",
            "[concurrency]")
  {
    enum class Preparation : std::uint8_t
    {
      Repair,
      Rebuild,
    };

    struct Calls final
    {
      std::atomic<std::size_t> sentinelChecks{0};
      std::atomic<std::size_t> originalDerivations{0};
    };

    class WorkerPolicy final : public CompletionAliasPolicy
    {
    public:
      explicit WorkerPolicy(Calls& calls)
        : _calls{calls}
      {
      }

      bool canHaveAliases(std::string_view text) const noexcept override
      {
        if (text == "王菲")
        {
          ++_calls.sentinelChecks;
        }

        return _icuPtr->canHaveAliases(text);
      }

      Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view text) const override
      {
        if (text == "周杰倫1234567890 Comet")
        {
          ++_calls.originalDerivations;
        }

        return _icuPtr->makeAliasesInto(output, text);
      }

    private:
      Calls& _calls;
      std::unique_ptr<CompletionAliasPolicy> _icuPtr = i18n::createIcuCompletionAliasPolicy();
    };

    auto fixture = MusicLibraryFixture{};
    auto const direct =
      fixture.addTrack(library::test::TrackSpec{.title = "Zhou Direct", .artist = "王菲", .album = "Another Zhou"});
    auto const id = fixture.addTrack(library::test::TrackSpec{.title = "周杰倫1234567890 Comet", .artist = "Before"});
    // Folded alpha sorts before Session in the direct index but loses the raw-text word tie.
    auto const radio = fixture.addTrack(library::test::TrackSpec{
      .title = "alpha LiveBroadcastMixRadio",
      .artist = "alpha LiveBroadcastMixRadio",
      .tags = {"Live Direct"},
    });
    auto sessions = std::array<TrackId, 257>{};
    auto transaction = library::test::writeTransaction(fixture.library());
    REQUIRE(transaction.apply(
      [&](library::LibraryWrite& write) -> Result<>
      {
        // Rotate the titles so 000 and 256 share a full word block after the two-vote Radio cutoff.
        for (std::size_t index = 0; index < sessions.size(); ++index)
        {
          auto const number = (index + 64) % sessions.size();
          sessions[number] =
            library::test::addTrack(fixture.library(),
                                    write,
                                    library::test::TrackSpec{
                                      .title = std::format("Session {:03} LiveBroadcastMixStudio", number),
                                      .uri = std::format("{}.flac", number),
                                    });
        }

        return {};
      }));
    REQUIRE(transaction.commit());

    auto publication = ManualExecutor{};
    auto changes = makeLibraryChanges(publication, fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes, publication};
    auto executor = ManualExecutor{};
    auto calls = Calls{};
    auto runtime = async::Runtime{executor, 1};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &runtime};
    service.enableQuickPreparation(std::make_unique<WorkerPolicy>(calls));
    auto matcher = QuickFilterMatcher{service};
    auto const checkReady =
      [&](Preparation expected, std::initializer_list<std::string_view> prefixes, std::size_t limit = 8)
    {
      CAPTURE(prefixes);
      auto const matches = awaitPreparedMatches(executor, service, matcher, "wangfei", 8);
      CHECK(insertTexts(matches.items) == std::vector<std::string>{"\"王菲\""});
      auto const observed = calls.sentinelChecks.exchange(0) == 0 ? Preparation::Repair : Preparation::Rebuild;
      CHECK(observed == expected);

      auto freshService = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
      auto fresh = QuickFilterMatcher{freshService};

      for (auto const prefix : prefixes)
      {
        CAPTURE(prefix, limit);
        auto const ready = matcher.query(prefix, limit);
        REQUIRE(ready.status.isDefinitive());
        auto const reference = fresh.complete(prefix, limit);
        REQUIRE(ready.items.size() == reference.size());

        for (std::size_t index = 0; index < reference.size(); ++index)
        {
          auto const& item = reference[index];
          checkCompletionItem(
            ready.items[index], item.displayText, item.insertText, item.detail.kind, item.detail.frequency, item.rank);
        }
      }
    };
    checkReady(Preparation::Rebuild, {"zhou", "comet", "session"});
    REQUIRE(calls.originalDerivations.load() == 1);

    SECTION("A title transferred to a later track keeps its long alias across repairs or fallback")
    {
      auto const repairBetweenEdits = GENERATE(false, true);
      CAPTURE(repairBetweenEdits);
      auto const checkAlias = [&](std::uint32_t votes)
      {
        auto const alias = matcher.query("zhoujielun1234567890", 8);
        REQUIRE(alias.items.size() == 1);
        checkCompletionItem(alias.items.front(),
                            "周杰倫1234567890 Comet",
                            "\"周杰倫1234567890 Comet\"",
                            CompletionDetailKind::Frequency,
                            votes,
                            0);
        CHECK(calls.originalDerivations.load() == 1);
      };
      auto const later = sessions.front();
      REQUIRE(id < later);
      REQUIRE(commands.updateMetadata(std::array{later}, MetadataPatch{.optTitle = "周杰倫1234567890 Comet"}));

      if (repairBetweenEdits)
      {
        checkReady(Preparation::Repair, {"session 000", "comet"});
        checkAlias(2);
      }

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "Quiet Harbor"}));
      checkReady(repairBetweenEdits ? Preparation::Repair : Preparation::Rebuild, {"session 000", "harbor", "comet"});
      checkAlias(1);
    }

    SECTION("A pending title repair waits for publication of a later commit")
    {
      auto const publishFirst = GENERATE(false, true);
      CAPTURE(publishFirst);
      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "Quiet Harbor"}));
      auto const revision = changes.appliedRevision();
      auto const completedPtr = std::make_shared<std::atomic_bool>(false);
      auto results = std::vector<QuickFilterMatches>{};
      auto const subscription = service.onQuickReady([&] { results.push_back(matcher.query("harbor", 8)); });
      auto const settlePublication = [&]
      {
        REQUIRE(publication.tryWaitUntilQueued());
        REQUIRE(fixture.library().libraryRevision(fixture.library().readTransaction()) == revision + 1);
        REQUIRE(changes.appliedRevision() == revision);
        auto const pending = matcher.query("harbor", 8);
        CHECK(pending.status.isPending());
        CHECK(pending.items.empty());
        REQUIRE(executor.tryWaitUntilQueued());

        if (!publishFirst)
        {
          REQUIRE(executor.tryRunOne());
        }

        CHECK(results.empty());
        REQUIRE(publication.tryDrainUntil([&] { return completedPtr->load(); }));
        REQUIRE(changes.appliedRevision() == revision + 1);
        REQUIRE(executor.tryDrainUntil([&] { return !results.empty() && !results.back().status.isPending(); }));
        CHECK(results.back().status.isDefinitive());
        CHECK(matcher.query("comet", 8).items.empty());
      };

      SECTION("A List creation preserves incremental repair")
      {
        auto future = commands.runtime().spawn(
          flagCompletionAsync(completedPtr, commands.commands().createListAsync(ListDraft{.name = "Favorites"})));
        settlePublication();
        REQUIRE(future.get());
        CHECK(insertTexts(results.back().items) == std::vector<std::string>{"\"Quiet Harbor\""});
        CHECK(calls.sentinelChecks.load() == 0);
      }

      SECTION("A second title edit is visible alongside the first")
      {
        auto future = commands.runtime().spawn(
          flagCompletionAsync(completedPtr,
                              commands.commands().updateMetadataAsync(
                                commands.bind(std::array{direct}), MetadataPatch{.optTitle = "Harbor Lights"})));
        settlePublication();
        auto const updateRes = future.get();
        REQUIRE(updateRes);
        REQUIRE(updateRes->status == AuthoringStatus::Applied);
        CHECK(insertTexts(results.back().items) == std::vector<std::string>{"\"Harbor Lights\"", "\"Quiet Harbor\""});
        CHECK(matcher.query("zhou direct", 8).items.empty());
      }
    }

    SECTION("Retired words and long literal and alias keys disappear until their title returns")
    {
      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "周杰倫1234567891 Meteor"}));
      checkReady(Preparation::Repair,
                 {
                   "zhou",
                   "comet",
                   "meteor",
                   "周杰倫1234567890",
                   "周杰倫1234567891",
                   "zhoujielun1234567890",
                   "zhoujielun1234567891",
                 });
      CHECK(insertTexts(matcher.query("zhoujielun1234567891", 8).items) ==
            std::vector<std::string>{"\"周杰倫1234567891 Meteor\""});

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = ""}));
      checkReady(Preparation::Repair, {"zhou", "meteor", "周杰倫", "zhoujielun"});

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "周杰倫1234567890 Comet"}));
      checkReady(Preparation::Rebuild, {"zhou", "comet", "zhoujielun1234567890"});
      CHECK(calls.originalDerivations.load() == 2);

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optArtist = "After"}));
      checkReady(Preparation::Rebuild, {"before", "after", "zhou"});
      CHECK(calls.originalDerivations.load() == 2);

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "Transient"}));
      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "Bright Moon"}));
      checkReady(Preparation::Repair, {"after", "transient", "moon", "comet", "zhou"});

      REQUIRE(commands.runTask(commands.commands().deleteTrackAsync(id)));
      checkReady(Preparation::Rebuild, {"after", "moon"});
    }

    SECTION("Pending edits repair together unless a later track changes dictionary votes")
    {
      auto const later = sessions.front();
      REQUIRE(id < later);
      CHECK(insertTexts(matcher.query("livebroadcastmixstudio", 1).items) ==
            std::vector<std::string>{"\"Session 000 LiveBroadcastMixStudio\""});

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "周迅"}));
      REQUIRE(commands.updateMetadata(std::array{later}, MetadataPatch{.optTitle = "Quiet Harbor"}));
      checkReady(Preparation::Repair, {"周", "zhoujielun", "comet", "session 000", "zhouxun", "harbor"});
      CHECK(insertTexts(matcher.query("liVEbroadcastmixSTUDIO", 1).items) ==
            std::vector<std::string>{"\"Session 001 LiveBroadcastMixStudio\""});

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "First Light"}));
      REQUIRE(
        commands.updateMetadata(std::array{later}, MetadataPatch{.optTitle = "Evening Star", .optArtist = "Orchid"}));
      checkReady(Preparation::Rebuild, {"zhouxun", "harbor", "light", "star", "artist", "orchid"});

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "Final Dawn"}));
      checkReady(Preparation::Repair, {"light", "dawn", "star", "orchid"});
    }

    SECTION("A title sharing a folded key with more than 4096 values requires a rebuild")
    {
      auto tags = std::vector<std::string>{};

      for (std::size_t index = 0; index < 4097; ++index)
      {
        tags.push_back(std::format("PackedValueGroup{:04}", index));
      }

      REQUIRE(commands.editTags(std::array{sessions.front()}, tags, {}));
      checkReady(Preparation::Rebuild, {"packedvaluegroup4096"});

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "packedvaluegroup4096"}));
      checkReady(Preparation::Rebuild, {"comet", "packedvaluegroup4096"});
      CHECK(insertTexts(matcher.query("packedvaluegroup4096", 8).items) ==
            std::vector<std::string>{"\"PackedValueGroup4096\"", "\"packedvaluegroup4096\""});
    }

    SECTION("A late block overtakes the cutoff then loses its extra vote")
    {
      REQUIRE(
        commands.updateMetadata(std::array{id, direct}, MetadataPatch{.optTitle = "Encore LiveBroadcastMixStudio"}));
      checkReady(Preparation::Repair, {"live", "livebroadcastmixradio"}, 2);
      CHECK(insertTexts(matcher.query("live", 2).items) ==
            std::vector<std::string>{"\"Live Direct\"", "\"Encore LiveBroadcastMixStudio\""});

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "Session 256 LiveBroadcastMixStudio"}));
      checkReady(Preparation::Repair, {"session", "liveBroadcastMix"}, 1);
      auto const promoted = std::vector<std::string>{"\"Session 256 LiveBroadcastMixStudio\""};
      CHECK(insertTexts(matcher.query("session", 1).items) == promoted);
      CHECK(insertTexts(matcher.query("liveBroadcastMix", 1).items) == promoted);

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = ""}));
      checkReady(Preparation::Repair, {"session", "session 256", "liveBroadcastMix"}, 1);
      CHECK(insertTexts(matcher.query("session", 1).items) ==
            std::vector<std::string>{"\"Session 000 LiveBroadcastMixStudio\""});

      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "周迅"}));
      checkReady(Preparation::Repair, {"周迅", "zhouxun", "session 256"});
      CHECK(insertTexts(matcher.query("zhouxun", 8).items) == std::vector<std::string>{"\"周迅\""});
    }

    SECTION("More than 256 pending IDs require a rebuild even without title changes")
    {
      auto const updateRes = commands.updateMetadata(sessions, MetadataPatch{.optYear = 2021});
      REQUIRE(updateRes);
      REQUIRE(updateRes->changes.size() == sessions.size());
      checkReady(Preparation::Rebuild, {"session"});
    }

    SECTION("Changed title bytes accumulate across repairs up to exactly one MiB")
    {
      // Each intermediate title is added and retired: 11 (Zhou Direct) + 16 * 65,535 + 5 (Limit) = 1 MiB.
      for (auto const letter : std::string_view{"ABCDEFGH"})
      {
        REQUIRE(commands.updateMetadata(std::array{direct}, MetadataPatch{.optTitle = std::string(65'535, letter)}));
        checkReady(Preparation::Repair, {});
      }

      REQUIRE(commands.updateMetadata(std::array{direct}, MetadataPatch{.optTitle = "Limit"}));
      checkReady(Preparation::Repair, {"limit", "zhou direct"});

      // The artist still votes for Radio, so only the new byte is charged.
      REQUIRE(commands.updateMetadata(std::array{radio}, MetadataPatch{.optTitle = "X"}));
      checkReady(Preparation::Rebuild, {"x", "livebroadcastmixradio"});
    }

    SECTION("The 256 changed terms accumulate across otherwise repairable batches")
    {
      // 255 retirements plus one new title exhaust the budget. The next retirement crosses it.
      REQUIRE(commands.updateMetadata(std::span{sessions}.first(255), MetadataPatch{.optTitle = "Group Edition"}));
      checkReady(Preparation::Repair, {"session", "group", "edition"});
      REQUIRE(commands.updateMetadata(std::array{sessions[255]}, MetadataPatch{.optTitle = "Group Edition"}));
      checkReady(Preparation::Rebuild, {"session", "group", "edition"});

      REQUIRE(commands.updateMetadata(std::array{sessions.front()}, MetadataPatch{.optTitle = "Group Solo"}));
      checkReady(Preparation::Repair, {"group", "solo"});
    }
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
      std::atomic_bool checkedOther{false};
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

        if (text == "Other")
        {
          _gate.checkedOther.store(true);
        }

        return text == "周杰倫" || text == "周迅";
      }

      Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view text) const override
      {
        if (_gate.owner.isCurrent())
        {
          _gate.ranOnOwner = true;
          return makeFailure(Error::Code::InvalidState, "Alias derivation ran on the owner");
        }

        if (_gate.active.exchange(true))
        {
          _gate.overlap.store(true);
          return makeFailure(Error::Code::InvalidState, "Concurrent alias derivation");
        }

        _gate.barrier.wait();
        output = {text == "周杰倫" ? "zhoujielun" : "zhouxun"};
        _gate.active.store(false);
        return {};
      }

    private:
      Gate& _gate;
    };

    auto const repair = GENERATE(false, true);
    CAPTURE(repair);
    auto const deadline = ScopedTestDeadline{};
    auto fixture = MusicLibraryFixture{};
    auto const other = fixture.addTrack("Other");
    auto const id = fixture.addTrack(repair ? "Before" : "周杰倫");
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

    if (repair)
    {
      REQUIRE(matcher.query("zhou", 8).status.isPending());
      REQUIRE(executor.tryDrainUntil([&] { return !results.empty() && !results.back().status.isPending(); }));
      REQUIRE(results.back().status.isDefinitive());
      REQUIRE(gate.checkedOther.exchange(false));
      results.clear();
      REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "周杰倫"}));
    }

    REQUIRE(matcher.query("zhou", 8).status.isPending());
    REQUIRE(executor.tryDrainUntil([&] { return gate.active.load() || gate.ranOnOwner; }));
    REQUIRE_FALSE(gate.ranOnOwner);
    REQUIRE(results.size() == 1);
    REQUIRE(results.front().status.isPending());

    CHECK(gate.checkedOther.load() == !repair);
    REQUIRE(commands.updateMetadata(std::array{repair ? other : id}, MetadataPatch{.optTitle = "周迅"}));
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

    if (repair)
    {
      CHECK(insertTexts(results.back().items) == std::vector<std::string>{"\"周杰倫\"", "\"周迅\""});
      CHECK(matcher.query("before", 8).items.empty());
      CHECK(matcher.query("other", 8).items.empty());
    }
    else
    {
      CHECK(insertTexts(results.back().items) == std::vector<std::string>{"\"周迅\""});
    }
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
    struct Calls final
    {
      std::atomic<std::size_t> derivations{0};
      std::atomic_bool checkedUnchangedTitle{false};
    };

    class FailSecondPolicy final : public CompletionAliasPolicy
    {
    public:
      FailSecondPolicy(Error::Code failure, Calls& calls)
        : _failure{failure}, _calls{calls}
      {
      }

      bool canHaveAliases(std::string_view text) const noexcept override
      {
        if (text == "Zhou Live")
        {
          _calls.checkedUnchangedTitle.store(true);
        }

        return text == "周杰倫" || text == "周迅";
      }

      Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view text) const override
      {
        if (++_calls.derivations == 2)
        {
          output = {"incomplete"};
          return makeFailure(_failure, "Transform unavailable");
        }

        output = {text == "周杰倫" ? "zhoujielun" : "zhouxun"};
        return {};
      }

    private:
      Error::Code _failure;
      Calls& _calls;
    };

    auto const failure = GENERATE(Error::Code::InitFailed, Error::Code::ResourceExhausted);
    auto const repair = GENERATE(false, true);
    CAPTURE(failure, repair);
    auto calls = Calls{};
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Zhou Live", .artist = "周杰倫"});
    auto const target = fixture.addTrack(repair ? "Retiring" : "周迅");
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

    if (repair)
    {
      auto const warm = settle();
      REQUIRE(warm.status.isDefinitive());
      REQUIRE(insertTexts(warm.items) == std::vector<std::string>{"\"Zhou Live\"", "\"周杰倫\""});
      REQUIRE(calls.checkedUnchangedTitle.exchange(false));
      REQUIRE(commands.updateMetadata(std::array{target}, MetadataPatch{.optTitle = "周迅"}));
    }

    auto const failed = settle();
    CHECK_FALSE(failed.status.isPending());
    CHECK(failed.status.aliasError() == failure);
    CHECK(calls.derivations.load() == 2);
    CHECK(calls.checkedUnchangedTitle.exchange(false) == !repair);
    CHECK(insertTexts(failed.items) == std::vector<std::string>{"\"Zhou Live\""});
    CHECK(insertTexts(matcher.query("周迅", 8).items) == std::vector<std::string>{"\"周迅\""});
    CHECK(matcher.query("retiring", 8).items.empty());
    CHECK(matcher.query("incomplete", 8).items.empty());
    CHECK(matcher.query("zh", 8).status.isDefinitive());

    auto const checkRecovery = [&]
    {
      auto const recovered = settle();
      CHECK(recovered.status.isDefinitive());
      CHECK(insertTexts(recovered.items) == std::vector<std::string>{"\"Zhou Live\"", "\"周杰倫\"", "\"周迅\""});
      CHECK(matcher.query("incomplete", 8).items.empty());
      CHECK(calls.checkedUnchangedTitle.load());
      CHECK(calls.derivations.load() == (failure == Error::Code::ResourceExhausted ? 4U : 3U));
    };

    if (!repair)
    {
      SECTION("Reset")
      {
        addTrackAndPublishReset(fixture.library(), changes, library::test::TrackSpec{.title = "Other"}, executor);
        checkRecovery();
      }
    }

    SECTION("Title edit after failed alias derivation")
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

  TEST_CASE("QuickFilterMatcher - prepared word fallback keeps short prefixes and follows repaired titles",
            "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto const probe = std::string{"Tail -Éc"} + '\0' + "Ho";
    auto edges = std::vector<std::string>{};
    auto id = kInvalidTrackId;
    auto transaction = library::test::writeTransaction(fixture.library());
    REQUIRE(transaction.apply(
      [&](library::LibraryWrite& write) -> Result<>
      {
        // At 32 keys per title the table fills before the probe. End with 64 single-word titles
        // so the final partial block's summary rejects both words appended by repair.
        constexpr std::size_t kProbeIndex = 22'220;
        for (std::size_t i = 0; i <= kProbeIndex + 64; ++i)
        {
          auto spec = library::test::makeEmptyTrackSpec(std::format("{}.flac", i));

          if (i == kProbeIndex)
          {
            spec.title = probe;
            id = library::test::addTrack(fixture.library(), write, spec);
            continue;
          }

          spec.title = std::format("{:05}", i);

          if (i < kProbeIndex)
          {
            spec.title += "-a-b-c-d-e-f-g-h-i-j-k-l-m-n-o-p-q-r-s-t-u-v-w-x-y-z-0-1-2-3-4-5";
          }

          // The 33rd word needs an exception at both ends of a group and the start of the next.
          if (i == 0 || i == 31 || i == 32)
          {
            spec.title += "-Boundary";
            edges.push_back(spec.title);
          }

          library::test::addTrack(fixture.library(), write, spec);
        }

        return {};
      }));
    REQUIRE(transaction.commit());

    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes, executor};
    auto service = CompletionService{fixture.library(), changes, nullptr, nullptr, &commands.runtime()};
    service.enableQuickPreparation(nullptr);
    auto matcher = QuickFilterMatcher{service};
    auto const settle = [&](std::string_view prefix)
    { return awaitPreparedMatches(executor, service, matcher, prefix, 8); };
    CHECK(std::ranges::equal(settle("boundary").items, edges, {}, &CompletionItem::displayText));

    for (auto const prefix : std::to_array<std::string_view>({"-", "É", "ÉC", "-ÉC", std::string_view{"ÉC\0h", 5}}))
    {
      CAPTURE(prefix);
      auto const matches = matcher.query(prefix, 8);
      REQUIRE(matches.items.size() == 1);
      CHECK(matches.items.front().displayText == probe);
    }

    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "New Horizon"}));
    CHECK(insertTexts(settle("horizon").items) == std::vector<std::string>{"\"New Horizon\""});
    CHECK(matcher.query("ÉC", 8).items.empty());
    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "New Zenith"}));
    CHECK(insertTexts(settle("zenith").items) == std::vector<std::string>{"\"New Zenith\""});
    CHECK(matcher.query("horizon", 8).items.empty());

    // Changing a dictionary vote rebuilds the same fixture with an always-scan final block.
    auto const artist = std::string(65'537, 'X') + " ~Remote";
    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optArtist = artist}));
    auto const distant = settle("~remot");
    REQUIRE(distant.items.size() == 1);
    CHECK(distant.items.front().displayText == artist);
  }
} // namespace ao::rt::test
