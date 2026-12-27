// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/testing/EngineTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/playback/PlaybackSuccession.h"
#include "runtime/playback/PlaybackTransport.h"
#include "runtime/test/PlaybackSuccessionBaseTestSupport.h"
#include "runtime/test/PlaybackSuccessionTransportTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/Transport.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/rt/source/TrackSourceDelta.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <variant>

namespace ao::rt::test
{
  using playback_succession::BlockedPreparationFailure;
  using playback_succession::PlaybackSuccessionFixture;
  using playback_succession::PlaybackSuccessionTransportFixture;
  using playback_succession::PlaybackSuccessionTransportFixtureConfig;
  using playback_succession::playFromViewAndWait;
  using playback_succession::PreparationReleaseGuard;

  namespace
  {
    auto startBlockedThirdTrackFromFilteredView(PlaybackSuccessionTransportFixture& fixture,
                                                audio::test::BlockingPreparationGate& gate)
    {
      auto const filter = std::string{"$title = \"Third\""};
      REQUIRE(fixture.views.setFilter(fixture.viewId, filter));
      // Only the source owns this callback; its subscription observes destruction without retaining a lease.
      auto const leaseRes =
        fixture.sources.acquire(SourceSpec{.baseListId = fixture.listId, .filterExpression = filter});
      REQUIRE(leaseRes);
      auto tokenPtr = std::make_shared<int>(0);
      auto const weakTokenPtr = std::weak_ptr<int>{tokenPtr};
      auto subscription = (*leaseRes)->subscribe([tokenPtr = std::move(tokenPtr)](TrackSourceDelta const&) noexcept {});

      REQUIRE(fixture.successionPtr->playFromView(fixture.viewId, fixture.thirdTrackId));
      REQUIRE(gate.tryWaitForEntry());
      REQUIRE(fixture.views.setFilter(fixture.viewId, ""));
      fixture.transport.executor.drain();
      return std::pair{std::move(subscription), weakTokenPtr};
    }
  } // namespace

  TEST_CASE("PlaybackSuccession - strict launch commits only a validated captured spec")
  {
    auto fixture = PlaybackSuccessionFixture{};
    auto const outsideTrackId = fixture.addPlayableTrack("Outside");
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    std::uint32_t changedCount = 0;
    auto const changedSubscription =
      succession.onChanged([&](PlaybackSuccessionState const&) noexcept { ++changedCount; });

    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    auto const accepted = succession.state();
    CHECK(accepted.sourceState == PlaybackSuccessionSourceState::Live);
    CHECK(accepted.currentTrackId == fixture.firstTrackId);
    CHECK(accepted.sourceListId == fixture.listId);
    CHECK(accepted.hasNext);
    CHECK_FALSE(accepted.hasPrevious);
    CHECK(accepted.optResolvedSuccessor == fixture.secondTrackId);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);
    CHECK(changedCount == 1);

    SECTION("unknown view")
    {
      auto const rejectedRes = succession.playFromView(ViewId{999999}, fixture.secondTrackId);
      REQUIRE_FALSE(rejectedRes);
      CHECK(rejectedRes.error().code == Error::Code::NotFound);
    }

    SECTION("start absent from captured projection")
    {
      auto const rejectedRes = succession.playFromView(fixture.viewId, outsideTrackId);
      REQUIRE_FALSE(rejectedRes);
      CHECK(rejectedRes.error().code == Error::Code::NotFound);
    }

    CHECK(succession.state() == accepted);
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == fixture.firstTrackId);
    CHECK(changedCount == 1);
  }

  TEST_CASE("PlaybackSuccession - replaying the current track waits for a distinct explicit settlement",
            "[concurrency]")
  {
    auto fixture = PlaybackSuccessionTransportFixture{};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    std::uint32_t settlementCount = 0;
    auto const settlementSubscription =
      fixture.successionPtr->onExplicitStartSettled([&] noexcept { ++settlementCount; });

    REQUIRE(
      playFromViewAndWait(*fixture.successionPtr, fixture.transport.executor, fixture.viewId, fixture.firstTrackId));

    CHECK(settlementCount == 1);
    CHECK(fixture.successionPtr->state().currentTrackId == fixture.firstTrackId);
    CHECK(fixture.transport.playbackTransport.state().nowPlaying.trackId == fixture.firstTrackId);
    CHECK(fixture.transport.playbackTransport.state().transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSuccession - asynchronous preparation failure preserves the accepted session and transport",
            "[concurrency]")
  {
    auto fixture = PlaybackSuccessionFixture{};
    auto const current = fixture.addPlayableTrack("Current");
    auto const successor = fixture.addPlayableTrack("Successor");
    auto const broken = fixture.addPlayableTrack("Broken");
    fixture.removePlayableFile(broken);
    fixture.openManualView(std::array{current, successor, broken});
    auto& succession = *fixture.successionPtr;

    REQUIRE(fixture.playAndWait(current));
    auto const sequenceBeforeRejection = succession.state();
    auto const transportBeforeRejection = fixture.playbackTransport.state();
    REQUIRE(transportBeforeRejection.occurrenceId.value != 0);
    REQUIRE(sequenceBeforeRejection.optResolvedSuccessor == successor);
    std::uint32_t changedCount = 0;
    auto const changedSubscription =
      succession.onChanged([&](PlaybackSuccessionState const&) noexcept { ++changedCount; });

    auto const admittedRes = succession.playFromView(fixture.viewId, broken);

    REQUIRE(admittedRes);
    REQUIRE(fixture.executor.tryDrainUntil([&fixture] { return !fixture.notifications.feed().entries.empty(); }));
    auto const rejectionFeed = fixture.notifications.feed();
    REQUIRE(rejectionFeed.entries.size() == 1);
    CHECK(rejectionFeed.entries.front().severity == NotificationSeverity::Error);
    CHECK(rejectionFeed.entries.front().lifetime == NotificationLifetime::pinned());
    REQUIRE(std::holds_alternative<NotificationReport>(rejectionFeed.entries.front().message));
    auto const& report = std::get<NotificationReport>(rejectionFeed.entries.front().message);
    CHECK(report.templateId == NotificationReportTemplate::PlaybackTrackOpenFailed);
    CHECK(report.trackId == broken);
    CHECK(report.subject == "Broken");
    CHECK_FALSE(report.detail.empty());
    CHECK(succession.state() == sequenceBeforeRejection);
    CHECK(changedCount == 0);

    auto const transportAfterRejection = fixture.playbackTransport.state();
    CHECK(transportAfterRejection.transport == transportBeforeRejection.transport);
    CHECK(transportAfterRejection.elapsed == transportBeforeRejection.elapsed);
    CHECK(transportAfterRejection.duration == transportBeforeRejection.duration);
    CHECK(transportAfterRejection.ready == transportBeforeRejection.ready);
    CHECK(transportAfterRejection.nowPlaying == transportBeforeRejection.nowPlaying);
    CHECK(transportAfterRejection.volume == transportBeforeRejection.volume);
    CHECK(transportAfterRejection.output == transportBeforeRejection.output);
    CHECK(transportAfterRejection.quality == transportBeforeRejection.quality);
    CHECK(transportAfterRejection.occurrenceId == transportBeforeRejection.occurrenceId);

    succession.tryMoveNext();

    CHECK(succession.state().currentTrackId == successor);
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == successor);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSuccession - pending start adopts the latest repeat and shuffle modes", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-1.flac",
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    REQUIRE(succession.playFromView(fixture.viewId, fixture.secondTrackId));
    REQUIRE(gatePtr->tryWaitForEntry());

    SECTION("repeat")
    {
      succession.setRepeatMode(RepeatMode::One);
      releaseGuard.release();
      REQUIRE(fixture.transport.executor.tryDrainUntil(
        [&] { return succession.state().currentTrackId == fixture.secondTrackId; }));

      CHECK(succession.state().repeat == RepeatMode::One);
      CHECK(succession.state().optResolvedSuccessor == fixture.secondTrackId);
    }

    SECTION("shuffle")
    {
      succession.setShuffleMode(ShuffleMode::On);
      releaseGuard.release();
      REQUIRE(fixture.transport.executor.tryDrainUntil(
        [&] { return succession.state().currentTrackId == fixture.secondTrackId; }));
      REQUIRE(succession.state().shuffle == ShuffleMode::On);

      succession.tryMovePrevious();

      CHECK(succession.state().currentTrackId == fixture.secondTrackId);
      CHECK(fixture.transport.playbackTransport.state().nowPlaying.trackId == fixture.secondTrackId);
    }
  }

  TEST_CASE("PlaybackSuccession - pending shuffled start adopts new modes even after its predecessors are removed",
            "[concurrency]")
  {
    auto const removePredecessors = GENERATE(false, true);
    CAPTURE(removePredecessors);
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-2.flac",
    }};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    std::size_t settlements = 0;
    auto const subscription = succession.onExplicitStartSettled([&settlements] noexcept { ++settlements; });
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    succession.setPlaybackMode(ShuffleMode::On, RepeatMode::Off);
    REQUIRE(succession.playFromView(fixture.viewId, fixture.thirdTrackId));
    REQUIRE(gatePtr->tryWaitForEntry());

    if (removePredecessors)
    {
      auto const leaseRes = fixture.sources.acquire(fixture.listId);
      REQUIRE(leaseRes);
      REQUIRE((*leaseRes)->indexOf(fixture.thirdTrackId) == 2);
      REQUIRE(fixture.commandsFixture.editTags(
        std::array{fixture.firstTrackId, fixture.secondTrackId}, {}, std::array{std::string{"transportorder"}}));
      REQUIRE((*leaseRes)->size() == 1);
      REQUIRE((*leaseRes)->indexOf(fixture.thirdTrackId) == 0);
    }

    succession.setPlaybackMode(ShuffleMode::Off, RepeatMode::All);
    CHECK(settlements == 0);
    releaseGuard.release();
    fixture.settleLookaheadPreparation();
    REQUIRE(settlements == 1);

    auto const& state = succession.state();
    CHECK(state.currentTrackId == fixture.thirdTrackId);
    CHECK(state.sourceState == PlaybackSuccessionSourceState::Live);
    CHECK(state.shuffle == ShuffleMode::Off);
    CHECK(state.repeat == RepeatMode::All);
    CHECK(state.hasPrevious);
    CHECK(state.hasNext);
    CHECK(state.optResolvedSuccessor == (removePredecessors ? fixture.thirdTrackId : fixture.firstTrackId));
    CHECK(fixture.transport.playbackTransport.state().nowPlaying.trackId == fixture.thirdTrackId);
    CHECK(fixture.transport.playbackTransport.state().transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSuccession - newer pending start silently replaces blocked preparation", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-1.flac",
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    REQUIRE(succession.playFromView(fixture.viewId, fixture.secondTrackId));
    REQUIRE(gatePtr->tryWaitForEntry());

    REQUIRE(succession.playFromView(fixture.viewId, fixture.thirdTrackId));
    releaseGuard.release();
    REQUIRE(fixture.transport.executor.tryDrainUntil(
      [&] { return succession.state().currentTrackId == fixture.thirdTrackId; }, std::chrono::seconds{10}));

    CHECK(fixture.transport.playbackTransport.state().nowPlaying.trackId == fixture.thirdTrackId);
    CHECK(fixture.transport.notificationService.feed().entries.empty());
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) > 0);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) ==
          gatePtr->createdPtr->load(std::memory_order_relaxed));
  }

  TEST_CASE("PlaybackSuccession - automatic advance releases a superseded explicit start's source", "[concurrency]")
  {
    auto const decodeFailure = GENERATE(false, true);
    CAPTURE(decodeFailure);
    auto const startGatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto failureGate = audio::test::StagedFailureGate{};
    auto config = PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = startGatePtr,
      .blockedFileName = "transport-playable-2.flac",
    };

    if (decodeFailure)
    {
      config.stagedFailureFileNames = {"transport-playable-0.flac"};
      config.stagedFailureGate = &failureGate;
    }

    auto fixture = PlaybackSuccessionTransportFixture{std::move(config)};
    auto releaseStart = PreparationReleaseGuard{startGatePtr};
    auto releaseFailure = audio::test::StagedFailureReleaseGuard{failureGate};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    auto& transport = fixture.transport.playbackTransport;
    auto& executor = fixture.transport.executor;

    // Keep the explicit candidate out of the active sequence, including the winner's lookahead.
    REQUIRE(fixture.views.setFilter(fixture.viewId, "$title != \"Third\""));
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    executor.drain();
    REQUIRE(transport.clearPreparedNext());

    bool explicitStartSettled = false;
    auto const settlementSubscription =
      succession.onExplicitStartSettled([&] noexcept { explicitStartSettled = true; });
    auto const [sourceSubscription, weakSourceTokenPtr] =
      startBlockedThirdTrackFromFilteredView(fixture, *startGatePtr);
    REQUIRE_FALSE(weakSourceTokenPtr.expired());
    REQUIRE(succession.state().currentTrackId == fixture.firstTrackId);

    if (decodeFailure)
    {
      REQUIRE(failureGate.tryWaitForRead());
      releaseFailure.release();
    }
    else
    {
      auto* const renderTarget = fixture.transport.renderTarget;
      REQUIRE(renderTarget != nullptr);
      auto output = std::array<std::byte, 4096>{};
      REQUIRE(executor.tryDrainUntil([&] { return renderTarget->renderPcm(output).drained; }));
      renderTarget->handleDrainComplete();
    }

    REQUIRE(executor.tryDrainUntil([&] { return succession.state().currentTrackId == fixture.secondTrackId; }));
    CHECK(weakSourceTokenPtr.expired());

    releaseStart.release();
    fixture.settleLookaheadPreparation();

    CHECK_FALSE(explicitStartSettled);
    CHECK(succession.state().currentTrackId == fixture.secondTrackId);
    CHECK(transport.state().nowPlaying.trackId == fixture.secondTrackId);
    CHECK(transport.state().transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSuccession - failed staging releases the pending start's source", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-2.flac",
      .blockedPreparationFailure = BlockedPreparationFailure::Always,
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    auto const [sourceSubscription, weakSourceTokenPtr] = startBlockedThirdTrackFromFilteredView(fixture, *gatePtr);
    REQUIRE_FALSE(weakSourceTokenPtr.expired());

    SECTION("the pending start fails inspection")
    {
      releaseGuard.release();
      fixture.settleLookaheadPreparation();
      CHECK_FALSE(fixture.transport.notificationService.feed().entries.empty());
    }

    SECTION("a synchronous start fails while the original worker is still blocked")
    {
      auto& transport = fixture.transport.playbackTransport;
      auto const missingRes = transport.playTrack(TrackId{99999}, fixture.listId);
      REQUIRE_FALSE(missingRes);
      CHECK(missingRes.error().code == Error::Code::NotFound);
      CHECK_FALSE(weakSourceTokenPtr.expired());

      // A second open passes the one-shot gate while the original worker is still blocked.
      auto const rejectedRes = transport.playTrack(fixture.thirdTrackId, fixture.listId);
      REQUIRE_FALSE(rejectedRes);
      CHECK(rejectedRes.error().code == Error::Code::IoError);
    }

    CHECK(weakSourceTokenPtr.expired());
  }

  TEST_CASE("PlaybackSuccession - failed track lookup lets the pending explicit start finish", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-2.flac",
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    auto& transport = fixture.transport.playbackTransport;
    std::uint32_t settlementCount = 0;
    auto const settlementSubscription = succession.onExplicitStartSettled([&] noexcept { ++settlementCount; });
    REQUIRE(succession.playFromView(fixture.viewId, fixture.thirdTrackId));
    REQUIRE(gatePtr->tryWaitForEntry());

    auto const missingRes = transport.playTrack(TrackId{99999}, fixture.listId);
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().code == Error::Code::NotFound);

    releaseGuard.release();
    // Fence both preparation hops before counting settlements, even if cancellation suppressed completion.
    fixture.settleLookaheadPreparation();

    CHECK(settlementCount == 1);
    CHECK(succession.state().currentTrackId == fixture.thirdTrackId);
    CHECK(transport.state().nowPlaying.trackId == fixture.thirdTrackId);
    CHECK(transport.state().transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSuccession - final seek silently cancels blocked pending start", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-2.flac",
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    auto& succession = *fixture.successionPtr;
    REQUIRE(succession.playFromView(fixture.viewId, fixture.thirdTrackId));
    REQUIRE(gatePtr->tryWaitForEntry());

    auto const activationCount = fixture.decoderActivationCount(fixture.secondTrackId);
    fixture.transport.playbackTransport.seek(std::chrono::milliseconds{0}, PlaybackTransport::SeekMode::Final);
    releaseGuard.release();
    REQUIRE(fixture.tryWaitForDecoderActivationAfter(fixture.secondTrackId, activationCount));
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) > 0);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) ==
          gatePtr->createdPtr->load(std::memory_order_relaxed));

    CHECK(succession.state().currentTrackId == fixture.firstTrackId);
    CHECK(fixture.transport.playbackTransport.state().nowPlaying.trackId == fixture.firstTrackId);
    CHECK(fixture.transport.notificationService.feed().entries.empty());
  }

  TEST_CASE("PlaybackSuccession - output route change silently cancels blocked pending start", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-2.flac",
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    fixture.transport.status.devices.push_back(audio::Device{
      .id = audio::DeviceId{"alternate-device"},
      .displayName = "Alternate",
      .description = "Alternate output",
      .isDefault = false,
      .backendId = audio::BackendId{"mock_backend"},
    });
    fixture.transport.onDevicesChangedCb(fixture.transport.status.devices);
    fixture.transport.executor.drain();
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    auto& succession = *fixture.successionPtr;
    REQUIRE(succession.playFromView(fixture.viewId, fixture.thirdTrackId));
    REQUIRE(gatePtr->tryWaitForEntry());

    auto const activationCount = fixture.decoderActivationCount(fixture.secondTrackId);
    fixture.transport.playbackTransport.setOutputDevice(
      audio::BackendId{"mock_backend"}, audio::DeviceId{"alternate-device"}, audio::ProfileId{audio::kProfileShared});
    releaseGuard.release();
    REQUIRE(fixture.tryWaitForDecoderActivationAfter(fixture.secondTrackId, activationCount));
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) > 0);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) ==
          gatePtr->createdPtr->load(std::memory_order_relaxed));

    CHECK(succession.state().currentTrackId == fixture.firstTrackId);
    CHECK(fixture.transport.playbackTransport.state().nowPlaying.trackId == fixture.firstTrackId);
    CHECK(fixture.transport.notificationService.feed().entries.empty());
  }

  TEST_CASE("PlaybackSuccession - lookahead open failure rerolls the sticky shuffle successor", "[concurrency]")
  {
    auto gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedPreparationFailure = BlockedPreparationFailure::Always,
      .blockEveryLookahead = true,
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    succession.setShuffleMode(ShuffleMode::On);
    REQUIRE(playFromViewAndWait(succession, fixture.transport.executor, fixture.viewId, fixture.firstTrackId));
    REQUIRE(gatePtr->tryWaitForEntry());
    fixture.transport.executor.drain();
    auto const optInitialSuccessor = succession.state().optResolvedSuccessor;
    REQUIRE(optInitialSuccessor);

    releaseGuard.release();
    auto const settled = fixture.transport.executor.tryDrainUntil(
      [&]
      {
        auto const& state = succession.state();
        auto const created = gatePtr->createdPtr->load(std::memory_order_relaxed);
        // A queued observation of the committed start may replace the first
        // blocked lookahead. Decoder construction count is therefore
        // scheduling-dependent; the contract is reroll plus full reclamation.
        return created >= 2 && gatePtr->destroyedPtr->load(std::memory_order_relaxed) == created &&
               state.optResolvedSuccessor && state.optResolvedSuccessor != optInitialSuccessor;
      },
      std::chrono::seconds{15});
    INFO("created=" << gatePtr->createdPtr->load(std::memory_order_relaxed)
                    << " destroyed=" << gatePtr->destroyedPtr->load(std::memory_order_relaxed)
                    << " initial=" << optInitialSuccessor->raw()
                    << " resolved=" << succession.state().optResolvedSuccessor.value_or(kInvalidTrackId).raw());
    REQUIRE(settled);

    CHECK(succession.state().currentTrackId == fixture.firstTrackId);
    CHECK(succession.state().shuffle == ShuffleMode::On);
    CHECK(succession.state().hasNext);
    REQUIRE(succession.state().optResolvedSuccessor);
    CHECK(succession.state().optResolvedSuccessor != optInitialSuccessor);
    CHECK(fixture.transport.playbackTransport.state().nowPlaying.trackId == fixture.firstTrackId);
    CHECK(fixture.transport.notificationService.feed().entries.empty());
  }

  TEST_CASE("PlaybackSuccession - device metadata refresh preserves a pending explicit start", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-2.flac",
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    fixture.transport.executor.drain();
    auto& succession = *fixture.successionPtr;
    REQUIRE(succession.playFromView(fixture.viewId, fixture.thirdTrackId));
    REQUIRE(gatePtr->tryWaitForEntry());

    auto& device = fixture.transport.status.devices.front();
    device.description = "Renamed active output";
    fixture.transport.onDevicesChangedCb(fixture.transport.status.devices);
    fixture.transport.executor.drain();
    REQUIRE(fixture.transport.playbackTransport.state().output.availableBackends.at(0).devices.at(0).description ==
            device.description);
    releaseGuard.release();
    REQUIRE(fixture.transport.executor.tryDrainUntil(
      [&] { return succession.state().currentTrackId == fixture.thirdTrackId; }));

    CHECK(fixture.transport.playbackTransport.state().nowPlaying.trackId == fixture.thirdTrackId);
    CHECK(fixture.transport.playbackTransport.state().transport == audio::Transport::Playing);
    CHECK(fixture.transport.notificationService.feed().entries.empty());
  }

  TEST_CASE("PlaybackSuccession - losing list membership silently supersedes a blocked start with unchanged audio",
            "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-2.flac",
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    auto& succession = *fixture.successionPtr;
    auto const& transport = fixture.transport.playbackTransport;
    auto const successionBefore = succession.state();
    auto const transportBefore = transport.state();
    REQUIRE(transportBefore.occurrenceId.value != 0);
    auto const candidate = fixture.thirdTrackId;
    auto const source = ao::test::requireValue(fixture.sources.acquire(fixture.listId));
    REQUIRE(source->indexOf(candidate));
    auto const& library = fixture.transport.libraryFixture.library();
    auto const request = ao::test::requireValue(playbackRequestForTrack(library, candidate));
    bool settled = false;
    auto const settlementSubscription = succession.onExplicitStartSettled([&] noexcept { settled = true; });
    bool notified = false;
    auto const feedSubscription = fixture.transport.notificationService.onFeedUpdated(
      [&](NotificationFeedUpdate const&) noexcept { notified = true; });

    REQUIRE(succession.playFromView(fixture.viewId, candidate));
    REQUIRE(gatePtr->tryWaitForEntry());
    REQUIRE(fixture.commandsFixture.editTags(std::array{candidate}, {}, std::array{std::string{"transportorder"}}));
    REQUIRE(source->state() == TrackSourceState::Live);
    REQUIRE_FALSE(source->indexOf(candidate));
    auto const updatedRequest = ao::test::requireValue(playbackRequestForTrack(library, candidate));
    REQUIRE(updatedRequest.input == request.input);
    releaseGuard.release();
    fixture.settleLookaheadPreparation();

    CHECK_FALSE(settled);
    CHECK_FALSE(notified);
    CHECK(succession.state() == successionBefore);
    CHECK(transport.state().transport == transportBefore.transport);
    CHECK(transport.state().nowPlaying == transportBefore.nowPlaying);
    CHECK(transport.state().occurrenceId == transportBefore.occurrenceId);
  }

  TEST_CASE("PlaybackSuccession - changed playback input supersedes a blocked failing start", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<audio::test::BlockingPreparationGate>();
    auto fixture = PlaybackSuccessionTransportFixture{PlaybackSuccessionTransportFixtureConfig{
      .blockingGatePtr = gatePtr,
      .blockedFileName = "transport-playable-2.flac",
      .blockedPreparationFailure = BlockedPreparationFailure::Always,
    }};
    auto releaseGuard = PreparationReleaseGuard{gatePtr};
    fixture.buildThreeTrackManualView();
    fixture.commandsFixture.releaseLibrary();
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));
    auto const successionBefore = fixture.successionPtr->state();
    auto const transportBefore = fixture.transport.playbackTransport.state();
    REQUIRE(transportBefore.occurrenceId.value != 0);
    auto const [sourceSubscription, weakSourceTokenPtr] = startBlockedThirdTrackFromFilteredView(fixture, *gatePtr);
    fixture.transport.libraryFixture.updateTrack(
      fixture.thirdTrackId, [](library::test::TrackSpec& spec) { spec.uri = "replacement-after-admission.flac"; });
    REQUIRE(fixture.transport.executor.queuedCount() == 0);
    REQUIRE_FALSE(weakSourceTokenPtr.expired());
    releaseGuard.release();
    fixture.settleLookaheadPreparation();
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) > 0);
    CHECK(weakSourceTokenPtr.expired());

    CHECK(fixture.successionPtr->state() == successionBefore);
    CHECK(fixture.transport.playbackTransport.state().transport == transportBefore.transport);
    CHECK(fixture.transport.playbackTransport.state().nowPlaying == transportBefore.nowPlaying);
    CHECK(fixture.transport.playbackTransport.state().occurrenceId == transportBefore.occurrenceId);
    CHECK(fixture.transport.notificationService.feed().entries.empty());
  }

  TEST_CASE("PlaybackSuccession - an accepted launch publishes consistent state to connected observers")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.buildThreeTrackManualView();
    auto& succession = *fixture.successionPtr;
    auto& playbackTransport = fixture.playbackTransport;
    REQUIRE(fixture.playAndWait(fixture.firstTrackId));

    // These contract-fulfilling observers see the launch in connection order,
    // and publication finishes with state consistent across the two owners.
    bool changedObserverEntered = false;
    auto trailingObserverTrackId = kInvalidTrackId;
    auto changedSubscription =
      succession.onChanged([&](PlaybackSuccessionState const&) noexcept { changedObserverEntered = true; });
    auto trailingSubscription = succession.onChanged([&](PlaybackSuccessionState const& state) noexcept
                                                     { trailingObserverTrackId = state.currentTrackId; });

    auto const launchedRes = succession.playFromView(fixture.viewId, fixture.thirdTrackId);

    REQUIRE(launchedRes);
    REQUIRE(fixture.executor.tryDrainUntil(
      [&] { return playbackTransport.state().nowPlaying.trackId == fixture.thirdTrackId; }));
    CHECK(changedObserverEntered);
    CHECK(trailingObserverTrackId == fixture.thirdTrackId);
    CHECK(succession.state().sourceState == PlaybackSuccessionSourceState::Live);
    CHECK(succession.state().currentTrackId == fixture.thirdTrackId);
    CHECK(succession.state().shuffle == ShuffleMode::Off);
    CHECK(succession.state().repeat == RepeatMode::Off);
    CHECK(playbackTransport.state().transport == audio::Transport::Playing);
    CHECK(playbackTransport.state().nowPlaying.trackId == succession.state().currentTrackId);

    changedSubscription.reset();
    trailingSubscription.reset();
    succession.tryMovePrevious();

    CHECK(succession.state().currentTrackId == fixture.secondTrackId);
    CHECK(playbackTransport.state().nowPlaying.trackId == fixture.secondTrackId);
    CHECK(playbackTransport.state().transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSuccession - launch spec remains detached from later view edits and destruction")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.buildThreeTrackManualView(TrackListViewConfig{.filterExpression = "$year >= 2000"});
    auto& succession = *fixture.successionPtr;
    REQUIRE(fixture.playAndWait(fixture.secondTrackId));
    auto const captured = succession.state();
    REQUIRE(captured.optResolvedSuccessor == fixture.thirdTrackId);

    REQUIRE(fixture.views.setFilter(fixture.viewId, "$year < 2000"));
    auto const reverseTitle = TrackColumnSort{.column = TrackField::Title, .ascending = false};
    REQUIRE(fixture.views.setColumnSort(fixture.viewId, reverseTitle));
    REQUIRE(fixture.workspace.closeView(fixture.viewId));

    CHECK(succession.state() == captured);
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == fixture.secondTrackId);

    succession.tryMoveNext();
    CHECK(succession.state().currentTrackId == fixture.thirdTrackId);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSuccession - invalid captured quick filter rejects launch atomically")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.buildThreeTrackManualView(TrackListViewConfig{.filterExpression = "("});

    auto const res = fixture.successionPtr->playFromView(fixture.viewId, fixture.firstTrackId);

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::FormatRejected);
    CHECK(fixture.successionPtr->state().sourceState == PlaybackSuccessionSourceState::Inactive);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Idle);
  }

  TEST_CASE("PlaybackSuccession - source deleted after view capture rejects launch atomically")
  {
    auto fixture = PlaybackSuccessionFixture{};
    fixture.buildThreeTrackManualView();
    REQUIRE(fixture.commandsFixture.runTask(fixture.commands().deleteListAsync(fixture.listId)));

    auto const res = fixture.successionPtr->playFromView(fixture.viewId, fixture.firstTrackId);

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotFound);
    CHECK(fixture.successionPtr->state().sourceState == PlaybackSuccessionSourceState::Inactive);
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Idle);
  }
} // namespace ao::rt::test
