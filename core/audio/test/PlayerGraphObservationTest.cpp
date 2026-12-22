// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "audio/testing/EngineTestSupport.h"
#include <ao/async/Executor.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/ChannelDeliveryEvidence.h>
#include <ao/audio/ChannelLayoutEvidence.h>
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/Device.h>
#include <ao/audio/Engine.h>
#include <ao/audio/NodeFormat.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/PlaybackInput.h>
#include <ao/audio/Player.h>
#include <ao/audio/Quality.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/flow/Graph.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    class GraphObservationExecutor final : public async::Executor
    {
    public:
      bool isCurrent() const noexcept override { return _queue.isCurrent(); }

      void dispatch(compat::MoveOnlyFunction<void()> task) override
      {
        if (!isCurrent() && _blockNextForeign.exchange(false))
        {
          _entered.release();
          _release.acquire();
        }

        if (_parkNext.exchange(false))
        {
          {
            auto const lock = std::scoped_lock{_parkedMutex};
            _optParked = std::move(task);
          }

          _parked.release();
          return;
        }

        _queue.dispatch(std::move(task));
      }

      void defer(compat::MoveOnlyFunction<void()> task) override { _queue.defer(std::move(task)); }
      rt::test::ManualExecutor& queue() { return _queue; }
      void blockNextForeignDispatch() { _blockNextForeign.store(true); }
      bool tryWaitForBlockedDispatch() { return _entered.try_acquire_for(std::chrono::seconds{5}); }
      void releaseBlockedDispatch() { _release.release(); }

      void parkNextDispatch() { _parkNext.store(true); }
      bool tryWaitForParkedDispatch() { return _parked.try_acquire_for(std::chrono::seconds{5}); }

      void releaseParkedDispatch()
      {
        auto optTask = std::optional<compat::MoveOnlyFunction<void()>>{};
        {
          auto const lock = std::scoped_lock{_parkedMutex};
          optTask = std::exchange(_optParked, std::nullopt);
        }

        REQUIRE(optTask);
        _queue.dispatch(std::move(*optTask));
      }

    private:
      rt::test::ManualExecutor _queue;
      std::atomic<bool> _blockNextForeign{false};
      std::binary_semaphore _entered{0};
      std::binary_semaphore _release{0};
      std::atomic<bool> _parkNext{false};
      std::binary_semaphore _parked{0};
      std::mutex _parkedMutex;
      std::optional<compat::MoveOnlyFunction<void()>> _optParked;
    };

    class GraphObservationProvider final : public BackendProvider
    {
    public:
      explicit GraphObservationProvider(bool returnsRegistration)
        : _returnsRegistration{returnsRegistration}
      {
      }

      void shutdown() noexcept override { _callback = {}; }
      Status status() const override { return {.descriptor = {.id = kBackendPipeWire}}; }
      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        callback({device()});
        return {};
      }
      utility::ScopedRegistration subscribeGraph(std::string_view /*anchorId*/,
                                                 OnGraphChangedCallback callback) override
      {
        _callback = std::move(callback);
        ++_subscriptionCount;

        if (!_returnsRegistration)
        {
          return {};
        }

        return utility::ScopedRegistration{[this] { _callback = {}; }};
      }
      std::unique_ptr<Backend> createBackend(Device const& device, ProfileId const& profile) override
      {
        return std::make_unique<TargetPublishingBackend>(device.backendId, profile, _targetPtr);
      }
      static Device device() { return {.id = DeviceId{"graph-observation"}, .backendId = kBackendPipeWire}; }
      OnGraphChangedCallback callback() const { return _callback; }
      std::size_t subscriptionCount() const { return _subscriptionCount; }

      void announceRoute() const
      {
        auto* const target = _targetPtr->load();
        REQUIRE(target != nullptr);
        target->handleRouteReady(kRoute);
      }

      void finishTrack() const
      {
        auto* const target = _targetPtr->load();
        REQUIRE(target != nullptr);
        auto output = std::array<std::byte, 64>{};
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};

        while (!target->renderPcm(output).drained)
        {
          REQUIRE(std::chrono::steady_clock::now() < deadline);
          std::this_thread::yield();
        }

        target->handleDrainComplete();
      }

    private:
      static constexpr std::string_view kRoute = "observed-route";

      OnGraphChangedCallback _callback;
      std::size_t _subscriptionCount = 0;
      bool _returnsRegistration;
      std::shared_ptr<std::atomic<RenderTarget*>> _targetPtr = std::make_shared<std::atomic<RenderTarget*>>(nullptr);
    };

    flow::Graph observationGraph(std::string name)
    {
      return {.nodes = {flow::Node{.id = "observed-node", .name = std::move(name)}}};
    }

    struct GraphObservationFixture final
    {
      explicit GraphObservationFixture(bool returnsRegistration = true,
                                       DecodedStreamInfo info = makeScriptedStreamInfo(makeEngineTestFormat()))
        : playerPtr{
            std::make_unique<Player>(
              executor,
              makePathScriptedDecoderFactory(
                {{.path = "observed.flac", .info = std::move(info), .data = std::vector(400, std::byte{0})}})),
          }
      {
        auto providerPtr = std::make_unique<GraphObservationProvider>(returnsRegistration);
        provider = providerPtr.get();
        playerPtr->addProvider(std::move(providerPtr));
        executor.queue().runUntilIdle();
        REQUIRE(playerPtr->setOutputDevice(kBackendPipeWire, GraphObservationProvider::device().id, kProfileShared));
        play();
      }

      void play()
      {
        auto& queue = executor.queue();
        auto const subscriptions = provider->subscriptionCount();
        REQUIRE(playerPtr->play(
          Engine::PlaybackItem{.id = Engine::PlaybackItemId{1}, .input = PlaybackInput{.filePath = "observed.flac"}}));
        queue.runUntilIdle();
        provider->announceRoute();
        REQUIRE(queue.tryDrainUntil([&] { return provider->subscriptionCount() > subscriptions; }));
        queue.runUntilIdle();
      }

      std::string graphName() const
      {
        auto const status = playerPtr->status();
        auto const iter = std::ranges::find(status.flow.nodes, std::string_view{"observed-node"}, &flow::Node::id);
        return iter == status.flow.nodes.end() ? std::string{} : iter->name;
      }

      GraphObservationExecutor executor;
      std::unique_ptr<Player> playerPtr;
      GraphObservationProvider* provider = nullptr;
    };
  } // namespace

  TEST_CASE("Player - source identity cannot replace current native channel observations", "[concurrency]")
  {
    auto const canonical =
      PcmFormat{.sampleRate = 48000, .channels = 2, .encoding = SampleEncoding::Signed16Le, .speakerMask = 0x3};
    auto const sourceLayout = ChannelLayoutEvidence{.origin = ChannelLayoutOrigin::Identified};
    auto info = makeScriptedStreamInfo(canonical);
    info.sourceChannelLayout = sourceLayout;
    auto fixture = GraphObservationFixture{true, info};
    auto& queue = fixture.executor.queue();
    auto native = canonical;
    native.speakerMask = 0;
    auto graph = flow::Graph{
      .nodes =
        {
          flow::Node{.id = "native-stream", .type = flow::NodeType::Stream, .optFormat = native},
          flow::Node{.id = "native-sink", .type = flow::NodeType::Sink, .optFormat = native},
        },
      .connections = {{.sourceId = "native-stream", .destinationId = "native-sink"}},
    };
    fixture.provider->callback()(graph);
    REQUIRE(queue.tryDrainUntil([&] { return fixture.playerPtr->status().flow.nodes.size() == 5; }));
    queue.runUntilIdle();
    auto const uncertain = fixture.playerPtr->status();
    CHECK(uncertain.quality.channelConfidence == ChannelConfidence::Unverified);
    CHECK(uncertain.quality.overall == Quality::BitwisePerfect);
    // Source identity cannot fill missing native roles.
    CHECK_FALSE(uncertain.flow.nodes[3].channelDelivery.isMapped);
    CHECK(uncertain.flow.nodes[3].channelDelivery.nativeSpeakerMask == 0);

    for (auto& node : graph.nodes)
    {
      node.channelDelivery = {.isMapped = true, .nativeSpeakerMask = 0x3};
    }

    fixture.provider->callback()(graph);
    REQUIRE(queue.tryDrainUntil(
      [&] { return fixture.playerPtr->status().quality.channelConfidence == ChannelConfidence::Verified; }));
    auto const mapped = fixture.playerPtr->status();
    CHECK(mapped.quality.overall == Quality::BitwisePerfect);
    CHECK(mapped.flow.nodes[3].optFormat == NodeFormat{native});
    CHECK(mapped.flow.nodes[3].channelDelivery.nativeSpeakerMask == 0x3);

    graph.nodes[1].channelDelivery.nativeSpeakerMask = 0x30;
    graph.nodes[1].channelDelivery.hasSharedConversion = true;
    fixture.provider->callback()(graph);
    REQUIRE(queue.tryDrainUntil(
      [&] { return fixture.playerPtr->status().quality.pipelineQuality == Quality::LinearIntervention; }));
    queue.runUntilIdle();
    std::size_t refreshes = 0;
    fixture.playerPtr->setOnQualityChanged([&](auto const&, bool) { ++refreshes; });
    fixture.provider->announceRoute();
    REQUIRE(queue.tryDrainUntil([&] { return refreshes == 1; }));
    // Positions stay proved; the ChannelMapping finding owns the conversion.
    CHECK(fixture.playerPtr->status().quality.channelConfidence == ChannelConfidence::Verified);
    CHECK(fixture.playerPtr->status().flow.nodes[4].channelDelivery.nativeSpeakerMask == 0x30);
    CHECK(fixture.playerPtr->status().quality.pipelineQuality == Quality::LinearIntervention);
    CHECK(fixture.playerPtr->status().flow.nodes[4].sourceChannelLayout == ChannelLayoutEvidence{});
    CHECK(fixture.playerPtr->status().flow.nodes[0].sourceChannelLayout == sourceLayout);
  }

  TEST_CASE("Player - graph bursts remain coalesced through outward publication and yield to owner work",
            "[concurrency]")
  {
    auto fixture = GraphObservationFixture{};
    auto& queue = fixture.executor.queue();
    auto callback = fixture.provider->callback();
    std::size_t delivered = 0;
    bool ownerWorkRan = false;
    fixture.playerPtr->setOnQualityChanged(
      [&](auto const&, bool)
      {
        ++delivered;

        if (delivered == 1)
        {
          callback(observationGraph("reentrant-final"));
          queue.defer([&] { ownerWorkRan = true; });
        }
      });

    for (std::size_t index = 0; index < 1000; ++index)
    {
      callback(observationGraph("before-handoff"));
    }

    REQUIRE(queue.queuedCount() == 1);
    REQUIRE(queue.tryRunOne());
    REQUIRE(queue.tryWaitUntilQueued());

    for (std::size_t index = 0; index < 1000; ++index)
    {
      callback(observationGraph("after-handoff"));
    }

    REQUIRE(queue.queuedCount() == 1);
    REQUIRE(queue.tryRunOne());
    CHECK(fixture.graphName() == "after-handoff");
    CHECK(delivered == 0);

    for (std::size_t index = 0; index < 1000; ++index)
    {
      callback(observationGraph("before-publication"));
    }

    REQUIRE(queue.queuedCount() == 1);
    REQUIRE(queue.tryRunOne());
    CHECK(delivered == 1);
    REQUIRE(queue.tryRunOne());
    CHECK(ownerWorkRan);
    CHECK(delivered == 1);
    REQUIRE(queue.tryDrainUntil([&] { return delivered == 2; }));
    CHECK(fixture.graphName() == "reentrant-final");
    CHECK(queue.queuedCount() == 0);
  }

  TEST_CASE("Player - graph producer remains bounded while the Engine worker is withheld", "[concurrency]")
  {
    auto fixture = GraphObservationFixture{};
    auto& queue = fixture.executor.queue();
    auto callback = fixture.provider->callback();
    std::size_t delivered = 0;
    fixture.playerPtr->setOnQualityChanged([&](auto const&, bool) { ++delivered; });
    // Release the worker before Player destruction even if an assertion fails.
    auto releaseWorker = utility::ScopedRegistration{[&] { fixture.executor.releaseBlockedDispatch(); }};
    fixture.executor.blockNextForeignDispatch();
    callback(observationGraph("first"));
    REQUIRE(queue.tryRunOne());
    REQUIRE(fixture.executor.tryWaitForBlockedDispatch());

    auto producer = std::jthread{[&]
                                 {
                                   for (std::size_t index = 0; index < 10000; ++index)
                                   {
                                     callback(observationGraph("latest"));
                                   }
                                 }};
    producer.join();
    CHECK(queue.queuedCount() == 0);
    CHECK(delivered == 0);
    bool ownerWorkRan = false;
    queue.defer([&] { ownerWorkRan = true; });
    REQUIRE(queue.tryRunOne());
    CHECK(ownerWorkRan);
    releaseWorker.reset();
    REQUIRE(queue.tryDrainUntil([&] { return delivered == 1; }));
    CHECK(fixture.graphName() == "latest");
    CHECK(queue.queuedCount() == 0);
  }

  TEST_CASE("Player - route withdrawal at natural completion cancels queued graph work and its publication",
            "[concurrency]")
  {
    auto fixture = GraphObservationFixture{};
    auto& queue = fixture.executor.queue();
    auto const staleCallback = fixture.provider->callback();
    std::size_t delivered = 0;
    fixture.playerPtr->setOnQualityChanged([&](auto const&, bool) { ++delivered; });
    bool trackEnded = false;
    fixture.playerPtr->setOnTrackEnded([&](auto const&) { trackEnded = true; });
    auto const retireWhileParked = [&]
    {
      REQUIRE(fixture.executor.tryWaitForParkedDispatch());
      fixture.provider->finishTrack();
      REQUIRE(queue.tryDrainUntil([&] { return !fixture.provider->callback(); }));
      fixture.executor.releaseParkedDispatch();
    };
    staleCallback(observationGraph("retired"));

    SECTION("Retire before applying the graph")
    {
      fixture.executor.parkNextDispatch();
      REQUIRE(queue.tryRunOne());
      retireWhileParked();
    }

    SECTION("Retire after applying the graph but before outward publication")
    {
      REQUIRE(queue.tryRunOne());
      REQUIRE(queue.tryWaitUntilQueued());
      fixture.executor.parkNextDispatch();
      REQUIRE(queue.tryRunOne());
      CHECK(fixture.graphName() == "retired");
      CHECK(delivered == 0);
      retireWhileParked();
    }

    REQUIRE(queue.tryDrainUntil([&] { return trackEnded; }));
    queue.runUntilIdle();
    CHECK(delivered == 1);
    CHECK(fixture.graphName().empty());
    CHECK_FALSE(fixture.provider->callback());
    staleCallback(observationGraph("obsolete"));
    CHECK(queue.queuedCount() == 0);
    fixture.play();
    delivered = 0;
    fixture.provider->callback()(observationGraph("current"));
    REQUIRE(queue.tryDrainUntil([&] { return delivered == 1; }));
    CHECK(fixture.graphName() == "current");
  }

  TEST_CASE("Player - replacing an unregistered graph callback retires queued and new updates", "[concurrency]")
  {
    auto fixture = GraphObservationFixture{false};
    auto& queue = fixture.executor.queue();
    auto const staleCallback = fixture.provider->callback();
    auto const subscriptions = fixture.provider->subscriptionCount();
    staleCallback(observationGraph("stale"));
    fixture.provider->announceRoute();
    REQUIRE(queue.tryWaitUntilQueuedCount(3));
    REQUIRE(queue.tryRunOne());
    // The stale graph work returns through the Engine worker behind the replacement subscription.
    REQUIRE(queue.tryWaitUntilQueuedCount(3));
    queue.runUntilIdle();
    CHECK(fixture.provider->subscriptionCount() == subscriptions + 1);
    CHECK(fixture.graphName().empty());
    std::size_t delivered = 0;
    fixture.playerPtr->setOnQualityChanged([&](auto const&, bool) { ++delivered; });
    staleCallback(observationGraph("obsolete"));
    CHECK(queue.queuedCount() == 0);
    fixture.provider->callback()(observationGraph("current"));
    REQUIRE(queue.tryDrainUntil([&] { return delivered == 1; }));
    CHECK(fixture.graphName() == "current");
  }

  TEST_CASE("Player - retained graph callbacks become no-ops after teardown", "[concurrency]")
  {
    auto fixture = GraphObservationFixture{};
    auto& queue = fixture.executor.queue();
    auto callback = fixture.provider->callback();
    std::size_t delivered = 0;
    fixture.playerPtr->setOnQualityChanged([&](auto const&, bool) { ++delivered; });
    callback(observationGraph("queued"));
    REQUIRE(queue.tryRunOne());
    REQUIRE(queue.tryWaitUntilQueued());
    fixture.playerPtr.reset();
    auto producer = std::jthread{[&] { callback(observationGraph("after-teardown")); }};
    producer.join();
    queue.runUntilIdle();
    CHECK(delivered == 0);
    CHECK(queue.queuedCount() == 0);
  }
} // namespace ao::audio::test
