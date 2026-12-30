// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/playback/PlaybackService.h>

#include "async/testing/ExecutorTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "runtime/playback/PlaybackBootstrap.h"
#include "runtime/playback/PlaybackSuccession.h"
#include "runtime/playback/PlaybackTransport.h"
#include "runtime/test/ApplicationPlaybackTestSupport.h"
#include "runtime/test/PlaybackSuccessionTransportTestSupport.h"
#include "runtime/test/PlaybackTestSupport.h"
#include "runtime/test/PlaybackTransportTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/Transport.h>
#include <ao/audio/flow/Graph.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    template<typename T>
    concept HasTrackOnlyStart = requires(T& target) { target.playTrack(kInvalidTrackId, kInvalidListId); };

    template<typename T>
    concept HasTrackOnlyPreparation = requires(T& target) { target.prepareNext(kInvalidTrackId, kInvalidListId); };

    template<typename T>
    concept HasPreparedNextClear = requires(T& target) { target.clearPreparedNext(); };

    template<typename T>
    concept HasLegacySuccessionAccessor = requires(T& target) { target.playbackSequence(); };

    template<typename ExecutorT = QueuedExecutor>
    struct PlaybackServiceFixture final
    {
      PlaybackServiceFixture() = default;

      PlaybackServiceFixture(PlaybackServiceFixture const&) = delete;
      PlaybackServiceFixture& operator=(PlaybackServiceFixture const&) = delete;
      PlaybackServiceFixture(PlaybackServiceFixture&&) = delete;
      PlaybackServiceFixture& operator=(PlaybackServiceFixture&&) = delete;
      ~PlaybackServiceFixture() = default;

      LibraryCommands& libraryCommands() { return application.libraryCommands(); }

      TrackId addPlayableTrack(std::string title)
      {
        auto const playableUri = std::format("playable-{}.flac", nextPlayableFile++);
        audio::test::installAudioFixture(application.libraryFixture.root(), "basic_metadata.flac", playableUri);
        auto const created = ao::test::requireValue(application.commandsFixture.runTask(
          libraryCommands().createTrackFromFileAsync(application.libraryFixture.root() / playableUri)));

        if constexpr (requires { application.executor.drain(); })
        {
          application.executor.drain();
        }

        REQUIRE(
          application.commandsFixture.updateMetadata(std::array{created.trackId}, MetadataPatch{.optTitle = title}));

        if constexpr (requires { application.executor.drain(); })
        {
          application.executor.drain();
        }

        return created.trackId;
      }

      void buildThreeTrackManualView()
      {
        firstTrackId = addPlayableTrack("First");
        secondTrackId = addPlayableTrack("Second");
        thirdTrackId = addPlayableTrack("Third");
        application.sources.reloadAllTracks();
        listId = ao::test::requireValue(
          application.commandsFixture.runTask(libraryCommands().createListAsync(ListDraft{.name = "Playback order"})));
        viewId = ao::test::requireValue(application.workspace.navigate({.target = listId}));
        application.addReadyProvider();
        application.executor.drain();
      }

      PlaybackCommands& commands() { return application.commands(); }
      PlaybackService& playback() { return application.playback; }
      bool tryWaitForTrack(TrackId const trackId)
      {
        auto const settled =
          tryWaitForPlaybackSettlement(application.executor,
                                       observedPositionRevision,
                                       [this] { return playback().snapshot().transport.positionRevision; });
        observedPositionRevision = playback().snapshot().transport.positionRevision;
        return settled && playback().snapshot().transport.nowPlaying.trackId == trackId;
      }

      ApplicationPlaybackFixtureT<ExecutorT> application;

      TrackId firstTrackId = kInvalidTrackId;
      TrackId secondTrackId = kInvalidTrackId;
      TrackId thirdTrackId = kInvalidTrackId;
      ListId listId = kInvalidListId;
      ViewId viewId = kInvalidViewId;
      std::uint32_t nextPlayableFile = 0;
      PlaybackPositionRevision observedPositionRevision{};
    };
  } // namespace

  TEST_CASE("PlaybackService - public commands cannot bypass succession")
  {
    // The internal transport still supports focused collaborator tests through
    // a complete request, while no public entry point can create a
    // transport-only playback subject.
    STATIC_REQUIRE(HasTrackOnlyStart<PlaybackTransport>);
    STATIC_REQUIRE(!HasTrackOnlyPreparation<PlaybackTransport>);
    STATIC_REQUIRE(HasPreparedNextClear<PlaybackTransport>);
    STATIC_REQUIRE(!HasTrackOnlyStart<PlaybackService>);
    STATIC_REQUIRE(!HasTrackOnlyStart<PlaybackCommands>);
    STATIC_REQUIRE(!HasTrackOnlyPreparation<PlaybackService>);
    STATIC_REQUIRE(!HasTrackOnlyPreparation<PlaybackCommands>);
    STATIC_REQUIRE(!HasPreparedNextClear<PlaybackService>);
    STATIC_REQUIRE(!HasPreparedNextClear<PlaybackCommands>);
    STATIC_REQUIRE(!HasLegacySuccessionAccessor<AppRuntime>);
    STATIC_REQUIRE(std::same_as<decltype(std::declval<AppRuntime&>().playback()), PlaybackService&>);
    STATIC_REQUIRE(std::same_as<decltype(std::declval<PlaybackService const&>().snapshot()), PlaybackSnapshot const&>);
  }

  TEST_CASE("PlaybackService - a view start publishes one coherent snapshot")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();

    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback().events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });

    auto const startedRes = fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId);
    REQUIRE(startedRes);
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));

    // One accepted command publishes exactly one snapshot even though it drives
    // several lower transport and succession signals.
    REQUIRE(snapshots.size() == 1);

    auto const& published = snapshots.front();
    CHECK(published.transport.nowPlaying.trackId == fixture.firstTrackId);
    CHECK(published.succession.currentTrackId == fixture.firstTrackId);
    CHECK(published.succession.sourceState == PlaybackSourceState::Live);
    CHECK(published.transport.transport != audio::Transport::Idle);
    CHECK(published.transport.output == fixture.application.playbackTransport.state().output);
    CHECK(published.transport.ready == fixture.application.playbackTransport.state().ready);
    CHECK(published.transport.quality == fixture.application.playbackTransport.state().quality);

    auto const observed = fixture.playback().snapshot();
    CHECK(observed == published);
  }

  TEST_CASE("PlaybackService - real changes publish once and no-ops publish none")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();

    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback().events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });

    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));
    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots.back().transport.occurrenceId.value != 0);

    fixture.commands().setShuffleMode(ShuffleMode::On);
    REQUIRE(snapshots.size() == 2);
    CHECK(snapshots.back().succession.shuffle == ShuffleMode::On);

    fixture.commands().setShuffleMode(ShuffleMode::On);
    CHECK(snapshots.size() == 2);
    CHECK(fixture.playback().snapshot() == snapshots.back());

    fixture.commands().stop();
    REQUIRE(snapshots.size() == 3);
    CHECK(snapshots.back().transport.transport == audio::Transport::Idle);
    CHECK(snapshots.back().transport.occurrenceId == PlaybackOccurrenceId{});
    CHECK(snapshots.back().succession.sourceState == PlaybackSourceState::Inactive);
  }

  TEST_CASE("PlaybackCommands tryNext - matched occurrence advances and invalid identity is inert")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));
    auto const occurrenceId = fixture.playback().snapshot().transport.occurrenceId;
    REQUIRE(occurrenceId.value != 0);

    CHECK_FALSE(fixture.commands().tryNext({}));
    CHECK_FALSE(fixture.commands().tryNext(PlaybackOccurrenceId{.value = occurrenceId.value + 1}));
    CHECK(fixture.playback().snapshot().transport.nowPlaying.trackId == fixture.firstTrackId);

    CHECK(fixture.commands().tryNext(occurrenceId));
    REQUIRE(fixture.tryWaitForTrack(fixture.secondTrackId));
    CHECK(fixture.playback().snapshot().succession.currentTrackId == fixture.secondTrackId);
  }

  TEST_CASE("PlaybackCommands tryNext - backlog rejection does not execute or cancel queued navigation")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));
    auto const occurrenceId = fixture.playback().snapshot().transport.occurrenceId;
    bool queuedNext = false;
    bool acceptedInsidePublication = true;
    auto const subscription = fixture.playback().events().onSnapshot(
      [&](PlaybackSnapshot const&) noexcept
      {
        if (!queuedNext)
        {
          queuedNext = true;
          fixture.commands().next();
          acceptedInsidePublication = fixture.commands().tryNext(occurrenceId);
        }
      });

    fixture.commands().setVolume(0.5F);
    REQUIRE(queuedNext);
    CHECK_FALSE(acceptedInsidePublication);
    CHECK_FALSE(fixture.commands().tryNext(occurrenceId));

    REQUIRE(fixture.tryWaitForTrack(fixture.secondTrackId));
    CHECK(fixture.playback().snapshot().succession.currentTrackId == fixture.secondTrackId);
  }

  TEST_CASE("PlaybackCommands - published reveal cannot follow an unpublished replacement")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();
    auto& transport = fixture.application.playbackTransport;
    REQUIRE(transport.playTrack(fixture.firstTrackId, fixture.listId));
    fixture.application.executor.drain();
    auto const captured = fixture.playback().snapshot().transport.occurrenceId;
    REQUIRE(captured.value != 0);
    auto reveals = std::vector<PlaybackRevealTrackRequest>{};
    auto const revealSubscription = fixture.playback().events().onRevealTrackRequested(
      [&reveals](PlaybackRevealTrackRequest const& request) noexcept { reveals.push_back(request); });

    auto const queueReveal = [&](float const volume)
    {
      bool queued = false;
      auto const snapshotSubscription = fixture.playback().events().onSnapshot(
        [&](PlaybackSnapshot const&) noexcept
        {
          queued = true;
          fixture.commands().revealPublishedTrack();
        });
      fixture.commands().setVolume(volume);
      REQUIRE(queued);
      REQUIRE(reveals.empty());
    };
    auto replacementTrackId = kInvalidTrackId;
    auto replacementListId = fixture.listId;

    SECTION("transport has moved but the published snapshot still matches")
    {
      replacementTrackId = fixture.secondTrackId;
      REQUIRE(transport.playTrack(replacementTrackId, fixture.listId));
      REQUIRE(transport.state().occurrenceId != captured);
      REQUIRE(fixture.playback().snapshot().transport.occurrenceId == captured);
      fixture.commands().revealPublishedTrack();
    }

    SECTION("retained subjects have no active occurrence")
    {
      transport.seek(transport.state().duration);
      fixture.application.executor.drain();
      auto const& published = fixture.playback().snapshot().transport;
      REQUIRE(published.occurrenceId.value == 0);
      REQUIRE(published.nowPlaying.trackId == fixture.firstTrackId);

      SECTION("a different track in the same source")
      {
        replacementTrackId = fixture.secondTrackId;
      }

      SECTION("the same track in a different source")
      {
        replacementTrackId = fixture.firstTrackId;
        replacementListId = kAllTracksListId;
      }

      REQUIRE(transport.playTrack(replacementTrackId, replacementListId));
      transport.seek(transport.state().duration);
      REQUIRE(transport.state().occurrenceId.value == 0);
      REQUIRE(transport.state().nowPlaying.trackId == replacementTrackId);
      REQUIRE(transport.state().nowPlaying.sourceListId == replacementListId);
      REQUIRE(published.nowPlaying.trackId == fixture.firstTrackId);
      REQUIRE(published.nowPlaying.sourceListId == fixture.listId);
      fixture.commands().revealPublishedTrack();
    }

    SECTION("a same-track replay overtakes an observer-queued reveal")
    {
      queueReveal(0.5F);
      replacementTrackId = fixture.firstTrackId;
      REQUIRE(transport.playTrack(replacementTrackId, fixture.listId));
    }

    fixture.application.executor.drain();
    CHECK(reveals.empty());
    auto const& current = fixture.playback().snapshot().transport;
    REQUIRE(current.nowPlaying.trackId == replacementTrackId);
    REQUIRE(current.occurrenceId != captured);
    queueReveal(0.25F);
    fixture.application.executor.drain();
    REQUIRE(reveals.size() == 1);
    CHECK(reveals.front().trackId == replacementTrackId);
    CHECK(reveals.front().preferredListId == replacementListId);
    CHECK(reveals.front().fromPlaybackSource);
  }

  TEST_CASE("PlaybackCommands guarded seek - queued same-track replay retires stale preview and final")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));
    auto const before = fixture.playback().snapshot().transport;
    auto previews = std::vector<std::chrono::milliseconds>{};
    auto const previewSubscription = fixture.playback().events().onSeekPreview(
      [&previews](std::chrono::milliseconds const elapsed) noexcept { previews.push_back(elapsed); });
    bool queuedStaleSeeks = false;
    auto const snapshotSubscription = fixture.playback().events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        if (!queuedStaleSeeks && snapshot.transport.occurrenceId != before.occurrenceId)
        {
          queuedStaleSeeks = true;
          fixture.commands().seek(before.occurrenceId, std::chrono::milliseconds{50}, PlaybackSeekMode::Preview);
          fixture.commands().seek(before.occurrenceId, std::chrono::milliseconds{100});
        }
      });

    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));
    REQUIRE(queuedStaleSeeks);
    fixture.application.executor.drain();

    auto const after = fixture.playback().snapshot().transport;
    CHECK(after.occurrenceId != before.occurrenceId);
    CHECK(after.finalSeekRevision == before.finalSeekRevision);
    CHECK(after.elapsed != std::chrono::milliseconds{100});
    CHECK(previews.empty());
  }

  TEST_CASE("PlaybackService - paired mode command publishes only the final snapshot")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));

    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback().events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });

    fixture.commands().setPlaybackMode(ShuffleMode::On, RepeatMode::All);

    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots.front().succession.shuffle == ShuffleMode::On);
    CHECK(snapshots.front().succession.repeat == RepeatMode::All);
    CHECK(fixture.playback().snapshot() == snapshots.front());
  }

  TEST_CASE("PlaybackService - inactive paired modes publish once and identical repeats publish nothing")
  {
    auto fixture = PlaybackServiceFixture<>{};
    auto const before = fixture.playback().snapshot();
    REQUIRE(before.succession.sourceState == PlaybackSourceState::Inactive);
    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback().events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });

    fixture.commands().setPlaybackMode(ShuffleMode::On, RepeatMode::All);

    REQUIRE(snapshots.size() == 1);
    auto const published = snapshots.front();
    CHECK(published.transport == before.transport);
    CHECK(published.succession.sourceState == PlaybackSourceState::Inactive);
    CHECK(published.succession.currentTrackId == kInvalidTrackId);
    CHECK(published.succession.sourceListId == kInvalidListId);
    CHECK_FALSE(published.succession.hasNext);
    CHECK_FALSE(published.succession.hasPrevious);
    CHECK(published.succession.shuffle == ShuffleMode::On);
    CHECK(published.succession.repeat == RepeatMode::All);
    CHECK(fixture.playback().snapshot() == published);

    fixture.commands().setPlaybackMode(ShuffleMode::On, RepeatMode::All);

    CHECK(snapshots.size() == 1);
    CHECK(fixture.playback().snapshot() == published);
  }

  TEST_CASE("PlaybackSnapshot - elapsed clock samples do not define content equality")
  {
    auto before = PlaybackSnapshot{};
    before.transport.elapsed = std::chrono::milliseconds{100};
    auto after = before;
    after.transport.elapsed = std::chrono::milliseconds{900};

    CHECK(after == before);

    after.transport.occurrenceId = PlaybackOccurrenceId{.value = 1};
    CHECK_FALSE(after == before);

    after = before;
    after.transport.positionRevision = PlaybackPositionRevision{.value = 1};
    CHECK_FALSE(after == before);
  }

  TEST_CASE("PlaybackService - final seeks advance explicit position identities")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();
    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback().events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });

    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));
    REQUIRE(snapshots.size() == 1);
    auto const started = snapshots.back();
    CHECK(started.transport.positionRevision.value == 1);
    CHECK(started.transport.finalSeekRevision.value == 0);

    fixture.commands().seek(std::chrono::milliseconds{250});
    REQUIRE(snapshots.size() == 2);
    CHECK(snapshots.back().transport.elapsed == std::chrono::milliseconds{250});
    CHECK(snapshots.back().transport.positionRevision.value == started.transport.positionRevision.value + 1);
    CHECK(snapshots.back().transport.finalSeekRevision.value == started.transport.finalSeekRevision.value + 1);

    fixture.commands().setVolume(0.5F);
    REQUIRE(snapshots.size() == 3);
    CHECK(snapshots.back().transport.positionRevision == snapshots[1].transport.positionRevision);
    CHECK(snapshots.back().transport.finalSeekRevision == snapshots[1].transport.finalSeekRevision);
  }

  TEST_CASE("PlaybackService - elapsed refresh does not create position or availability changes")
  {
    auto fixture = PlaybackTransportFixture<QueuedExecutor>{};
    auto const changes = makeStateOnlyLibraryChanges();
    auto sources = TrackSourceCache{fixture.libraryFixture.library(), changes};
    auto views = ViewService{fixture.executor, fixture.libraryFixture.library(), sources, changes};
    auto succession = PlaybackSuccession{fixture.executor,
                                         views,
                                         sources,
                                         fixture.libraryFixture.library(),
                                         fixture.playbackTransport,
                                         fixture.notificationService,
                                         fixture.asyncRuntime};
    auto bootstrap = PlaybackBootstrap{fixture.playbackTransport};
    auto playback =
      bootstrap.createPlaybackService(fixture.executor, succession, fixture.libraryFixture.library(), changes);
    auto playbackActions = uimodel::PlaybackActions{playback, {}};
    std::size_t availabilityChanged = 0;
    auto const availabilitySubscription =
      playbackActions.onAvailabilityChanged([&availabilityChanged] noexcept { ++availabilityChanged; });
    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const snapshotSubscription = playback.events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });

    fixture.onDevicesChangedCb(fixture.status.devices);
    fixture.executor.drain();
    auto const fixtureUri = fixture.installAudioFixture();
    auto const trackId = fixture.libraryFixture.addTrack({.title = "Clock", .uri = fixtureUri});
    REQUIRE(fixture.playbackTransport.playTrack(trackId, ListId{7}));
    REQUIRE(fixture.executor.tryDrainUntil(
      [&fixture] { return fixture.playbackTransport.state().transport == audio::Transport::Playing; }));
    fixture.executor.drain();
    REQUIRE(fixture.renderTarget != nullptr);
    fixture.renderTarget->handleRouteReady("mock_anchor");
    REQUIRE(fixture.executor.tryDrainUntil([&fixture] { return static_cast<bool>(fixture.onGraphChangedCb); }));

    auto const format =
      audio::PcmFormat{.sampleRate = 44100, .channels = 2, .encoding = audio::SampleEncoding::Signed16Le};
    auto graph = audio::flow::Graph{
      .nodes =
        {
          {
            .id = "system-stream",
            .type = audio::flow::NodeType::Stream,
            .optFormat = format,
            .softwareVolumeNotUnity = true,
            .maxSoftwareGain = 0.5F,
            .minSoftwareGain = 0.5F,
          },
          {.id = "system-sink", .type = audio::flow::NodeType::Sink, .optFormat = format},
        },
      .connections = {{.sourceId = "system-stream", .destinationId = "system-sink"}},
    };
    fixture.onGraphChangedCb(graph);
    REQUIRE(fixture.executor.tryDrainUntil(
      [&playback] { return playback.snapshot().transport.quality.overall == audio::Quality::LinearIntervention; }));
    fixture.executor.drain();

    auto expected = playback.snapshot();
    REQUIRE(expected.transport.transport == audio::Transport::Playing);
    snapshots.clear();
    availabilityChanged = 0;
    auto output = std::array<std::byte, 4096>{};
    auto const renderRes = fixture.renderTarget->renderPcm(output);
    REQUIRE(renderRes.bytesWritten > 0);
    REQUIRE_FALSE(renderRes.drained);
    fixture.renderTarget->handlePositionAdvanced(renderRes.positionFrames);
    fixture.executor.drain();
    auto const liveElapsed = playback.elapsed();
    REQUIRE(liveElapsed > expected.transport.elapsed);
    REQUIRE(fixture.playbackTransport.state().elapsed == expected.transport.elapsed);
    CHECK(snapshots.empty());

    SECTION("normalized playback volume changes")
    {
      expected.transport.volume.level = 0.5F;
      playback.commands().setVolume(0.5F);
    }

    SECTION("only a quality finding's gain changes")
    {
      auto& assessments = expected.transport.quality.assessments;
      auto const stream = std::ranges::find(assessments, graph.nodes.front().id, &audio::NodeQualityAssessment::nodeId);
      REQUIRE(stream != assessments.end());
      auto const gain = std::ranges::find(
        stream->findings, audio::QualityFindingKind::SoftwareVolumeModification, &audio::QualityFinding::kind);
      REQUIRE(gain != stream->findings.end());
      REQUIRE(gain->gain == 0.5F);
      constexpr float kUpdatedGain = 0.25F;
      gain->gain = kUpdatedGain;

      graph.nodes.front().maxSoftwareGain = kUpdatedGain;
      graph.nodes.front().minSoftwareGain = kUpdatedGain;
      fixture.onGraphChangedCb(graph);
      REQUIRE(fixture.executor.tryDrainUntil([&snapshots] { return !snapshots.empty(); }));
      fixture.executor.drain();
    }

    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots.back() == expected);
    CHECK(snapshots.back().transport.elapsed == liveElapsed);
    CHECK(availabilityChanged == 0);
    CHECK(playback.snapshot() == snapshots.back());
    CHECK(playback.snapshot().transport.elapsed == liveElapsed);

    auto const afterRefresh = snapshots.back();
    snapshots.clear();
    playback.commands().setShuffleMode(ShuffleMode::On);

    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots.back().succession.shuffle == ShuffleMode::On);
    CHECK(snapshots.back().transport.positionRevision == afterRefresh.transport.positionRevision);
    CHECK(snapshots.back().transport.finalSeekRevision == afterRefresh.transport.finalSeekRevision);
  }

  TEST_CASE("PlaybackService - spontaneous lower changes coalesce at the end of one executor turn")
  {
    auto fixture = ApplicationPlaybackFixtureT<QueuedExecutor>{};
    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback.events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });
    auto const before = fixture.playback.snapshot();

    // These calls intentionally bypass PlaybackService to model independent lower-layer
    // observations arriving within one callback-executor turn.
    fixture.succession.setShuffleMode(ShuffleMode::On);
    fixture.succession.setRepeatMode(RepeatMode::All);

    CHECK(snapshots.empty());
    CHECK(fixture.playback.snapshot() == before);

    fixture.executor.drain();

    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots.front().succession.shuffle == ShuffleMode::On);
    CHECK(snapshots.front().succession.repeat == RepeatMode::All);
  }

  TEST_CASE("PlaybackService - current snapshot updates without subscribers")
  {
    auto fixture = ApplicationPlaybackFixture{};
    auto const before = fixture.playback.snapshot();

    fixture.commands().setShuffleMode(ShuffleMode::On);

    auto const after = fixture.playback.snapshot();
    CHECK(after != before);
    CHECK(after.succession.shuffle == ShuffleMode::On);
  }

  TEST_CASE("PlaybackService - a no-op stop does not publish")
  {
    auto fixture = ApplicationPlaybackFixture{};
    // The first stop synchronizes the transport snapshot with the underlying
    // Player. Repeating it is the semantic no-op under test.
    fixture.commands().stop();

    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback.events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });
    auto const before = fixture.playback.snapshot();

    fixture.commands().stop();

    CHECK(snapshots.empty());
    CHECK(fixture.playback.snapshot() == before);
  }

  TEST_CASE("PlaybackService - same-track navigation commits a new position anchor")
  {
    auto fixture = PlaybackServiceFixture<>{};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));
    fixture.commands().setRepeatMode(RepeatMode::One);

    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback().events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });
    auto const before = fixture.playback().snapshot();

    fixture.commands().next();

    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots.back().transport.nowPlaying.trackId == fixture.firstTrackId);
    CHECK(snapshots.back().transport.positionRevision.value == before.transport.positionRevision.value + 1);
    CHECK(snapshots.back().transport.finalSeekRevision == before.transport.finalSeekRevision);
  }

  TEST_CASE("PlaybackService - silent lower navigation still commits its position anchor")
  {
    auto fixture = PlaybackServiceFixture<QueuedExecutor>{};
    fixture.buildThreeTrackManualView();
    fixture.application.executor.drain();
    REQUIRE(fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId));
    REQUIRE(fixture.tryWaitForTrack(fixture.firstTrackId));

    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback().events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });
    auto const before = fixture.playback().snapshot();

    REQUIRE(fixture.application.succession.tryMoveNext());
    fixture.application.executor.drain();

    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots.back().transport.nowPlaying.trackId == fixture.secondTrackId);
    CHECK(snapshots.back().transport.positionRevision.value == before.transport.positionRevision.value + 1);
    CHECK(snapshots.back().transport.finalSeekRevision == before.transport.finalSeekRevision);
  }

  TEST_CASE("PlaybackService - navigation without a session is a no-op")
  {
    auto fixture = ApplicationPlaybackFixture{};
    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto const subscription = fixture.playback.events().onSnapshot(
      [&snapshots](PlaybackSnapshot const& snapshot) noexcept { snapshots.push_back(snapshot); });
    auto const before = fixture.playback.snapshot();

    fixture.commands().next();
    fixture.commands().previous();

    CHECK(snapshots.empty());
    CHECK(fixture.playback.snapshot() == before);
  }

  TEST_CASE("PlaybackService - snapshot observer commands run in a later executor turn")
  {
    auto fixture = ApplicationPlaybackFixtureT<QueuedExecutor>{};
    auto snapshots = std::vector<PlaybackSnapshot>{};
    bool requestedRepeat = false;
    auto const subscription = fixture.playback.events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        snapshots.push_back(snapshot);

        if (!requestedRepeat && snapshot.succession.shuffle == ShuffleMode::On)
        {
          requestedRepeat = true;
          fixture.commands().setRepeatMode(RepeatMode::All);
        }
      });

    fixture.commands().setShuffleMode(ShuffleMode::On);

    REQUIRE(snapshots.size() == 1);
    CHECK(fixture.playback.snapshot().succession.repeat == RepeatMode::Off);
    CHECK(fixture.executor.queuedCount() != 0);

    fixture.executor.drain();

    REQUIRE(snapshots.size() == 2);
    CHECK(snapshots.back().succession.repeat == RepeatMode::All);
  }

  TEST_CASE("PlaybackService - observer paired and repeat commands preserve FIFO mode state")
  {
    auto fixture = ApplicationPlaybackFixtureT<QueuedExecutor>{};
    auto snapshots = std::vector<PlaybackSnapshot>{};
    auto laterSnapshots = std::vector<PlaybackSnapshot>{};
    auto laterReadbacks = std::vector<PlaybackSnapshot>{};
    bool requestedCommands = false;
    bool publicationUnchanged = false;
    auto const subscription = fixture.playback.events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        snapshots.push_back(snapshot);

        if (!requestedCommands)
        {
          requestedCommands = true;
          fixture.commands().setPlaybackMode(ShuffleMode::Off, RepeatMode::All);
          fixture.commands().setRepeatMode(RepeatMode::One);
          publicationUnchanged = snapshot == snapshots.front() && fixture.playback.snapshot() == snapshots.front();
        }
      });
    auto const laterSubscription = fixture.playback.events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        laterSnapshots.push_back(snapshot);
        laterReadbacks.push_back(fixture.playback.snapshot());
      });

    fixture.commands().setShuffleMode(ShuffleMode::On);

    REQUIRE(requestedCommands);
    CHECK(publicationUnchanged);
    REQUIRE(snapshots.size() == 1);
    CHECK(fixture.playback.snapshot() == snapshots.front());
    CHECK(laterSnapshots == snapshots);
    CHECK(laterReadbacks == snapshots);
    CHECK(fixture.executor.queuedCount() != 0);

    fixture.executor.drain();

    REQUIRE(snapshots.size() == 3);
    CHECK(snapshots[0].succession.shuffle == ShuffleMode::On);
    CHECK(snapshots[0].succession.repeat == RepeatMode::Off);
    CHECK(snapshots[1].succession.shuffle == ShuffleMode::Off);
    CHECK(snapshots[1].succession.repeat == RepeatMode::All);
    CHECK(snapshots[2].succession.shuffle == ShuffleMode::Off);
    CHECK(snapshots[2].succession.repeat == RepeatMode::One);
    CHECK(laterSnapshots == snapshots);
    CHECK(laterReadbacks == snapshots);
    CHECK(fixture.playback.snapshot() == snapshots.back());
  }

  TEST_CASE("PlaybackService - later commands do not overtake queued observer commands")
  {
    auto fixture = ApplicationPlaybackFixtureT<QueuedExecutor>{};
    bool queuedRepeat = false;
    auto const subscription = fixture.playback.events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        if (!queuedRepeat && snapshot.succession.shuffle == ShuffleMode::On)
        {
          queuedRepeat = true;
          fixture.commands().setRepeatMode(RepeatMode::All);
        }
      });

    fixture.commands().setShuffleMode(ShuffleMode::On);
    REQUIRE(queuedRepeat);

    // This later admission must remain behind the observer command that is
    // already waiting for its deferred executor turn.
    fixture.commands().setRepeatMode(RepeatMode::One);
    fixture.executor.drain();

    CHECK(fixture.playback.snapshot().succession.repeat == RepeatMode::One);
  }

  TEST_CASE("PlaybackService - a scheduled command drain waits for automatic succession to finish")
  {
    auto tracks = playback_succession::PlaybackSuccessionTransportFixture{};
    auto const trackId = tracks.addPlayableTrack("Last track");
    tracks.openManualView(std::array{trackId});
    REQUIRE(tracks.playAndWait(trackId));
    auto& transport = tracks.transport.playbackTransport;
    REQUIRE(tracks.transport.executor.tryDrainUntil(
      [&] { return transport.state().transport == audio::Transport::Playing; }));
    auto const occurrence = transport.state().occurrenceId;

    // Both executors have the same owner; step service tasks independently of Player callbacks.
    auto serviceTurns = ManualExecutor{};
    auto playback = PlaybackBootstrap{transport}.createPlaybackService(
      serviceTurns, *tracks.successionPtr, tracks.transport.libraryFixture.library(), tracks.changes);
    auto settlements = std::string{};
    auto const reveal = playback.events().onRevealTrackRequested(
      [&](PlaybackRevealTrackRequest const&)
      {
        for (auto const label : std::to_array<char>({'A', 'B'}))
        {
          playback.commands().seek(
            occurrence, {}, PlaybackSeekMode::Final, [&settlements, label] { settlements += label; });
        }
      });
    playback.commands().revealTrack(trackId);
    REQUIRE(serviceTurns.queuedCount() == 1);

    bool ranDrain = false;
    std::size_t pendingDuringFinish = 0;
    auto const feed = tracks.transport.notificationService.onFeedUpdated(
      [&](NotificationFeedUpdate const& update)
      {
        for (auto const& entry : update.feedPtr->entries)
        {
          if (auto const* report = std::get_if<NotificationReport>(&entry.message);
              entry.id == update.id && update.mutationKind == NotificationFeedMutationKind::Posted &&
              report != nullptr && report->templateId == NotificationReportTemplate::PlaybackSequenceFinished)
          {
            ranDrain = serviceTurns.tryRunOne();
            pendingDuringFinish = serviceTurns.queuedCount();
          }
        }
      });
    // Complete the track without opening a public command or publication around succession.
    REQUIRE(transport.trySeek(occurrence, transport.state().duration));
    REQUIRE(ranDrain);
    REQUIRE(settlements.empty());
    // Automatic exit must rearm the drain before any pending publication can rescue it.
    REQUIRE(serviceTurns.queuedCount() == pendingDuringFinish + 1);

    for (std::size_t turn = 0; serviceTurns.tryRunOne(); ++turn)
    {
      REQUIRE(turn < 32); // Fail rather than hang if a drain keeps rescheduling itself.
    }

    CHECK(settlements == "AB");
  }

  TEST_CASE("PlaybackService - a newer stop supersedes an observer-queued start")
  {
    auto fixture = PlaybackServiceFixture<QueuedExecutor>{};
    fixture.buildThreeTrackManualView();
    fixture.application.executor.drain();
    auto snapshots = std::vector<PlaybackSnapshot>{};
    bool queuedCommands = false;
    bool startAdmitted = false;
    auto const subscription = fixture.playback().events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        snapshots.push_back(snapshot);

        if (!queuedCommands && snapshot.succession.shuffle == ShuffleMode::On)
        {
          queuedCommands = true;
          startAdmitted = fixture.commands().startFromView(fixture.viewId, fixture.firstTrackId).has_value();
          fixture.commands().stop();
        }
      });

    fixture.commands().setShuffleMode(ShuffleMode::On);
    REQUIRE(startAdmitted);

    fixture.application.executor.drain();

    REQUIRE_FALSE(snapshots.empty());

    for (auto const& snapshot : snapshots)
    {
      CHECK(snapshot.transport.nowPlaying.trackId != fixture.firstTrackId);
      CHECK(snapshot.succession.currentTrackId != fixture.firstTrackId);
    }

    CHECK(fixture.playback().snapshot().transport.nowPlaying.trackId == kInvalidTrackId);
    CHECK(fixture.playback().snapshot().succession.currentTrackId == kInvalidTrackId);
  }

  TEST_CASE("PlaybackService - destruction drops a pending observer command")
  {
    auto fixture = ApplicationPlaybackFixtureT<QueuedExecutor>{};
    std::size_t repeatChanges = 0;
    auto const repeatSubscription = fixture.succession.onRepeatModeChanged(
      [&repeatChanges](PlaybackSuccession::RepeatModeChanged const&) noexcept { ++repeatChanges; });
    auto snapshotSubscription = fixture.playback.events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        if (snapshot.succession.shuffle == ShuffleMode::On)
        {
          fixture.commands().setRepeatMode(RepeatMode::All);
        }
      });

    fixture.commands().setShuffleMode(ShuffleMode::On);
    REQUIRE(fixture.executor.queuedCount() != 0);

    snapshotSubscription.reset();
    fixture.playbackStoragePtr.reset();
    fixture.executor.drain();

    CHECK(repeatChanges == 0);
  }
} // namespace ao::rt::test
