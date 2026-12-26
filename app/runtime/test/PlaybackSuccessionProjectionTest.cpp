// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "audio/testing/EngineTestSupport.h"
#include "runtime/playback/PlaybackSuccession.h"
#include "runtime/test/PlaybackSuccessionBaseTestSupport.h"
#include "runtime/test/PlaybackSuccessionTransportTestSupport.h"
#include "runtime/test/PlaybackTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/audio/Transport.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryCommands.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

namespace ao::rt::test
{
  using playback_succession::navigationRequest;
  using playback_succession::PlaybackSuccessionFixture;

  TEST_CASE("PlaybackSuccession - List reorder updates only the live semantic tuple")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    std::uint32_t changedCount = 0;
    auto const subscription = succession.onChanged([&](PlaybackSuccessionState const&) noexcept { ++changedCount; });
    auto const beforeMove = succession.state();

    auto const movedRes = fixture.moveListOrder(std::array{fixture.thirdTrackId}, fixture.secondTrackId);
    REQUIRE(movedRes);
    REQUIRE(movedRes->status == AuthoringStatus::Applied);

    CHECK(succession.state().currentTrackId == fixture.firstTrackId);
    CHECK(succession.state().optResolvedSuccessor == fixture.thirdTrackId);
    CHECK(succession.state() != beforeMove);
    CHECK(changedCount == 1);
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == fixture.firstTrackId);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);

    auto const noOpRes = fixture.moveListOrder(std::array{fixture.thirdTrackId}, fixture.secondTrackId);
    REQUIRE(noOpRes);
    CHECK(noOpRes->status == AuthoringStatus::NoOp);
    CHECK(succession.state().optResolvedSuccessor == fixture.thirdTrackId);
    CHECK(changedCount == 1);
  }

  TEST_CASE(
    "PlaybackSuccession - pending lookahead survives unrelated edits and publishes the successor's launch title",
    "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = playback_succession::PlaybackSuccessionTransportFixture{
      playback_succession::PlaybackSuccessionTransportFixtureConfig{
        .blockingGatePtr = gatePtr,
        .blockedFileName = "transport-playable-1.flac",
      }};
    auto release = playback_succession::PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    auto& transport = fixture.transport.playbackTransport;
    // Give B a single pending admission, independent of the launch projection's initial reset.
    succession.setRepeatMode(RepeatMode::One);
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    succession.setRepeatMode(RepeatMode::Off);
    REQUIRE(gatePtr->tryWaitForEntry());
    REQUIRE(succession.state().optResolvedSuccessor == fixture.secondTrackId);

    auto const releaseAndAdvance = [&]
    {
      release.release();
      fixture.settleLookaheadPreparation();
      auto optWinner = std::optional<PlaybackTransport::NowPlayingChanged>{};
      auto const sub = transport.onNowPlayingChanged([&](auto const& event) { optWinner = event; });
      REQUIRE(fixture.transport.renderTarget);
      auto output = std::array<std::byte, 4096>{};
      REQUIRE(tryDriveRenderUntil(
        *fixture.transport.renderTarget, fixture.transport.executor, output, [&] { return optWinner.has_value(); }));
      REQUIRE(optWinner->trackId == fixture.secondTrackId);
      REQUIRE(optWinner->optPreparedNextToken);
    };

    SECTION("an unrelated projection update keeps the pending decoder work")
    {
      auto const editRes = fixture.commandsFixture.updateMetadata(
        std::array{fixture.thirdTrackId}, MetadataPatch{.optTitle = "Edited third"});
      REQUIRE(editRes);
      REQUIRE(editRes->changes.size() == 1);
      REQUIRE(editRes->changes.front().trackId == fixture.thirdTrackId);
      releaseAndAdvance();
      // Only B's original inspection and its output decoder; a restart adds another inspection.
      CHECK(gatePtr->createdPtr->load() == 2);
    }

    SECTION("an edit to the pending successor is reflected in the winning request")
    {
      REQUIRE(fixture.commandsFixture.updateMetadata(
        std::array{fixture.secondTrackId}, MetadataPatch{.optTitle = "Edited second"}));
      releaseAndAdvance();
      CHECK(transport.state().nowPlaying.title == "Edited second");
    }
  }

  TEST_CASE("PlaybackSuccession - pending lookahead cancelled by rejected staging can be prepared on the next update",
            "[concurrency]")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.buildThreeTrackManualView();
    fixture.removePlayableFile(fixture.thirdTrackId);
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    auto& succession = *fixture.successionPtr;
    // Force a new B preparation, then reach Player's synchronous staging without pumping its owner.
    succession.setRepeatMode(RepeatMode::All);
    auto const rejectedRes = fixture.playbackTransport.playTrack(fixture.thirdTrackId, fixture.listId);
    REQUIRE_FALSE(rejectedRes);
    REQUIRE(rejectedRes.error().code == Error::Code::IoError);
    REQUIRE(succession.state().optResolvedSuccessor == fixture.secondTrackId);

    // Without a refresh, the empty slot proves staging cancelled B. A token after the edit
    // must therefore come from a new preparation, not the original one.
    auto const refresh = GENERATE(false, true);

    if (refresh)
    {
      REQUIRE(fixture.commandsFixture.updateMetadata(
        std::array{fixture.thirdTrackId}, MetadataPatch{.optTitle = "Edited third"}));
    }

    // Fence inspection and output preparation on the single worker before checking installation.
    auto& runtime = fixture.asyncRuntime;
    runQueuedTask(runtime, fixture.executor, runtime.resumeOnCallbackExecutorAsync());
    runQueuedTask(runtime, fixture.executor, runtime.resumeOnCallbackExecutorAsync());
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == fixture.firstTrackId);
    CHECK(fixture.playbackTransport.clearPreparedNext().has_value() == refresh);
  }

  TEST_CASE("PlaybackSuccession - shuffle Previous skips history excluded by the captured quick filter")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.buildThreeTrackManualView(TrackListViewConfig{.filterExpression = "$year >= 1990"});
    auto& succession = *fixture.successionPtr;
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    REQUIRE(succession.tryMoveNext());
    REQUIRE(succession.state().currentTrackId == fixture.secondTrackId);
    REQUIRE(succession.tryMoveNext());
    REQUIRE(succession.state().currentTrackId == fixture.thirdTrackId);
    succession.setShuffleMode(ShuffleMode::On);

    REQUIRE(fixture.commandsFixture.updateMetadata(
      std::array{fixture.firstTrackId}, MetadataPatch{.optYear = std::uint16_t{1980}}));
    auto const base = ao::test::requireValue(fixture.sources.acquire(fixture.listId));
    REQUIRE(base->indexOf(fixture.firstTrackId));
    REQUIRE(succession.state().hasPrevious);

    REQUIRE(succession.tryMovePrevious());
    REQUIRE(succession.state().currentTrackId == fixture.secondTrackId);
    CHECK_FALSE(succession.state().hasPrevious);
    CHECK_FALSE(succession.tryMovePrevious());
    CHECK(succession.state().currentTrackId == fixture.secondTrackId);
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == fixture.secondTrackId);
  }

  TEST_CASE("PlaybackSuccession - smart membership changes retain current audio and a gap anchor")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.firstTrackId = fixture.addPlayableTrack("First", 1990);
    fixture.secondTrackId = fixture.addPlayableTrack("Second", 2000);
    fixture.thirdTrackId = fixture.addPlayableTrack("Third", 2010);
    fixture.sources.reloadAllTracks();
    fixture.listId = ao::test::requireValue(fixture.commandsFixture.runTask(
      fixture.commands().createListAsync(ListDraft{.name = "Recent", .expression = "$year >= 2000"})));
    fixture.viewId = ao::test::requireValue(fixture.workspace.navigate(navigationRequest(TrackListViewConfig{
      .listId = fixture.listId,
      .optPresentation =
        TrackPresentationSpec{
          .presetId = CustomPresetId{1},
          .sortBy = {{.field = TrackSortField::Year, .ascending = true}},
        },
    })));
    fixture.successionPtr = std::make_unique<PlaybackSuccession>(fixture.executor,
                                                                 fixture.views,
                                                                 fixture.sources,
                                                                 fixture.libraryFixture.library(),
                                                                 fixture.playbackTransport,
                                                                 fixture.notifications,
                                                                 fixture.asyncRuntime);
    auto& succession = *fixture.successionPtr;
    REQUIRE(fixture.playAndWait(fixture.secondTrackId));
    auto const beforeAddition = succession.state();
    REQUIRE(beforeAddition.optResolvedSuccessor == fixture.thirdTrackId);
    std::uint32_t changedCount = 0;
    auto const subscription = succession.onChanged([&](PlaybackSuccessionState const&) noexcept { ++changedCount; });

    REQUIRE(fixture.commandsFixture.updateMetadata(
      std::array{fixture.firstTrackId}, MetadataPatch{.optYear = std::uint16_t{2005}}));
    auto const afterAddition = succession.state();
    CHECK(afterAddition.currentTrackId == fixture.secondTrackId);
    CHECK(afterAddition.optResolvedSuccessor == fixture.firstTrackId);
    CHECK(afterAddition != beforeAddition);
    CHECK(changedCount == 1);
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == fixture.secondTrackId);

    REQUIRE(fixture.commandsFixture.updateMetadata(
      std::array{fixture.secondTrackId}, MetadataPatch{.optYear = std::uint16_t{1990}}));
    auto const currentRemoved = succession.state();
    CHECK(currentRemoved.sourceState == PlaybackSuccessionSourceState::Live);
    CHECK(currentRemoved.currentTrackId == fixture.secondTrackId);
    CHECK(currentRemoved.optResolvedSuccessor == fixture.firstTrackId);
    CHECK(currentRemoved == afterAddition);
    CHECK(changedCount == 1);
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == fixture.secondTrackId);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSuccession - empty live repeat-one remains navigable until invalidation")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.firstTrackId = fixture.addPlayableTrack("Only");
    fixture.openManualView(std::array{fixture.firstTrackId});
    auto& succession = *fixture.successionPtr;
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    succession.setRepeatMode(RepeatMode::One);

    fixture.removeFromList(std::array{fixture.firstTrackId});
    auto const emptyLive = succession.state();
    CHECK(emptyLive.sourceState == PlaybackSuccessionSourceState::Live);
    CHECK(emptyLive.hasNext);
    CHECK(emptyLive.optResolvedSuccessor == fixture.firstTrackId);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);

    REQUIRE(fixture.commandsFixture.runTask(fixture.commands().deleteListAsync(fixture.listId)));
    auto const invalidated = succession.state();
    CHECK(invalidated.sourceState == PlaybackSuccessionSourceState::Invalidated);
    CHECK_FALSE(invalidated.hasNext);
    CHECK_FALSE(invalidated.optResolvedSuccessor);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);

    succession.tryMoveNext();
    CHECK(succession.state().sourceState == PlaybackSuccessionSourceState::Inactive);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Idle);

    auto const feed = fixture.notifications.feed();
    REQUIRE(feed.entries.size() == 1);
    REQUIRE(std::holds_alternative<NotificationReport>(feed.entries.front().message));
    CHECK(std::get<NotificationReport>(feed.entries.front().message).templateId ==
          NotificationReportTemplate::PlaybackSequenceFinished);
    CHECK(feed.entries.front().severity == NotificationSeverity::Info);
    CHECK(feed.entries.front().lifetime == NotificationLifetime::transient());
  }

  TEST_CASE("PlaybackSuccession - empty live source has no successor with repeat off or all")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.firstTrackId = fixture.addPlayableTrack("Only");
    fixture.openManualView(std::array{fixture.firstTrackId});
    auto& succession = *fixture.successionPtr;
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));

    SECTION("repeat off")
    {
      REQUIRE(succession.state().repeat == RepeatMode::Off);
    }

    SECTION("repeat all")
    {
      succession.setRepeatMode(RepeatMode::All);
      REQUIRE(succession.state().repeat == RepeatMode::All);
    }

    fixture.removeFromList(std::array{fixture.firstTrackId});
    CHECK(succession.state().sourceState == PlaybackSuccessionSourceState::Live);
    CHECK_FALSE(succession.state().hasNext);
    CHECK_FALSE(succession.state().optResolvedSuccessor);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);

    succession.tryMoveNext();
    CHECK(succession.state().sourceState == PlaybackSuccessionSourceState::Inactive);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Idle);

    auto const feed = fixture.notifications.feed();
    REQUIRE(feed.entries.size() == 1);
    REQUIRE(std::holds_alternative<NotificationReport>(feed.entries.front().message));
    CHECK(std::get<NotificationReport>(feed.entries.front().message).templateId ==
          NotificationReportTemplate::PlaybackSequenceFinished);
    CHECK(feed.entries.front().severity == NotificationSeverity::Info);
    CHECK(feed.entries.front().lifetime == NotificationLifetime::transient());
  }

  TEST_CASE("PlaybackSuccession - live membership governs succession without interrupting current audio")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    auto const beforeRemoval = succession.state();

    fixture.removeFromList(std::array{fixture.firstTrackId});

    auto const afterRemoval = succession.state();
    CHECK(afterRemoval.currentTrackId == fixture.firstTrackId);
    CHECK(afterRemoval.sourceState == PlaybackSuccessionSourceState::Live);
    CHECK(afterRemoval.optResolvedSuccessor == fixture.secondTrackId);
    CHECK(afterRemoval == beforeRemoval);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == fixture.firstTrackId);

    REQUIRE(fixture.commandsFixture.runTask(fixture.commands().deleteListAsync(fixture.listId)));
    auto const invalidated = succession.state();
    CHECK(invalidated.sourceState == PlaybackSuccessionSourceState::Invalidated);
    CHECK(invalidated.currentTrackId == fixture.firstTrackId);
    CHECK_FALSE(invalidated.hasNext);
    CHECK_FALSE(invalidated.optResolvedSuccessor);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);

    auto const rejectedRelaunchRes = succession.playFromView(fixture.viewId, fixture.firstTrackId);
    REQUIRE_FALSE(rejectedRelaunchRes);
    CHECK(rejectedRelaunchRes.error().code == Error::Code::NotFound);
    CHECK(succession.state() == invalidated);

    succession.tryMoveNext();
    CHECK(succession.state().sourceState == PlaybackSuccessionSourceState::Inactive);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Idle);

    auto const feed = fixture.notifications.feed();
    REQUIRE(feed.entries.size() == 1);
    REQUIRE(std::holds_alternative<NotificationReport>(feed.entries.front().message));
    CHECK(std::get<NotificationReport>(feed.entries.front().message).templateId ==
          NotificationReportTemplate::PlaybackSequenceFinished);
    CHECK(feed.entries.front().severity == NotificationSeverity::Info);
    CHECK(feed.entries.front().lifetime == NotificationLifetime::transient());
  }
} // namespace ao::rt::test
