// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/audio/Player.h>

#include "async/testing/ExecutorTestSupport.h"
#include "audio/NullBackend.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "audio/testing/BackendTestSupport.h"
#include "audio/testing/EngineTestSupport.h"
#include "audio/testing/ScriptedDecoderSession.h"
#include <ao/AudioCodec.h>
#include <ao/Error.h>
#include <ao/async/LoopExecutor.h>
#include <ao/async/Runtime.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/Device.h>
#include <ao/audio/Engine.h>
#include <ao/audio/LookaheadAdmission.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/PlaybackInput.h>
#include <ao/audio/Property.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/audio/Transport.h>
#include <ao/audio/flow/Graph.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <fakeit.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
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
  using namespace fakeit;

  namespace
  {
    DecoderFactoryFn makeRoutedTrackDecoderFactory()
    {
      return makePathScriptedDecoderFactory({
        {
          .path = "routed.flac",
          .info = makeScriptedStreamInfo(makeEngineTestFormat()),
          .data = std::vector(400, std::byte{0}),
        },
      });
    }

    bool hasFlowNode(Player const& player, std::string_view const nodeId)
    {
      auto const status = player.status();
      return std::ranges::find(status.flow.nodes, nodeId, &flow::Node::id) != status.flow.nodes.end();
    }

    flow::Graph barrierSinkGraph()
    {
      return flow::Graph{.nodes = {flow::Node{.id = "barrier-sink", .type = flow::NodeType::Sink}}};
    }

    void playRoutedTrack(Player& player,
                         std::atomic<RenderTarget*> const& target,
                         rt::test::QueuedExecutor& executor,
                         BackendProvider::OnGraphChangedCallback const& onGraphChanged)
    {
      REQUIRE(player.play(
        Engine::PlaybackItem{.id = Engine::PlaybackItemId{1}, .input = PlaybackInput{.filePath = "routed.flac"}}));
      executor.drain();
      auto* const activeTarget = target.load();
      REQUIRE(activeTarget != nullptr);
      activeTarget->handleRouteReady("mock-stream-id");
      REQUIRE(executor.tryDrainUntil([&] { return static_cast<bool>(onGraphChanged); }));
      executor.drain();
    }

    class FakeBackend final : public NullBackend
    {
    public:
      FakeBackend(BackendId b, ProfileId p)
        : _backendId{std::move(b)}, _profileId{std::move(p)}
      {
      }

      BackendId backendId() const override { return _backendId; }
      ProfileId profileId() const override { return _profileId; }

    private:
      BackendId _backendId;
      ProfileId _profileId;
    };

    inline auto const kBarrierBackend = BackendId{"barrier-test"};

    struct BarrierBackendProbe final
    {
      RenderTarget* target() const
      {
        auto const lock = std::scoped_lock{mutex};
        return renderTarget;
      }

      void publishTarget(RenderTarget* target)
      {
        auto const lock = std::scoped_lock{mutex};
        renderTarget = target;
      }

      void setOpenError(std::optional<Error> optError)
      {
        auto const lock = std::scoped_lock{mutex};
        optOpenError = std::move(optError);
      }

      std::optional<Error> openError() const
      {
        auto const lock = std::scoped_lock{mutex};
        return optOpenError;
      }

      void recordRoute(std::string_view const route, BackendProvider::OnGraphChangedCallback callback)
      {
        auto const lock = std::scoped_lock{mutex};
        subscribedRoutes.emplace_back(route);
        graphCallback = std::move(callback);
      }

      void publishGraph(flow::Graph const& graph) const
      {
        auto callback = BackendProvider::OnGraphChangedCallback{};
        {
          auto const lock = std::scoped_lock{mutex};
          callback = graphCallback;
        }

        REQUIRE(callback);
        callback(graph);
      }

      std::size_t routeCount() const
      {
        auto const lock = std::scoped_lock{mutex};
        return subscribedRoutes.size();
      }

      void setDevicesCallback(BackendProvider::OnDevicesChangedCallback callback)
      {
        auto const lock = std::scoped_lock{mutex};
        devicesCallback = std::move(callback);
      }

      void emitDevices(std::vector<Device> devices)
      {
        auto callback = BackendProvider::OnDevicesChangedCallback{};
        {
          auto const lock = std::scoped_lock{mutex};
          callback = devicesCallback;
        }

        if (callback)
        {
          callback(devices);
        }
      }

      mutable std::mutex mutex;
      RenderTarget* renderTarget = nullptr;
      std::vector<std::string> subscribedRoutes;
      BackendProvider::OnDevicesChangedCallback devicesCallback;
      BackendProvider::OnGraphChangedCallback graphCallback;
      std::optional<Error> optOpenError;
    };

    void announceBarrierRoute(BarrierBackendProbe const& probe,
                              rt::test::QueuedExecutor& executor,
                              std::string_view const route = "barrier-route")
    {
      auto const routesBefore = probe.routeCount();
      executor.drain();
      auto* const target = probe.target();
      REQUIRE(target != nullptr);
      target->handleRouteReady(route);
      REQUIRE(executor.tryDrainUntil([&] { return probe.routeCount() > routesBefore; }));
      executor.drain();
    }

    class BarrierBackend final : public NullBackend
    {
    public:
      explicit BarrierBackend(std::shared_ptr<BarrierBackendProbe> probePtr)
        : _probePtr{std::move(probePtr)}
      {
      }

      BackendOpenResult open(SignalFormat const& sourceFormat, RenderTarget& target) override
      {
        if (auto const optError = _probePtr->openError(); optError)
        {
          // Faults injected through the probe keep the conservative default cause.
          return std::unexpected{BackendOpenFailure{.error = *optError}};
        }

        _probePtr->publishTarget(&target);
        return NullBackend::open(sourceFormat, target);
      }

      void close() override { _probePtr->publishTarget(nullptr); }

      BackendId backendId() const override { return kBarrierBackend; }
      ProfileId profileId() const override { return kProfileShared; }

    private:
      std::shared_ptr<BarrierBackendProbe> _probePtr;
    };

    class BarrierProvider final : public BackendProvider
    {
    public:
      explicit BarrierProvider(std::shared_ptr<BarrierBackendProbe> probePtr)
        : _probePtr{std::move(probePtr)}
      {
      }

      void shutdown() noexcept override {}

      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        callback(devices());
        _probePtr->setDevicesCallback(std::move(callback));
        return {};
      }

      Status status() const override
      {
        return {
          .descriptor = {.id = kBarrierBackend, .supportedProfiles = {{.id = kProfileShared}}},
          .devices = devices(),
        };
      }

      std::unique_ptr<Backend> createBackend(Device const& /*device*/, ProfileId const& /*profile*/) override
      {
        return std::make_unique<BarrierBackend>(_probePtr);
      }

      utility::ScopedRegistration subscribeGraph(std::string_view routeAnchor, OnGraphChangedCallback callback) override
      {
        _probePtr->recordRoute(routeAnchor, std::move(callback));
        return utility::ScopedRegistration{[] {}};
      }

    private:
      static std::vector<Device> devices()
      {
        return {
          {
            .id = DeviceId{"barrier-device"},
            .displayName = "Barrier Device",
            .description = "Controlled test output",
            .isDefault = true,
            .backendId = kBarrierBackend,
          },
        };
      }

      std::shared_ptr<BarrierBackendProbe> _probePtr;
    };

    using rt::test::QueuedExecutor;

    Device pipeWireDevice(std::string displayName = "System Default")
    {
      return Device{
        .id = DeviceId{},
        .displayName = std::move(displayName),
        .description = "PipeWire",
        .isDefault = true,
        .backendId = kBackendPipeWire,
      };
    }

    BackendProvider::Status pipeWireStatus()
    {
      return BackendProvider::Status{
        .descriptor =
          {
            .id = kBackendPipeWire,
          },
      };
    }

    inline auto const& kSynchronousGraphBackend = kBackendAlsa;

    struct SynchronousGraphProbe final
    {
      std::mutex mutex;
      BackendProvider::OnGraphChangedCallback graphCallback;
      std::string activeRoute;
      std::uint64_t activeSubscription = 0;
      std::uint64_t nextSubscription = 1;
      std::vector<std::string> subscribedRoutes;
      std::counting_semaphore<8> graphSubscribed{0};
      RenderTarget* renderTarget = nullptr;

      RenderTarget* target()
      {
        auto const lock = std::scoped_lock{mutex};
        return renderTarget;
      }

      void publishTarget(RenderTarget* target)
      {
        auto const lock = std::scoped_lock{mutex};
        renderTarget = target;
      }

      void publish(std::string const& route)
      {
        auto callback = BackendProvider::OnGraphChangedCallback{};

        {
          auto const lock = std::scoped_lock{mutex};

          if (route == activeRoute)
          {
            callback = graphCallback;
          }
        }

        if (callback)
        {
          callback(flow::Graph{.nodes = {flow::Node{.id = route + "-sink", .type = flow::NodeType::Sink}}});
        }
      }

      std::size_t subscriptionCount()
      {
        auto const lock = std::scoped_lock{mutex};
        return subscribedRoutes.size();
      }
    };

    class SynchronousGraphBackend final : public NullBackend
    {
    public:
      SynchronousGraphBackend(std::shared_ptr<SynchronousGraphProbe> probePtr, std::string route)
        : _probePtr{std::move(probePtr)}, _route{std::move(route)}
      {
      }

      BackendOpenResult open(SignalFormat const& sourceFormat, RenderTarget& target) override
      {
        _probePtr->publishTarget(&target);
        target.handleRouteReady(_route);
        return NullBackend::open(sourceFormat, target);
      }

      void close() override { _probePtr->publishTarget(nullptr); }

      Result<> setProperty(PropertyId id, PropertyValue const& value) override
      {
        auto res = NullBackend::setProperty(id, value);

        if (res && (id == PropertyId::Volume || id == PropertyId::Muted))
        {
          _probePtr->publish(_route);
        }

        return res;
      }

      BackendId backendId() const override { return kSynchronousGraphBackend; }
      ProfileId profileId() const override { return kProfileShared; }

    private:
      std::shared_ptr<SynchronousGraphProbe> _probePtr;
      std::string _route;
    };

    class SynchronousGraphProvider final : public BackendProvider
    {
    public:
      explicit SynchronousGraphProvider(std::shared_ptr<SynchronousGraphProbe> probePtr)
        : _probePtr{std::move(probePtr)}
      {
      }

      void shutdown() noexcept override {}

      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        callback(devices());
        return {};
      }

      Status status() const override
      {
        return {
          .descriptor = {.id = kSynchronousGraphBackend, .supportedProfiles = {{.id = kProfileShared}}},
          .devices = devices(),
        };
      }

      std::unique_ptr<Backend> createBackend(Device const& device, ProfileId const& /*profile*/) override
      {
        return std::make_unique<SynchronousGraphBackend>(_probePtr, device.id.raw());
      }

      utility::ScopedRegistration subscribeGraph(std::string_view routeAnchor, OnGraphChangedCallback callback) override
      {
        auto const route = std::string{routeAnchor};
        std::uint64_t subscription = 0;

        {
          auto const lock = std::scoped_lock{_probePtr->mutex};
          subscription = _probePtr->nextSubscription++;
          _probePtr->activeSubscription = subscription;
          _probePtr->activeRoute = route;
          _probePtr->graphCallback = std::move(callback);
          _probePtr->subscribedRoutes.push_back(route);
        }

        _probePtr->graphSubscribed.release();
        return utility::ScopedRegistration{[weakProbePtr = std::weak_ptr{_probePtr}, subscription]
                                           {
                                             if (auto const probePtr = weakProbePtr.lock(); probePtr)
                                             {
                                               auto const lock = std::scoped_lock{probePtr->mutex};

                                               if (probePtr->activeSubscription == subscription)
                                               {
                                                 probePtr->activeSubscription = 0;
                                                 probePtr->activeRoute.clear();
                                                 probePtr->graphCallback = {};
                                               }
                                             }
                                           }};
      }

    private:
      static std::vector<Device> devices()
      {
        return {
          {
            .id = DeviceId{"route-a"},
            .displayName = "Route A",
            .description = "Test",
            .isDefault = true,
            .backendId = kSynchronousGraphBackend,
          },
          {
            .id = DeviceId{"route-b"},
            .displayName = "Route B",
            .description = "Test",
            .backendId = kSynchronousGraphBackend,
          },
        };
      }

      std::shared_ptr<SynchronousGraphProbe> _probePtr;
    };
  } // namespace

  TEST_CASE("Player - lifecycle merges route graphs and ignores stale graph updates", "[concurrency]")
  {
    auto mockProvider = Mock<BackendProvider>{};
    Fake(Method(mockProvider, shutdown));

    When(Method(mockProvider, subscribeDevices))
      .AlwaysDo(
        [&](BackendProvider::OnDevicesChangedCallback const& cb)
        {
          if (cb)
          {
            cb(std::vector{
              Device{
                .id = DeviceId{"mock-sink"},
                .displayName = "Mock Sink",
                .description = "Mock",
                .isDefault = true,
                .backendId = kBackendPipeWire,
              },
            });
          }

          return utility::ScopedRegistration{};
        });

    auto targetPtr = std::make_shared<std::atomic<RenderTarget*>>(nullptr);
    When(Method(mockProvider, createBackend))
      .AlwaysDo([&](Device const& b, ProfileId const& p)
                { return std::make_unique<TargetPublishingBackend>(b.backendId, p, targetPtr); });
    auto onGraphChanged = BackendProvider::OnGraphChangedCallback{};

    When(Method(mockProvider, subscribeGraph))
      .AlwaysDo(
        [&](std::string_view, BackendProvider::OnGraphChangedCallback const& cb)
        {
          onGraphChanged = cb;
          return utility::ScopedRegistration{[] {}};
        });
    When(Method(mockProvider, status)).AlwaysReturn(BackendProvider::Status{.descriptor = {.id = kBackendPipeWire}});

    auto executor = QueuedExecutor{};
    auto player = Player{executor, makeRoutedTrackDecoderFactory()};
    player.addProvider(std::make_unique<MockProviderProxy>(mockProvider.get()));
    executor.drain();
    CHECK(player.setOutputDevice(kBackendPipeWire, DeviceId{"mock-sink"}, kProfileShared));

    SECTION("setOutputDevice same values exits early")
    {
      CHECK(player.setOutputDevice(kBackendPipeWire, DeviceId{"mock-sink"}, kProfileShared));
      Verify(Method(mockProvider, createBackend)).Once();
    }

    SECTION("A playing route updates player status and graph")
    {
      playRoutedTrack(player, *targetPtr, executor, onGraphChanged);

      auto qualityEvents = std::vector<std::pair<QualityResult, bool>>{};
      player.setOnQualityChanged([&](QualityResult const& quality, bool ready)
                                 { qualityEvents.emplace_back(quality, ready); });

      onGraphChanged(flow::Graph{});
      REQUIRE(executor.tryDrainUntil([&] { return !qualityEvents.empty(); }));

      auto const snap = player.status();
      CHECK(snap.quality.overall == Quality::BitwisePerfect);
      CHECK(snap.quality.fullyVerified == false);
      CHECK(snap.isReady);
      REQUIRE(qualityEvents.size() == 1);
      CHECK(qualityEvents[0].first.overall == Quality::BitwisePerfect);
      CHECK(qualityEvents[0].first.fullyVerified == false);
      CHECK(qualityEvents[0].second);
    }

    SECTION("Merged graph with no system stream node")
    {
      playRoutedTrack(player, *targetPtr, executor, onGraphChanged);

      onGraphChanged(flow::Graph{.nodes = {flow::Node{.id = "sys-sink", .type = flow::NodeType::Sink}}});
      REQUIRE(executor.tryDrainUntil(
        [&]
        {
          auto const snap = player.status();
          return std::ranges::find(snap.flow.nodes, std::string_view{"sys-sink"}, &flow::Node::id) !=
                 snap.flow.nodes.end();
        }));

      auto const snap = player.status();
      CHECK(snap.flow.nodes.size() == 4); // Source, Decoder, Engine, Sink
      CHECK(snap.quality.fullyVerified == false);

      auto const sourceIt = std::ranges::find(snap.flow.nodes, std::string_view{"ao-source"}, &flow::Node::id);
      REQUIRE(sourceIt != snap.flow.nodes.end());
      CHECK(sourceIt->name == "FLAC");
    }

    SECTION("System nodes without reported formats are not backfilled")
    {
      playRoutedTrack(player, *targetPtr, executor, onGraphChanged);

      onGraphChanged(flow::Graph{
        .nodes =
          {
            flow::Node{.id = "sys-stream", .type = flow::NodeType::Stream, .name = "PipeWire Stream"},
            flow::Node{.id = "sys-sink", .type = flow::NodeType::Sink, .name = "Speakers"},
          },
        .connections =
          {
            flow::Connection{.sourceId = "sys-stream", .destinationId = "sys-sink", .isActive = true},
          },
      });
      REQUIRE(executor.tryDrainUntil(
        [&]
        {
          auto const snap = player.status();
          return std::ranges::find(snap.flow.nodes, std::string_view{"sys-stream"}, &flow::Node::id) !=
                 snap.flow.nodes.end();
        }));

      auto const snap = player.status();
      auto const streamIt = std::ranges::find(snap.flow.nodes, std::string_view{"sys-stream"}, &flow::Node::id);
      REQUIRE(streamIt != snap.flow.nodes.end());
      CHECK_FALSE(streamIt->optFormat);
      CHECK(snap.quality.overall == Quality::BitwisePerfect);
      CHECK(snap.quality.fullyVerified == false);

      auto const assessmentIt =
        std::ranges::find(snap.quality.assessments, std::string_view{"sys-stream"}, &NodeQualityAssessment::nodeId);
      REQUIRE(assessmentIt != snap.quality.assessments.end());
      CHECK_FALSE(assessmentIt->optFormat);
    }

    SECTION("A system graph change after stop is ignored")
    {
      playRoutedTrack(player, *targetPtr, executor, onGraphChanged);

      player.stop();
      executor.drain();

      onGraphChanged(flow::Graph{});
      CHECK(executor.queuedCount() == 0);
      CHECK(player.status().flow.nodes.empty());
    }
  }

  TEST_CASE("Player - output selection reads fresh profiles once and uses the first matching device")
  {
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto mock = Mock<BackendProvider>{};
    auto profile = kProfileShared;
    std::size_t statusReads = 0;
    When(Method(mock, status))
      .AlwaysDo(
        [&]
        {
          ++statusReads;
          return BackendProvider::Status{
            .descriptor = {.id = kBackendPipeWire, .supportedProfiles = {{.id = profile}}},
          };
        });
    When(Method(mock, subscribeDevices))
      .AlwaysDo(
        [](auto const& callback)
        {
          callback({pipeWireDevice("Later match")});
          return utility::ScopedRegistration{};
        });
    auto selected = Device{};
    When(Method(mock, createBackend))
      .AlwaysDo(
        [&](Device const& device, ProfileId const& requestedProfile)
        {
          selected = device;
          return std::make_unique<FakeBackend>(device.backendId, requestedProfile);
        });

    auto executor = rt::test::InlineExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    player.addProvider(std::make_unique<MockProviderProxy>(mock.get()));
    auto const first = pipeWireDevice("First match");
    probePtr->emitDevices({
      Device{.id = first.id, .backendId = kBarrierBackend},
      Device{.id = DeviceId{"other"}, .backendId = kBackendPipeWire},
      first,
    });

    statusReads = 0;
    profile = kProfileExclusive;
    auto const request =
      OutputDeviceSelection{.backendId = kBackendPipeWire, .deviceId = first.id, .profileId = kProfileShared};
    auto const rejectedRes = player.setOutputDevice(request);
    REQUIRE_FALSE(rejectedRes);
    CHECK(rejectedRes.error().code == Error::Code::NotSupported);
    CHECK(player.status().optPendingOutputSelection == request);
    CHECK(statusReads == 1);
    Verify(Method(mock, createBackend)).Never();

    profile = kProfileShared;
    REQUIRE(player.setOutputDevice(request));
    CHECK(statusReads == 2);
    CHECK(selected == first);
    CHECK(player.isReady());
  }

  TEST_CASE("Player - pending output activates when matching device appears")
  {
    auto mockProvider = Mock<BackendProvider>{};
    Fake(Method(mockProvider, shutdown));
    auto onOutputDevicesChanged = BackendProvider::OnDevicesChangedCallback{};

    When(Method(mockProvider, subscribeDevices))
      .AlwaysDo(
        [&](BackendProvider::OnDevicesChangedCallback const& cb)
        {
          onOutputDevicesChanged = cb;

          return utility::ScopedRegistration{};
        });

    When(Method(mockProvider, createBackend))
      .AlwaysDo([&](Device const& dev, ProfileId const& p) { return std::make_unique<FakeBackend>(dev.backendId, p); });
    When(Method(mockProvider, status))
      .AlwaysReturn(BackendProvider::Status{
        .descriptor =
          {
            .id = kBackendPipeWire,
          },
      });

    auto executor = rt::test::InlineExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<MockProviderProxy>(mockProvider.get()));

    auto const dacId = DeviceId{"node:studio-dac"};
    CHECK(player.setOutputDevice(kBackendPipeWire, dacId, kProfileShared));

    auto const snapBefore = player.status();
    CHECK(snapBefore.engine.currentDeviceId == "null");

    // play() while the output is pending is ignored.
    CHECK_FALSE(player.play(Engine::PlaybackItem{
      .id = Engine::PlaybackItemId{1},
      .input = PlaybackInput{.filePath = "song.flac"},
    }));
    CHECK(player.status().engine.transport == Transport::Idle);

    REQUIRE(onOutputDevicesChanged);
    auto publishedNames = std::vector<std::string>{};
    player.setOnOutputDevicesChanged(
      [&](auto const& statuses)
      {
        REQUIRE(statuses.size() == 1);
        REQUIRE(statuses.front().devices.size() == 1);
        auto const snap = player.status();
        CHECK(player.isReady());
        CHECK(snap.engine.backendId == kBackendPipeWire);
        CHECK(snap.engine.currentDeviceId == dacId);
        publishedNames.push_back(statuses.front().devices.front().displayName);

        if (publishedNames.size() == 1)
        {
          onOutputDevicesChanged(
            {Device{.id = dacId, .displayName = "Studio DAC (Updated)", .backendId = kBackendPipeWire}});
          CHECK(publishedNames.size() == 2);
          CHECK(statuses.front().devices.front().displayName == "Studio DAC");
        }
      });
    onOutputDevicesChanged({Device{.id = dacId, .displayName = "Studio DAC", .backendId = kBackendPipeWire}});

    Verify(Method(mockProvider, createBackend)).Once();
    CHECK(publishedNames == std::vector<std::string>{"Studio DAC", "Studio DAC (Updated)"});
    auto const updated = player.status();
    REQUIRE(updated.availableBackends.size() == 1);
    REQUIRE(updated.availableBackends.front().devices.size() == 1);
    CHECK(updated.availableBackends.front().devices.front().displayName == "Studio DAC (Updated)");
    CHECK(updated.engine.backendId == kBackendPipeWire);
    CHECK(updated.engine.currentDeviceId == dacId);
  }

  TEST_CASE("Player - prepared gapless successor survives a metadata refresh but not an output switch")
  {
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    auto speakers =
      Device{.id = DeviceId{"speakers"}, .displayName = "Speakers", .isDefault = true, .backendId = kBarrierBackend};
    auto dac = Device{.id = DeviceId{"dac"}, .backendId = kBarrierBackend};
    probePtr->emitDevices({speakers, dac});
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, speakers.id, kProfileShared));
    auto const input = PlaybackInput{.filePath = requireAudioFixture("basic_metadata.flac")};
    REQUIRE(player.play({.id = Engine::PlaybackItemId{1}, .input = input}));
    auto const next = Engine::PlaybackItem{.id = Engine::PlaybackItemId{2}, .input = input};
    auto const preparedRes = player.prepareNext(next);
    REQUIRE(preparedRes);
    REQUIRE(preparedRes->transition == Engine::PreparedTransitionMode::Gapless);

    SECTION("new metadata for the selected output")
    {
      // Only the already-open stream can supply audio after this point.
      probePtr->setOpenError(Error{.code = Error::Code::ResourceBusy, .message = "cannot reopen output"});
      speakers.displayName = "Studio monitors";
      speakers.description = "Control room";
      speakers.isDefault = false;
      dac.isDefault = true;
      probePtr->emitDevices({dac, speakers});
      executor.drain();
      auto const status = player.status();
      REQUIRE(status.engine.currentDeviceId == speakers.id);
      CHECK(status.engine.transport == Transport::Playing);
      REQUIRE(status.availableBackends.size() == 1);
      auto const& devices = status.availableBackends.front().devices;
      CHECK(std::ranges::contains(devices, speakers));
      CHECK(std::ranges::contains(devices, dac));
      auto* const target = probePtr->target();
      REQUIRE(target != nullptr);
      auto frame = std::vector<std::byte>(frameBytes(status.engine.routeState.engineOutputFormat));
      REQUIRE_FALSE(frame.empty());
      CHECK(target->renderPcm(frame).bytesWritten == frame.size());
      CHECK(player.clearPreparedNext() == next.id);
    }

    SECTION("selecting another available output")
    {
      REQUIRE(player.setOutputDevice(kBarrierBackend, dac.id, kProfileShared));
      REQUIRE(player.status().engine.currentDeviceId == dac.id);
      CHECK_FALSE(player.clearPreparedNext());
    }
  }

  TEST_CASE("Player - requesting a missing output stops fixed playback until a new play command")
  {
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    auto const speakers = Device{.id = DeviceId{"barrier-device"}, .backendId = kBarrierBackend};
    auto const dac = Device{.id = DeviceId{"studio-dac"}, .backendId = kBarrierBackend};
    REQUIRE(player.setOutputDevice(kBarrierBackend, speakers.id, kProfileShared));
    auto const item = Engine::PlaybackItem{
      .id = Engine::PlaybackItemId{1},
      .input = {.filePath = requireAudioFixture("basic_metadata.flac")},
    };
    REQUIRE(player.play(item));
    REQUIRE(player.transport() == Transport::Playing);
    REQUIRE(probePtr->target() != nullptr);
    REQUIRE(player.prepareNext({.id = Engine::PlaybackItemId{2}, .input = item.input}));

    auto const request =
      OutputDeviceSelection{.backendId = kBarrierBackend, .deviceId = dac.id, .profileId = kProfileShared};
    REQUIRE(player.setOutputDevice(request));
    executor.drain();
    CHECK(player.status().optPendingOutputSelection == request);
    CHECK(player.transport() == Transport::Idle);
    CHECK(probePtr->target() == nullptr);
    CHECK_FALSE(player.clearPreparedNext());
    player.resume();
    CHECK(player.transport() == Transport::Idle);

    auto const generation = player.audioPlaybackGeneration();
    probePtr->emitDevices({speakers});
    executor.drain();
    CHECK(player.audioPlaybackGeneration() == generation);
    probePtr->emitDevices({speakers, dac});
    executor.drain();
    REQUIRE(player.isReady());
    CHECK(player.status().engine.currentDeviceId == dac.id);
    CHECK(player.transport() == Transport::Idle);
    CHECK(probePtr->target() == nullptr);

    auto stagedRes = player.stagePlayback(item);
    REQUIRE(stagedRes);
    probePtr->emitDevices({Device{.id = dac.id, .displayName = "Studio DAC", .backendId = kBarrierBackend}});
    executor.drain();
    REQUIRE(player.commitPlayback(std::move(*stagedRes)));
    CHECK(player.transport() == Transport::Playing);
    CHECK(probePtr->target() != nullptr);
  }

  TEST_CASE("Player - replacing a pending request with the old configured device still requires discovery")
  {
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    auto const speakers = OutputDeviceSelection{
      .backendId = kBarrierBackend,
      .deviceId = DeviceId{"barrier-device"},
      .profileId = kProfileShared,
    };
    REQUIRE(player.setOutputDevice(speakers));
    REQUIRE(player.isReady());

    auto const dac = OutputDeviceSelection{
      .backendId = kBarrierBackend,
      .deviceId = DeviceId{"studio-dac"},
      .profileId = kProfileShared,
    };
    REQUIRE(player.setOutputDevice(dac));
    REQUIRE(player.status().optPendingOutputSelection == dac);
    probePtr->emitDevices({});
    executor.drain();
    REQUIRE(player.status().engine.currentDeviceId == speakers.deviceId);

    REQUIRE(player.setOutputDevice(speakers));
    REQUIRE(player.status().optPendingOutputSelection == speakers);
    CHECK_FALSE(player.isReady());
    probePtr->emitDevices({Device{.id = dac.deviceId, .backendId = dac.backendId}});
    executor.drain();
    CHECK(player.status().optPendingOutputSelection == speakers);
    CHECK_FALSE(player.isReady());

    probePtr->emitDevices({Device{.id = speakers.deviceId, .backendId = speakers.backendId}});
    executor.drain();
    CHECK_FALSE(player.status().optPendingOutputSelection);
    CHECK(player.isReady());
    CHECK(player.status().engine.currentDeviceId == speakers.deviceId);
    CHECK(player.transport() == Transport::Idle);
  }

  TEST_CASE("Player - a provider refusing rerouting keeps the requested route pending")
  {
    auto mock = Mock<BackendProvider>{};
    When(Method(mock, status)).AlwaysReturn(pipeWireStatus());
    When(Method(mock, subscribeDevices)).AlwaysDo([](auto const&) { return utility::ScopedRegistration{}; });
    When(Method(mock, createReroutableBackend))
      .AlwaysDo([](Device const&, ProfileId const&) { return std::unique_ptr<Backend>{}; });

    auto executor = rt::test::InlineExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<MockProviderProxy>(mock.get()));
    auto const request = OutputDeviceSelection{
      .backendId = kBackendPipeWire,
      .deviceId = DeviceId{"node:studio-dac"},
      .profileId = kProfileShared,
      .routingPolicy = OutputRoutingPolicy::AllowSystemReroute,
    };
    auto const res = player.setOutputDevice(request);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotSupported);
    CHECK(player.status().optPendingOutputSelection == request);
    CHECK_FALSE(player.isReady());
    Verify(Method(mock, createBackend)).Never();
  }

  TEST_CASE("Player - requiring a preferred PipeWire output respects current discovery")
  {
    auto mock = Mock<BackendProvider>{};
    auto devicesChanged = BackendProvider::OnDevicesChangedCallback{};
    When(Method(mock, status)).AlwaysReturn(pipeWireStatus());
    When(Method(mock, subscribeDevices))
      .AlwaysDo(
        [&](auto const& callback)
        {
          devicesChanged = callback;
          return utility::ScopedRegistration{};
        });
    auto const makeBackend = [](Device const& device, ProfileId const& profile)
    { return std::make_unique<FakeBackend>(device.backendId, profile); };
    When(Method(mock, createReroutableBackend)).AlwaysDo(makeBackend);
    When(Method(mock, createBackend)).AlwaysDo(makeBackend);

    auto executor = rt::test::InlineExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<MockProviderProxy>(mock.get()));
    auto selection = OutputDeviceSelection{
      .backendId = kBackendPipeWire,
      .deviceId = DeviceId{"node:absent-dac"},
      .profileId = kProfileShared,
      .routingPolicy = OutputRoutingPolicy::AllowSystemReroute,
    };
    REQUIRE(player.setOutputDevice(selection));
    REQUIRE(player.isReady());
    REQUIRE(player.play(
      {.id = Engine::PlaybackItemId{1}, .input = {.filePath = requireAudioFixture("basic_metadata.flac")}}));
    REQUIRE(player.transport() == Transport::Playing);
    CHECK(player.status().engine.currentDeviceId == selection.deviceId);

    SECTION("Revoking rerouting while the DAC is missing stops the stream")
    {
      selection.routingPolicy = OutputRoutingPolicy::Fixed;
      REQUIRE(player.setOutputDevice(selection));
      CHECK(player.status().optPendingOutputSelection == selection);
      CHECK_FALSE(player.isReady());
      CHECK(player.transport() == Transport::Idle);
      player.resume();
      CHECK(player.transport() == Transport::Idle);
      Verify(Method(mock, createBackend)).Never();
    }

    SECTION("Reselecting the returning DAC leaves consent intact; revoking it reopens fixed")
    {
      auto const generation = player.audioPlaybackGeneration();
      REQUIRE(devicesChanged);
      devicesChanged({Device{.id = selection.deviceId, .backendId = selection.backendId}});
      REQUIRE(player.setOutputDevice(selection));
      CHECK(player.status().routingPolicy == OutputRoutingPolicy::AllowSystemReroute);
      CHECK(player.audioPlaybackGeneration() == generation);
      Verify(Method(mock, createBackend)).Never();

      selection.routingPolicy = OutputRoutingPolicy::Fixed;
      REQUIRE(player.setOutputDevice(selection));
      CHECK(player.status().routingPolicy == OutputRoutingPolicy::Fixed);
      CHECK(player.transport() == Transport::Playing);
      Verify(Method(mock, createBackend)).Once();
    }

    Verify(Method(mock, createReroutableBackend)).Once();
  }

  TEST_CASE("Player - setOutputDevice rejects unknown backend")
  {
    auto mockProvider = Mock<BackendProvider>{};
    Fake(Method(mockProvider, shutdown));

    When(Method(mockProvider, subscribeDevices))
      .AlwaysDo([](BackendProvider::OnDevicesChangedCallback const&) { return utility::ScopedRegistration{}; });
    When(Method(mockProvider, status)).AlwaysReturn(pipeWireStatus());

    auto executor = rt::test::InlineExecutor{};
    auto player = Player{executor};

    SECTION("no providers are registered")
    {
      CHECK(player.status().availableBackends.empty());
    }

    SECTION("another backend is registered")
    {
      player.addProvider(std::make_unique<MockProviderProxy>(mockProvider.get()));
    }

    auto const res = player.setOutputDevice(kBackendAlsa, DeviceId{"alsa-device"}, kProfileShared);

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotFound);
    CHECK(player.status().engine.backendId == kBackendNone);
    CHECK(player.status().engine.currentDeviceId == "null");
  }

  TEST_CASE("Player - provider callbacks are marshalled onto the executor", "[concurrency]")
  {
    auto mockProvider = Mock<BackendProvider>{};
    Fake(Method(mockProvider, shutdown));

    auto onOutputDevicesChanged = BackendProvider::OnDevicesChangedCallback{};
    When(Method(mockProvider, subscribeDevices))
      .AlwaysDo(
        [&](BackendProvider::OnDevicesChangedCallback const& cb)
        {
          onOutputDevicesChanged = cb;
          return utility::ScopedRegistration{};
        });

    When(Method(mockProvider, createBackend))
      .AlwaysDo([&](Device const& dev, ProfileId const& p) { return std::make_unique<FakeBackend>(dev.backendId, p); });
    When(Method(mockProvider, status)).AlwaysReturn(pipeWireStatus());
    When(Method(mockProvider, subscribeGraph))
      .AlwaysDo([](std::string_view, BackendProvider::OnGraphChangedCallback const&)
                { return utility::ScopedRegistration{}; });

    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<MockProviderProxy>(mockProvider.get()));

    std::int32_t deviceSignals = 0;
    auto observedStatuses = std::vector<BackendProvider::Status>{};
    player.setOnOutputDevicesChanged(
      [&](std::vector<BackendProvider::Status> const& statuses)
      {
        ++deviceSignals;
        observedStatuses = statuses;
      });

    REQUIRE(onOutputDevicesChanged);
    auto worker = std::jthread{[&] { onOutputDevicesChanged({pipeWireDevice()}); }};
    worker.join();

    CHECK(player.status().availableBackends.empty());
    CHECK(deviceSignals == 0);

    executor.drain();

    auto const snap = player.status();
    REQUIRE(snap.availableBackends.size() == 1);
    REQUIRE(snap.availableBackends.front().devices.size() == 1);
    CHECK(snap.availableBackends.front().devices.front().id.empty());
    CHECK(deviceSignals == 1);
    REQUIRE(observedStatuses.size() == 1);
    REQUIRE(observedStatuses.front().devices.size() == 1);
    CHECK(observedStatuses.front().devices.front().id.empty());
  }

  TEST_CASE("Player - queued provider callback is ignored after teardown", "[concurrency]")
  {
    auto mockProvider = Mock<BackendProvider>{};
    Fake(Method(mockProvider, shutdown));

    auto onOutputDevicesChanged = BackendProvider::OnDevicesChangedCallback{};
    When(Method(mockProvider, subscribeDevices))
      .AlwaysDo(
        [&](BackendProvider::OnDevicesChangedCallback const& cb)
        {
          onOutputDevicesChanged = cb;
          return utility::ScopedRegistration{};
        });

    When(Method(mockProvider, createBackend))
      .AlwaysDo([&](Device const& dev, ProfileId const& p) { return std::make_unique<FakeBackend>(dev.backendId, p); });
    When(Method(mockProvider, status)).AlwaysReturn(pipeWireStatus());
    When(Method(mockProvider, subscribeGraph))
      .AlwaysDo([](std::string_view, BackendProvider::OnGraphChangedCallback const&)
                { return utility::ScopedRegistration{}; });

    auto executor = QueuedExecutor{};
    std::int32_t deviceSignals = 0;

    {
      auto player = Player{executor};
      player.addProvider(std::make_unique<MockProviderProxy>(mockProvider.get()));
      player.setOnOutputDevicesChanged([&](std::vector<BackendProvider::Status> const&) { ++deviceSignals; });

      REQUIRE(onOutputDevicesChanged);
      onOutputDevicesChanged({pipeWireDevice()});
    }

    executor.drain();
    CHECK(deviceSignals == 0);
  }

  TEST_CASE("Player - outward callback defers player teardown", "[concurrency]")
  {
    struct CallbackLifetime final
    {
      explicit CallbackLifetime(std::binary_semaphore& destroyedRef)
        : destroyed{destroyedRef}
      {
      }

      ~CallbackLifetime() { destroyed.release(); }

      CallbackLifetime(CallbackLifetime const&) = delete;
      CallbackLifetime& operator=(CallbackLifetime const&) = delete;
      CallbackLifetime(CallbackLifetime&&) = delete;
      CallbackLifetime& operator=(CallbackLifetime&&) = delete;

      std::binary_semaphore& destroyed;
    };

    struct Probe final
    {
      std::mutex mutex;
      RenderTarget* target = nullptr;
      std::binary_semaphore backendDestroyed{0};
    };

    struct ReentrantBackend final : NullBackend
    {
      explicit ReentrantBackend(std::shared_ptr<Probe> probePtr)
        : probePtr{std::move(probePtr)}
      {
      }

      ~ReentrantBackend() override { probePtr->backendDestroyed.release(); }

      ReentrantBackend(ReentrantBackend const&) = delete;
      ReentrantBackend& operator=(ReentrantBackend const&) = delete;
      ReentrantBackend(ReentrantBackend&&) = delete;
      ReentrantBackend& operator=(ReentrantBackend&&) = delete;

      BackendOpenResult open(SignalFormat const& sourceFormat, RenderTarget& target) override
      {
        auto const lock = std::scoped_lock{probePtr->mutex};
        probePtr->target = &target;
        return NullBackend::open(sourceFormat, target);
      }

      void close() override
      {
        auto const lock = std::scoped_lock{probePtr->mutex};
        probePtr->target = nullptr;
      }

      BackendId backendId() const override { return BackendId{"reentrant"}; }
      ProfileId profileId() const override { return kProfileShared; }

      std::shared_ptr<Probe> probePtr;
    };

    struct ReentrantProvider final : BackendProvider
    {
      explicit ReentrantProvider(std::shared_ptr<Probe> probePtr)
        : probePtr{std::move(probePtr)}
      {
      }

      void shutdown() noexcept override {}

      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        callback({
          Device{
            .id = DeviceId{"reentrant-device"},
            .displayName = "Reentrant Device",
            .description = "Test",
            .isDefault = true,
            .backendId = BackendId{"reentrant"},
          },
        });
        return {};
      }

      Status status() const override
      {
        return {.descriptor = {.id = BackendId{"reentrant"}, .supportedProfiles = {{.id = kProfileShared}}}};
      }

      std::unique_ptr<Backend> createBackend(Device const& /*device*/, ProfileId const& /*profile*/) override
      {
        return std::make_unique<ReentrantBackend>(probePtr);
      }

      utility::ScopedRegistration subscribeGraph(std::string_view /*routeAnchor*/,
                                                 OnGraphChangedCallback /*callback*/) override
      {
        return {};
      }

      std::shared_ptr<Probe> probePtr;
    };

    auto const fixturePath = requireAudioFixture("basic_metadata.flac");
    auto const probePtr = std::make_shared<Probe>();
    auto callbackStorageDestroyed = std::binary_semaphore{0};
    auto callbackLifetimePtr = std::make_shared<CallbackLifetime>(callbackStorageDestroyed);
    auto executor = QueuedExecutor{};
    auto playerPtr = std::make_unique<Player>(executor);
    playerPtr->addProvider(std::make_unique<ReentrantProvider>(probePtr));
    executor.drain();
    REQUIRE(playerPtr->setOutputDevice(BackendId{"reentrant"}, DeviceId{"reentrant-device"}, kProfileShared));
    REQUIRE(playerPtr->play(Engine::PlaybackItem{.input = PlaybackInput{.filePath = fixturePath}}));

    auto* target = static_cast<RenderTarget*>(nullptr);
    {
      auto const lock = std::scoped_lock{probePtr->mutex};
      target = probePtr->target;
    }
    REQUIRE(target != nullptr);

    auto teardownRequested = std::atomic<bool>{false};
    playerPtr->setOnStateChanged(
      [&teardownRequested, callbackLifetimePtr]
      {
        if (!callbackLifetimePtr)
        {
          return;
        }

        teardownRequested.store(true, std::memory_order_release);
      });
    callbackLifetimePtr.reset();
    target->handlePropertyChanged(PropertySnapshot{
      .id = PropertyId::Volume,
      .optValue = PropertyValue{0.75F},
      .info = {.canRead = true, .canWrite = true, .isAvailable = true, .emitsChangeNotifications = true},
    });

    REQUIRE(executor.tryDrainUntil([&] { return teardownRequested.load(std::memory_order_acquire); }));
    REQUIRE(playerPtr);
    playerPtr.reset();
    REQUIRE(probePtr->backendDestroyed.try_acquire_for(std::chrono::seconds{1}));
    REQUIRE(callbackStorageDestroyed.try_acquire_for(std::chrono::seconds{1}));
    CHECK(playerPtr == nullptr);
  }

  TEST_CASE("Player - ALSA-style synchronous graph update defers player teardown", "[concurrency]")
  {
    auto const fixturePath = requireAudioFixture("basic_metadata.flac");
    auto probePtr = std::make_shared<SynchronousGraphProbe>();
    auto executor = QueuedExecutor{};
    auto playerPtr = std::make_unique<Player>(executor);
    auto routeSettledSignaled = std::atomic<bool>{false};
    playerPtr->setOnQualityChanged(
      [&](QualityResult const&, bool)
      {
        if (probePtr->subscriptionCount() >= 1)
        {
          routeSettledSignaled.store(true, std::memory_order_release);
        }
      });
    playerPtr->addProvider(std::make_unique<SynchronousGraphProvider>(probePtr));
    executor.drain();
    REQUIRE(playerPtr->setOutputDevice(kSynchronousGraphBackend, DeviceId{"route-a"}, kProfileShared));
    REQUIRE(playerPtr->play(Engine::PlaybackItem{.input = PlaybackInput{.filePath = fixturePath}}));
    REQUIRE(executor.tryDrainUntil(
      [&] { return probePtr->subscriptionCount() >= 1 && routeSettledSignaled.load(std::memory_order_acquire); },
      std::chrono::seconds{5}));

    auto teardownRequested = std::atomic<bool>{false};
    playerPtr->setOnQualityChanged([&](QualityResult const&, bool)
                                   { teardownRequested.store(true, std::memory_order_release); });

    auto const res = playerPtr->setVolume(0.5F);

    REQUIRE(res);
    REQUIRE(executor.tryDrainUntil(
      [&] { return teardownRequested.load(std::memory_order_acquire); }, std::chrono::seconds{5}));
    REQUIRE(playerPtr);
    playerPtr.reset();
    CHECK_FALSE(playerPtr);
  }

  TEST_CASE("Player - switching output while playing subscribes to the new route", "[concurrency]")
  {
    auto const fixturePath = requireAudioFixture("basic_metadata.flac");
    auto probePtr = std::make_shared<SynchronousGraphProbe>();
    auto executor = async::LoopExecutor{};
    auto player = Player{executor};
    bool firstRouteSettled = false;
    bool secondRouteSettled = false;
    player.setOnQualityChanged(
      [&](QualityResult const&, bool)
      {
        auto const subscriptions = probePtr->subscriptionCount();

        if (subscriptions >= 1)
        {
          firstRouteSettled = true;
        }

        if (subscriptions >= 2)
        {
          secondRouteSettled = true;
        }
      });
    player.addProvider(std::make_unique<SynchronousGraphProvider>(probePtr));
    REQUIRE(player.setOutputDevice(kSynchronousGraphBackend, DeviceId{"route-a"}, kProfileShared));
    REQUIRE(player.play(Engine::PlaybackItem{.input = PlaybackInput{.filePath = fixturePath}}));
    REQUIRE(
      rt::test::tryRunLoopUntil(executor, [&] { return probePtr->subscriptionCount() >= 1 && firstRouteSettled; }));

    auto staleRouteCallback = BackendProvider::OnGraphChangedCallback{};
    {
      auto const lock = std::scoped_lock{probePtr->mutex};
      staleRouteCallback = probePtr->graphCallback;
    }
    REQUIRE(staleRouteCallback);

    REQUIRE(player.setOutputDevice(kSynchronousGraphBackend, DeviceId{"route-b"}, kProfileShared));
    REQUIRE(
      rt::test::tryRunLoopUntil(executor, [&] { return probePtr->subscriptionCount() >= 2 && secondRouteSettled; }));

    {
      auto const lock = std::scoped_lock{probePtr->mutex};
      REQUIRE(probePtr->subscribedRoutes.size() == 2);
      CHECK(probePtr->subscribedRoutes[0] == "route-a");
      CHECK(probePtr->subscribedRoutes[1] == "route-b");
      CHECK(probePtr->activeRoute == "route-b");
    }

    std::size_t graphUpdateCount = 0;
    bool currentRouteUpdated = false;
    player.setOnQualityChanged(
      [&](QualityResult const&, bool)
      {
        ++graphUpdateCount;

        if (auto const status = player.status();
            std::ranges::find(status.flow.nodes, std::string_view{"route-b-sink"}, &flow::Node::id) !=
            status.flow.nodes.end())
        {
          currentRouteUpdated = true;
        }
      });
    staleRouteCallback(flow::Graph{.nodes = {flow::Node{.id = "route-a-stale", .type = flow::NodeType::Sink}}});
    probePtr->publish("route-b");
    REQUIRE(rt::test::tryRunLoopUntil(executor, [&] { return currentRouteUpdated; }));
    CHECK(graphUpdateCount == 1);

    auto const status = player.status();
    CHECK(std::ranges::find(status.flow.nodes, std::string_view{"route-b-sink"}, &flow::Node::id) !=
          status.flow.nodes.end());
    CHECK(std::ranges::find(status.flow.nodes, std::string_view{"route-a-stale"}, &flow::Node::id) ==
          status.flow.nodes.end());
  }

  TEST_CASE("Player - graph bursts do not consume the ordered playback failure notification", "[concurrency]")
  {
    auto const fixturePath = requireAudioFixture("basic_metadata.flac");
    auto probePtr = std::make_shared<SynchronousGraphProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    bool routeSettled = false;
    player.setOnQualityChanged([&](auto const&, bool) { routeSettled = probePtr->subscriptionCount() != 0; });
    player.addProvider(std::make_unique<SynchronousGraphProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kSynchronousGraphBackend, DeviceId{"route-a"}, kProfileShared));
    REQUIRE(player.play(Engine::PlaybackItem{.input = PlaybackInput{.filePath = fixturePath}}));
    REQUIRE(executor.tryDrainUntil([&] { return routeSettled; }));
    auto callback = BackendProvider::OnGraphChangedCallback{};
    {
      auto const lock = std::scoped_lock{probePtr->mutex};
      callback = probePtr->graphCallback;
    }
    REQUIRE(callback);
    std::size_t failures = 0;
    player.setOnPlaybackFailure([&](auto const&) { ++failures; });

    for (std::size_t index = 0; index < 1000; ++index)
    {
      callback(flow::Graph{});
    }

    auto* const target = probePtr->target();
    REQUIRE(target != nullptr);
    target->handleBackendError("Failure amid replaceable observations");

    for (std::size_t index = 0; index < 1000; ++index)
    {
      callback(flow::Graph{});
    }

    REQUIRE(executor.tryDrainUntil([&] { return failures == 1; }));
    executor.drain();
    CHECK(failures == 1);
  }

  TEST_CASE("Player - graph callbacks are marshalled onto the executor", "[concurrency]")
  {
    auto mockProvider = Mock<BackendProvider>{};
    Fake(Method(mockProvider, shutdown));

    auto onOutputDevicesChanged = BackendProvider::OnDevicesChangedCallback{};
    When(Method(mockProvider, subscribeDevices))
      .AlwaysDo(
        [&](BackendProvider::OnDevicesChangedCallback const& cb)
        {
          onOutputDevicesChanged = cb;
          return utility::ScopedRegistration{};
        });

    auto targetPtr = std::make_shared<std::atomic<RenderTarget*>>(nullptr);
    When(Method(mockProvider, createBackend))
      .AlwaysDo([&](Device const& dev, ProfileId const& p)
                { return std::make_unique<TargetPublishingBackend>(dev.backendId, p, targetPtr); });
    When(Method(mockProvider, status)).AlwaysReturn(pipeWireStatus());

    auto onGraphChanged = BackendProvider::OnGraphChangedCallback{};
    When(Method(mockProvider, subscribeGraph))
      .AlwaysDo(
        [&](std::string_view, BackendProvider::OnGraphChangedCallback const& cb)
        {
          onGraphChanged = cb;
          return utility::ScopedRegistration{[] {}};
        });

    auto executor = QueuedExecutor{};
    auto player = Player{executor, makeRoutedTrackDecoderFactory()};
    player.addProvider(std::make_unique<MockProviderProxy>(mockProvider.get()));

    REQUIRE(onOutputDevicesChanged);
    onOutputDevicesChanged({pipeWireDevice()});
    executor.drain();

    CHECK(player.setOutputDevice(kBackendPipeWire, DeviceId{}, kProfileShared));
    playRoutedTrack(player, *targetPtr, executor, onGraphChanged);

    auto qualityEvents = std::vector<std::pair<QualityResult, bool>>{};
    player.setOnQualityChanged([&](QualityResult const& quality, bool ready)
                               { qualityEvents.emplace_back(quality, ready); });

    auto worker = std::jthread{
      [&] { onGraphChanged(flow::Graph{.nodes = {flow::Node{.id = "sys-sink", .type = flow::NodeType::Sink}}}); }};
    worker.join();

    auto snap = player.status();
    CHECK(std::ranges::find(snap.flow.nodes, std::string_view{"sys-sink"}, &flow::Node::id) == snap.flow.nodes.end());
    CHECK(qualityEvents.empty());

    REQUIRE(executor.tryDrainUntil([&] { return !qualityEvents.empty(); }));

    snap = player.status();
    CHECK(std::ranges::find(snap.flow.nodes, std::string_view{"sys-sink"}, &flow::Node::id) != snap.flow.nodes.end());
    CHECK(snap.quality.overall == Quality::BitwisePerfect);
    REQUIRE(qualityEvents.size() == 1);
    CHECK(qualityEvents[0].first.overall == Quality::BitwisePerfect);
    CHECK(qualityEvents[0].first.sourceQuality == Quality::BitwisePerfect);
    CHECK(qualityEvents[0].first.pipelineQuality == Quality::BitwisePerfect);
    CHECK(qualityEvents[0].first.fullyVerified == false);
    CHECK(qualityEvents[0].second == true);
  }

  TEST_CASE("Player - failed stage preserves audio generation and prepared lookahead")
  {
    auto const fixturePath = requireAudioFixture("basic_metadata.flac");
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));

    auto const currentItem =
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{1}, .input = PlaybackInput{.filePath = fixturePath}};
    REQUIRE(player.play(currentItem));
    announceBarrierRoute(*probePtr, executor);

    auto const nextItem =
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{2}, .input = PlaybackInput{.filePath = fixturePath}};
    auto const preparedNextRes = player.prepareNext(nextItem);
    REQUIRE(preparedNextRes);
    auto const audioGeneration = player.audioPlaybackGeneration();
    REQUIRE(preparedNextRes->generation == audioGeneration);

    auto candidateRes = player.stagePlayback(Engine::PlaybackItem{
      .id = Engine::PlaybackItemId{3},
      .input = PlaybackInput{.filePath = "/missing/staged.flac"},
    });
    REQUIRE_FALSE(candidateRes);
    CHECK(player.audioPlaybackGeneration() == audioGeneration);
    CHECK(player.clearPreparedNext() == nextItem.id);
    probePtr->publishGraph(barrierSinkGraph());
    CHECK(executor.tryDrainUntil([&] { return hasFlowNode(player, "barrier-sink"); }));
  }

  TEST_CASE("Player - blocked asynchronous preparation leaves executor and stop responsive", "[concurrency]")
  {
    auto gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "blocked.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{100}, .input = PlaybackInput{.filePath = "current.flac"}}));
    executor.drain();

    bool completionCalled = false;
    REQUIRE(player.stagePlaybackAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{101}, .input = PlaybackInput{.filePath = "blocked.flac"}},
      {},
      [] { return true; },
      [&](Result<Engine::PreparedPlaybackStart>) { completionCalled = true; }));
    REQUIRE(executor.tryDrainUntil(
      [&] { return gatePtr->blocked.load(std::memory_order_relaxed); }, std::chrono::seconds{5}));

    bool heartbeat = false;
    executor.defer([&] { heartbeat = true; });
    executor.drain();
    CHECK(heartbeat);
    CHECK(player.transport() == Transport::Playing);

    player.stop();
    CHECK(player.transport() == Transport::Idle);
    gatePtr->release.release();
    runtime.requestStop();
    runtime.join();
    executor.drain();

    CHECK_FALSE(completionCalled);
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) > 0);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) ==
          gatePtr->createdPtr->load(std::memory_order_relaxed));
  }

  TEST_CASE("Player - blocked optimistic preroll leaves the callback executor responsive and cancels safely",
            "[concurrency]")
  {
    auto gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const candidatePath = std::filesystem::path{"preroll-blocked.flac"};
    auto decoderFactory = [gatePtr, candidatePath](
                            std::filesystem::path const& path, std::optional<SampleEncoding> optOutputEncoding)
    {
      auto const format = makeEngineTestFormat();
      auto const sourceFormat = signalFormat(format);
      auto decoderPtr = std::make_unique<ScriptedDecoderSession>(DecodedStreamInfo{
        .sourceFormat = sourceFormat,
        .outputFormat = pcmFormat(sourceFormat, optOutputEncoding.value_or(format.encoding)),
        .duration = std::chrono::seconds{2},
        .isLossy = false,
        .codec = AudioCodec::Flac,
      });
      decoderPtr->setReadScript(
        {{.data = std::vector<std::byte>(100000, std::byte{0}), .endOfStream = false}, {.endOfStream = true}});

      if (path == candidatePath)
      {
        gatePtr->createdPtr->fetch_add(1, std::memory_order_relaxed);
        decoderPtr->setDestroyCounter(gatePtr->destroyedPtr);

        if (optOutputEncoding)
        {
          decoderPtr->setReadObserver(
            [gatePtr](std::size_t const readCount)
            {
              if (readCount == 1)
              {
                gatePtr->enterAndWait();
              }
            });
        }
      }

      return decoderPtr;
    };
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, std::move(decoderFactory)};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{201}, .input = PlaybackInput{.filePath = "current.flac"}}));
    executor.drain();

    bool acceptanceCalled = false;
    bool completionCalled = false;
    REQUIRE(player.stagePlaybackAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{202}, .input = PlaybackInput{.filePath = candidatePath}},
      {},
      [&]
      {
        acceptanceCalled = true;
        return true;
      },
      [&](Result<Engine::PreparedPlaybackStart>) { completionCalled = true; }));
    REQUIRE(executor.tryDrainUntil(
      [&] { return gatePtr->blocked.load(std::memory_order_relaxed); }, std::chrono::seconds{5}));

    bool heartbeat = false;
    executor.defer([&] { heartbeat = true; });
    executor.drain();
    CHECK(heartbeat);
    CHECK(player.transport() == Transport::Playing);
    CHECK_FALSE(acceptanceCalled);
    CHECK_FALSE(completionCalled);

    player.cancelStartPreparation();
    gatePtr->release.release();
    runtime.requestStop();
    runtime.join();
    executor.drain();

    CHECK_FALSE(acceptanceCalled);
    CHECK_FALSE(completionCalled);
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) == 2);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) == 2);
  }

  TEST_CASE("Player - explicit cancellation discards a blocked start preparation", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "blocked-start.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    bool acceptanceCalled = false;
    bool completionCalled = false;
    REQUIRE(player.stagePlaybackAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{102}, .input = PlaybackInput{.filePath = "blocked-start.flac"}},
      {},
      [&]
      {
        acceptanceCalled = true;
        return true;
      },
      [&](Result<Engine::PreparedPlaybackStart>) { completionCalled = true; }));
    REQUIRE(gatePtr->tryWaitForEntry());

    player.cancelStartPreparation();
    gatePtr->release.release();
    runtime.requestStop();
    runtime.join();
    executor.drain();

    CHECK_FALSE(acceptanceCalled);
    CHECK_FALSE(completionCalled);
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) > 0);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) ==
          gatePtr->createdPtr->load(std::memory_order_relaxed));
  }

  TEST_CASE("Player - selected device metadata refresh preserves in-flight gapless lookahead", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "next.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    auto const deviceId = DeviceId{"barrier-device"};
    REQUIRE(player.setOutputDevice(kBarrierBackend, deviceId, kProfileShared));
    REQUIRE(player.play({.id = Engine::PlaybackItemId{1}, .input = {.filePath = "current.flac"}}));
    auto const next = Engine::PlaybackItem{.id = Engine::PlaybackItemId{2}, .input = {.filePath = "next.flac"}};
    auto optCompletion = std::optional<Result<Engine::PreparedNextResult>>{};
    REQUIRE(player.prepareNextAsync(
      next, [] { return true; }, [&](auto preparedRes) { optCompletion.emplace(std::move(preparedRes)); }));
    REQUIRE(gatePtr->tryWaitForEntry());
    probePtr->emitDevices({Device{.id = deviceId, .displayName = "Studio monitors", .backendId = kBarrierBackend}});
    executor.drain();
    gatePtr->release.release();

    REQUIRE(executor.tryDrainUntil([&] { return optCompletion.has_value(); }, std::chrono::seconds{5}));
    REQUIRE(*optCompletion);
    CHECK((**optCompletion).transition == Engine::PreparedTransitionMode::Gapless);
    CHECK(player.clearPreparedNext() == next.id);
  }

  TEST_CASE("Player - explicit cancellation discards a blocked lookahead preparation", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "blocked-next.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{103}, .input = PlaybackInput{.filePath = "current.flac"}}));
    bool acceptanceCalled = false;
    bool completionCalled = false;
    REQUIRE(player.prepareNextAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{104}, .input = PlaybackInput{.filePath = "blocked-next.flac"}},
      [&]
      {
        acceptanceCalled = true;
        return true;
      },
      [&](Result<Engine::PreparedNextResult>) { completionCalled = true; }));
    REQUIRE(gatePtr->tryWaitForEntry());

    player.cancelLookaheadPreparation();
    gatePtr->release.release();
    runtime.requestStop();
    runtime.join();
    executor.drain();

    CHECK_FALSE(acceptanceCalled);
    CHECK_FALSE(completionCalled);
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) > 0);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) ==
          gatePtr->createdPtr->load(std::memory_order_relaxed));
  }

  TEST_CASE("Player - replacement suppresses a blocked lookahead for the same item", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "same-next.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{105}, .input = PlaybackInput{.filePath = "current.flac"}}));

    auto const successor =
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{106}, .input = PlaybackInput{.filePath = "same-next.flac"}};
    bool firstAccepted = false;
    bool firstCompleted = false;
    auto releaseWorker = utility::ScopedRegistration{[gatePtr] { gatePtr->release.release(); }};
    auto const firstAdmissionRes = player.prepareNextAsync(
      successor,
      [&]
      {
        firstAccepted = true;
        return true;
      },
      [&](Result<Engine::PreparedNextResult>) { firstCompleted = true; });
    REQUIRE(firstAdmissionRes);
    CHECK(firstAdmissionRes->isPending());
    REQUIRE(gatePtr->tryWaitForEntry());

    bool retiredAtAcceptance = false;
    auto optSecondAdmission = std::optional<LookaheadAdmission>{};
    auto optCompletion = std::optional<Result<Engine::PreparedNextResult>>{};
    auto const secondAdmissionRes = player.prepareNextAsync(
      successor,
      [&]
      {
        retiredAtAcceptance = optSecondAdmission && !optSecondAdmission->isPending();
        return true;
      },
      [&](Result<Engine::PreparedNextResult> preparedRes) { optCompletion.emplace(std::move(preparedRes)); });
    REQUIRE(secondAdmissionRes);
    optSecondAdmission = *secondAdmissionRes;
    CHECK_FALSE(firstAdmissionRes->isPending());
    CHECK(optSecondAdmission->isPending());

    releaseWorker.reset();
    REQUIRE(executor.tryDrainUntil([&] { return optCompletion.has_value(); }, std::chrono::seconds{5}));
    runtime.requestStop();
    runtime.join();
    executor.drain();

    CHECK_FALSE(firstAccepted);
    CHECK_FALSE(firstCompleted);
    CHECK(retiredAtAcceptance);
    CHECK(*optCompletion);
    CHECK_FALSE(secondAdmissionRes->isPending());
  }

  TEST_CASE("Player - start acceptance veto completes exactly once with conflict", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "vetoed-start.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    std::uint32_t acceptanceCount = 0;
    auto completions = std::vector<Result<Engine::PreparedPlaybackStart>>{};

    REQUIRE(player.stagePlaybackAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{107}, .input = PlaybackInput{.filePath = "vetoed-start.flac"}},
      {},
      [&]
      {
        ++acceptanceCount;
        return false;
      },
      [&](Result<Engine::PreparedPlaybackStart> prepared) { completions.push_back(std::move(prepared)); }));
    REQUIRE(gatePtr->tryWaitForEntry());
    gatePtr->release.release();
    REQUIRE(executor.tryDrainUntil([&] { return !completions.empty(); }, std::chrono::seconds{5}));

    CHECK(acceptanceCount == 1);
    REQUIRE(completions.size() == 1);
    REQUIRE_FALSE(completions.front());
    CHECK(completions.front().error().code == Error::Code::Conflict);
  }

  TEST_CASE("Player - worker lookahead acceptance veto completes exactly once with conflict", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "vetoed-next.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{108}, .input = PlaybackInput{.filePath = "current.flac"}}));
    std::uint32_t acceptanceCount = 0;
    auto completions = std::vector<Result<Engine::PreparedNextResult>>{};

    REQUIRE(player.prepareNextAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{109}, .input = PlaybackInput{.filePath = "vetoed-next.flac"}},
      [&]
      {
        ++acceptanceCount;
        return false;
      },
      [&](Result<Engine::PreparedNextResult> prepared) { completions.push_back(std::move(prepared)); }));
    REQUIRE(gatePtr->tryWaitForEntry());
    gatePtr->release.release();
    REQUIRE(executor.tryDrainUntil([&] { return !completions.empty(); }, std::chrono::seconds{5}));

    CHECK(acceptanceCount == 1);
    REQUIRE(completions.size() == 1);
    REQUIRE_FALSE(completions.front());
    CHECK(completions.front().error().code == Error::Code::Conflict);
  }

  TEST_CASE("Player - logical drain-fallback acceptance veto completes exactly once with conflict", "[concurrency]")
  {
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto const format = PcmFormat{.sampleRate = 44100, .channels = 2, .encoding = SampleEncoding::Signed16Le};
    auto player =
      Player{runtime,
             [format](std::filesystem::path const& path, std::optional<SampleEncoding> optOutputEncoding)
             {
               auto const lossy = path.extension() == ".mp3";
               auto info = makeScriptedStreamInfo(format, lossy ? AudioCodec::Mp3 : AudioCodec::Flac, lossy);
               info.outputFormat = pcmFormat(info.sourceFormat, optOutputEncoding.value_or(format.encoding));
               auto decoderPtr = std::make_unique<ScriptedDecoderSession>(info);
               decoderPtr->setReadScript(
                 {{.data = std::vector<std::byte>(4096, std::byte{0}), .endOfStream = false}, {.endOfStream = true}});
               return decoderPtr;
             }};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{110}, .input = PlaybackInput{.filePath = "current.mp3"}}));
    std::uint32_t acceptanceCount = 0;
    auto completions = std::vector<Result<Engine::PreparedNextResult>>{};

    auto const admissionRes = player.prepareNextAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{111}, .input = PlaybackInput{.filePath = "fallback.flac"}},
      [&]
      {
        ++acceptanceCount;
        return false;
      },
      [&](Result<Engine::PreparedNextResult> preparedRes) { completions.push_back(std::move(preparedRes)); });

    REQUIRE(admissionRes);
    CHECK_FALSE(admissionRes->isPending());
    CHECK(acceptanceCount == 1);
    REQUIRE(completions.size() == 1);
    REQUIRE_FALSE(completions.front());
    CHECK(completions.front().error().code == Error::Code::Conflict);
  }

  TEST_CASE("Player - a staged start survives a metadata refresh but not an output switch")
  {
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    auto speakers = Device{.id = DeviceId{"speakers"}, .displayName = "Speakers", .backendId = kBarrierBackend};
    probePtr->emitDevices({speakers});
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, speakers.id, kProfileShared));
    auto stagedRes = player.stagePlayback(
      {.id = Engine::PlaybackItemId{1}, .input = {.filePath = requireAudioFixture("basic_metadata.flac")}});
    REQUIRE(stagedRes);
    auto const generation = player.audioPlaybackGeneration();

    SECTION("updated selected device metadata")
    {
      speakers.displayName = "Studio monitors";
      probePtr->emitDevices({speakers});
      executor.drain();
      REQUIRE(player.audioPlaybackGeneration() == generation);
      auto const commitRes = player.commitPlayback(std::move(*stagedRes));
      REQUIRE(commitRes);
      CHECK(player.isCurrentPlaybackItem(Engine::PlaybackItemId{1}));
      CHECK(player.transport() == Transport::Playing);
      CHECK(probePtr->target() != nullptr);
    }

    SECTION("another selected device")
    {
      auto const dac = Device{.id = DeviceId{"dac"}, .backendId = kBarrierBackend};
      probePtr->emitDevices({speakers, dac});
      executor.drain();
      REQUIRE(player.setOutputDevice(kBarrierBackend, dac.id, kProfileShared));
      auto const replacementGeneration = player.audioPlaybackGeneration();
      auto const commitRes = player.commitPlayback(std::move(*stagedRes));
      REQUIRE_FALSE(commitRes);
      CHECK(commitRes.error().code == Error::Code::Conflict);
      CHECK(player.audioPlaybackGeneration() == replacementGeneration);
      CHECK(player.status().engine.currentDeviceId == dac.id);
      CHECK(player.transport() == Transport::Idle);
      CHECK(probePtr->target() == nullptr);
    }
  }

  TEST_CASE("Player - device discovery preserves an asynchronous start on the same output", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "device-evidence.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    auto optCompletion = std::optional<Result<Engine::PreparedPlaybackStart>>{};
    REQUIRE(player.stagePlaybackAsync(
      Engine::PlaybackItem{
        .id = Engine::PlaybackItemId{105}, .input = PlaybackInput{.filePath = "device-evidence.flac"}},
      {},
      [] { return true; },
      [&](Result<Engine::PreparedPlaybackStart> prepared) { optCompletion.emplace(std::move(prepared)); }));
    REQUIRE(gatePtr->tryWaitForEntry());
    auto device = Device{
      .id = DeviceId{"barrier-device"},
      .displayName = "Barrier Device",
      .description = "Controlled test output",
      .isDefault = true,
      .backendId = kBarrierBackend,
    };

    if (GENERATE(false, true))
    {
      device.description = "Changed output description";
    }

    probePtr->emitDevices({device});
    executor.drain();
    gatePtr->release.release();
    REQUIRE(executor.tryDrainUntil([&] { return optCompletion.has_value(); }, std::chrono::seconds{5}));
    REQUIRE(*optCompletion);
    auto const commitRes = player.commitPlayback(std::move(**optCompletion));
    REQUIRE(commitRes);
    CHECK(commitRes->itemId == Engine::PlaybackItemId{105});
  }

  TEST_CASE("Player - asynchronous start adopts before commit and preserves the old session until settlement",
            "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "replacement.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{110}, .input = PlaybackInput{.filePath = "current.flac"}}));
    executor.drain();
    auto const oldGeneration = player.audioPlaybackGeneration();
    auto* const oldTarget = probePtr->target();

    bool accepted = false;
    bool committed = false;
    REQUIRE(player.stagePlaybackAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{111}, .input = PlaybackInput{.filePath = "replacement.flac"}},
      {},
      [&]
      {
        accepted = true;
        CHECK(player.transport() == Transport::Playing);
        CHECK(player.audioPlaybackGeneration() == oldGeneration);
        CHECK(probePtr->target() == oldTarget);
        return true;
      },
      [&](Result<Engine::PreparedPlaybackStart> preparedStart)
      {
        REQUIRE(preparedStart);
        CHECK(player.transport() == Transport::Playing);
        CHECK(player.audioPlaybackGeneration() == oldGeneration);
        CHECK(probePtr->target() == oldTarget);
        REQUIRE(player.commitPlayback(std::move(*preparedStart)));
        committed = true;
      }));
    REQUIRE(gatePtr->tryWaitForEntry());

    CHECK(player.transport() == Transport::Playing);
    CHECK(player.audioPlaybackGeneration() == oldGeneration);
    CHECK(probePtr->target() == oldTarget);
    gatePtr->release.release();

    REQUIRE(executor.tryDrainUntil([&] { return committed; }, std::chrono::seconds{5}));
    CHECK(accepted);
    CHECK(player.audioPlaybackGeneration() > oldGeneration);
  }

  TEST_CASE("Player - shutdown rejects a blocked preparation completion without owner access", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto player = Player{runtime, makeBlockingPreparationDecoderFactory(gatePtr, "blocked.flac")};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    bool completionCalled = false;

    REQUIRE(player.stagePlaybackAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{120}, .input = PlaybackInput{.filePath = "blocked.flac"}},
      {},
      [] { return true; },
      [&](Result<Engine::PreparedPlaybackStart>) { completionCalled = true; }));
    REQUIRE(gatePtr->tryWaitForEntry());

    player.shutdown();
    gatePtr->release.release();
    runtime.requestStop();
    runtime.join();
    executor.drain();

    CHECK_FALSE(completionCalled);
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) > 0);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) ==
          gatePtr->createdPtr->load(std::memory_order_relaxed));
  }

  TEST_CASE("Player - queued preparation completion is harmless after owner destruction", "[concurrency]")
  {
    auto const gatePtr = std::make_shared<BlockingPreparationGate>();
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto playerPtr = std::make_unique<Player>(runtime, makeBlockingPreparationDecoderFactory(gatePtr, "queued.flac"));
    playerPtr->addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(playerPtr->setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    executor.drain();

    bool acceptanceCalled = false;
    bool completionCalled = false;
    REQUIRE(playerPtr->stagePlaybackAsync(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{121}, .input = PlaybackInput{.filePath = "queued.flac"}},
      {},
      [&]
      {
        acceptanceCalled = true;
        return true;
      },
      [&](Result<Engine::PreparedPlaybackStart>) { completionCalled = true; }));
    REQUIRE(gatePtr->tryWaitForEntry());

    gatePtr->release.release();
    REQUIRE(executor.tryWaitUntilQueuedCount(1, std::chrono::seconds{5}));
    playerPtr.reset();
    executor.drain();
    runtime.requestStop();
    runtime.join();

    CHECK_FALSE(acceptanceCalled);
    CHECK_FALSE(completionCalled);
    CHECK(gatePtr->createdPtr->load(std::memory_order_relaxed) > 0);
    CHECK(gatePtr->destroyedPtr->load(std::memory_order_relaxed) ==
          gatePtr->createdPtr->load(std::memory_order_relaxed));
  }

  TEST_CASE("Player - staging prerolls without activating or replacing the active session")
  {
    auto failureGate = StagedFailureGate{};
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor, makeStagedFailureDecoderFactory("candidate-failure.flac", failureGate)};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));

    auto const currentItem =
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{4}, .input = PlaybackInput{.filePath = "current.flac"}};
    auto const nextItem =
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{5}, .input = PlaybackInput{.filePath = "next.flac"}};
    REQUIRE(player.play(currentItem));
    announceBarrierRoute(*probePtr, executor);
    REQUIRE(player.prepareNext(nextItem));
    auto const audioGeneration = player.audioPlaybackGeneration();
    auto* const activeTarget = probePtr->target();
    REQUIRE(activeTarget != nullptr);

    auto candidateRes = player.stagePlayback(Engine::PlaybackItem{
      .id = Engine::PlaybackItemId{6},
      .input = PlaybackInput{.filePath = "candidate-failure.flac"},
    });
    REQUIRE(candidateRes);
    CHECK_FALSE(failureGate.tryWaitForRead(std::chrono::milliseconds{0}));

    std::size_t stateChangedCount = 0;
    std::size_t failureCount = 0;
    std::size_t endedCount = 0;
    player.setOnStateChanged([&] { ++stateChangedCount; });
    player.setOnPlaybackFailure([&](Engine::PlaybackFailure const&) { ++failureCount; });
    player.setOnTrackEnded([&](Engine::TrackEnded const&) { ++endedCount; });
    executor.drain();
    CHECK(player.audioPlaybackGeneration() == audioGeneration);
    CHECK(player.transport() == Transport::Playing);
    CHECK(probePtr->target() == activeTarget);
    CHECK(player.clearPreparedNext() == nextItem.id);
    CHECK(failureCount == 0);
    CHECK(endedCount == 0);
    CHECK(stateChangedCount == 0);
    probePtr->publishGraph(barrierSinkGraph());
    CHECK(executor.tryDrainUntil([&] { return hasFlowNode(player, "barrier-sink"); }));
  }

  TEST_CASE("Player - accepted play and stop filter an old failure already queued on its executor", "[concurrency]")
  {
    auto const fixturePath = requireAudioFixture("basic_metadata.flac");
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{10}, .input = PlaybackInput{.filePath = fixturePath}}));
    executor.drain();

    std::size_t failureCount = 0;
    player.setOnPlaybackFailure([&](Engine::PlaybackFailure const&) { ++failureCount; });
    auto const failedGeneration = player.audioPlaybackGeneration();
    auto* const oldTarget = probePtr->target();
    REQUIRE(oldTarget != nullptr);
    oldTarget->handleBackendError("queued old Player failure");
    executor.checkQueued(std::chrono::seconds{5});

    auto barrier = Engine::PreparedCancellationBarrier{};

    SECTION("successful explicit play")
    {
      auto candidateRes = player.stagePlayback(
        Engine::PlaybackItem{.id = Engine::PlaybackItemId{11}, .input = PlaybackInput{.filePath = fixturePath}});
      REQUIRE(candidateRes);
      auto receiptRes = player.commitPlayback(std::move(*candidateRes));
      REQUIRE(receiptRes);
      barrier = receiptRes->cancellationBarrier;
      CHECK(receiptRes->generation == player.audioPlaybackGeneration());
    }

    SECTION("completed stop")
    {
      barrier = player.stopWithBarrier();
      CHECK(player.transport() == Transport::Idle);
    }

    REQUIRE(barrier.covers(failedGeneration));
    executor.drain();
    CHECK(failureCount == 0);
  }

  TEST_CASE("Player - failed committed start advances callback and graph barriers", "[concurrency]")
  {
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor, makeScriptedEngineDecoderFactory()};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));

    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{201}, .input = PlaybackInput{.filePath = "current.flac"}}));
    announceBarrierRoute(*probePtr, executor);
    probePtr->publishGraph(barrierSinkGraph());
    REQUIRE(executor.tryDrainUntil([&] { return hasFlowNode(player, "barrier-sink"); }));
    auto candidateRes = player.stagePlayback(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{202}, .input = PlaybackInput{.filePath = "replacement.flac"}});
    REQUIRE(candidateRes);

    auto const oldAudioGeneration = player.audioPlaybackGeneration();
    std::size_t failureCount = 0;
    player.setOnPlaybackFailure([&](Engine::PlaybackFailure const&) { ++failureCount; });
    probePtr->setOpenError(Error{.code = Error::Code::ResourceBusy, .message = "device busy"});

    auto const committedRes = player.commitPlayback(std::move(*candidateRes));
    REQUIRE(committedRes);
    CHECK_FALSE(committedRes->playbackStarted);
    CHECK(committedRes->generation == committedRes->cancellationBarrier.generation);
    CHECK(player.audioPlaybackGeneration() > oldAudioGeneration);
    CHECK(player.transport() == Transport::Error);
    CHECK(probePtr->target() == nullptr);
    CHECK_FALSE(player.clearPreparedNext());

    REQUIRE(executor.tryDrainUntil([&] { return failureCount == 1; }, std::chrono::seconds{5}));
    executor.drain();
    CHECK_FALSE(hasFlowNode(player, "barrier-sink"));
    probePtr->publishGraph(barrierSinkGraph());
    CHECK(executor.queuedCount() == 0);
    CHECK_FALSE(hasFlowNode(player, "barrier-sink"));
  }

  TEST_CASE("Player - accepted play and stop filter an old route already queued on its executor", "[concurrency]")
  {
    auto const fixturePath = requireAudioFixture("basic_metadata.flac");
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{30}, .input = PlaybackInput{.filePath = fixturePath}}));
    executor.drain();

    auto const oldGeneration = player.audioPlaybackGeneration();
    auto* const oldTarget = probePtr->target();
    REQUIRE(oldTarget != nullptr);
    oldTarget->handleRouteReady("old-route");
    REQUIRE(executor.tryWaitUntilQueuedCount(2, std::chrono::seconds{5}));

    auto barrier = Engine::PreparedCancellationBarrier{};
    bool stopped = false;

    SECTION("successful explicit play")
    {
      auto candidateRes = player.stagePlayback(
        Engine::PlaybackItem{.id = Engine::PlaybackItemId{31}, .input = PlaybackInput{.filePath = fixturePath}});
      REQUIRE(candidateRes);
      auto receiptRes = player.commitPlayback(std::move(*candidateRes));
      REQUIRE(receiptRes);
      barrier = receiptRes->cancellationBarrier;
    }

    SECTION("completed stop")
    {
      barrier = player.stopWithBarrier();
      stopped = true;
    }

    REQUIRE(barrier.covers(oldGeneration));
    executor.drain();
    CHECK(probePtr->routeCount() == 0);

    if (stopped)
    {
      CHECK(player.status().flow.nodes.empty());
    }
  }

  TEST_CASE("Player - accepted commits and stop filter an old track end already queued on its executor",
            "[concurrency]")
  {
    auto const format = PcmFormat{.sampleRate = 1000, .channels = 1, .encoding = SampleEncoding::Signed16Le};
    auto const data = std::vector{std::byte{0x11}, std::byte{0x12}, std::byte{0x13}, std::byte{0x14}};
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor,
                         makePathScriptedDecoderFactory({
                           {.path = "current.flac", .info = makeScriptedStreamInfo(format), .data = data},
                           {.path = "replacement.flac", .info = makeScriptedStreamInfo(format), .data = data},
                         })};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{40}, .input = PlaybackInput{.filePath = "current.flac"}}));
    executor.drain();

    std::size_t endedCount = 0;
    player.setOnTrackEnded([&](Engine::TrackEnded const&) { ++endedCount; });
    auto const oldGeneration = player.audioPlaybackGeneration();
    auto* const oldTarget = probePtr->target();
    REQUIRE(oldTarget != nullptr);
    auto output = std::array<std::byte, 4>{};
    REQUIRE(oldTarget->renderPcm(output).bytesWritten == output.size());
    REQUIRE(oldTarget->renderPcm(output).drained);
    oldTarget->handleDrainComplete();
    REQUIRE(executor.tryWaitUntilQueuedCount(3, std::chrono::seconds{5}));

    auto barrier = Engine::PreparedCancellationBarrier{};
    auto failures = std::vector<Engine::PlaybackFailure>{};
    auto const candidate =
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{41}, .input = PlaybackInput{.filePath = "replacement.flac"}};

    SECTION("successful explicit play")
    {
      auto candidateRes = player.stagePlayback(candidate);
      REQUIRE(candidateRes);
      auto receiptRes = player.commitPlayback(std::move(*candidateRes));
      REQUIRE(receiptRes);
      REQUIRE(receiptRes->playbackStarted);
      barrier = receiptRes->cancellationBarrier;
    }

    SECTION("replacement open fails after accepting the candidate")
    {
      auto candidateRes = player.stagePlayback(candidate);
      REQUIRE(candidateRes);
      player.setOnPlaybackFailure([&](Engine::PlaybackFailure const& failure) { failures.push_back(failure); });
      probePtr->setOpenError(Error{.code = Error::Code::ResourceBusy, .message = "replacement device busy"});
      auto const receiptRes = player.commitPlayback(std::move(*candidateRes));
      REQUIRE(receiptRes);
      REQUIRE_FALSE(receiptRes->playbackStarted);
      barrier = receiptRes->cancellationBarrier;

      REQUIRE(executor.tryDrainUntil([&] { return !failures.empty(); }, std::chrono::seconds{5}));
      executor.drain();
      REQUIRE(failures.size() == 1);
      CHECK(failures.front().itemId == candidate.id);
      CHECK(failures.front().generation == receiptRes->generation);
      CHECK(failures.front().kind == Engine::PlaybackFailureKind::RouteActivation);
      CHECK(failures.front().error.code == Error::Code::ResourceBusy);
      CHECK_FALSE(failures.front().recoverable);
    }

    SECTION("completed stop")
    {
      barrier = player.stopWithBarrier();
    }

    REQUIRE(barrier.covers(oldGeneration));
    executor.drain();
    CHECK(endedCount == 0);
  }

  TEST_CASE("Player - queued gapless route resubscribes the graph after the executor applies the advance",
            "[concurrency]")
  {
    auto const format = PcmFormat{.sampleRate = 1000, .channels = 1, .encoding = SampleEncoding::Signed16Le};
    auto const firstData = std::vector{std::byte{0x21}, std::byte{0x22}, std::byte{0x23}, std::byte{0x24}};
    auto const secondData = std::vector{std::byte{0x31}, std::byte{0x32}, std::byte{0x33}, std::byte{0x34}};
    auto probePtr = std::make_shared<SynchronousGraphProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor,
                         makePathScriptedDecoderFactory({
                           {.path = "first.flac", .info = makeScriptedStreamInfo(format), .data = firstData},
                           {.path = "second.flac", .info = makeScriptedStreamInfo(format), .data = secondData},
                         })};
    player.addProvider(std::make_unique<SynchronousGraphProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kSynchronousGraphBackend, DeviceId{"route-a"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{50}, .input = PlaybackInput{.filePath = "first.flac"}}));
    REQUIRE(executor.tryDrainUntil([&] { return probePtr->subscriptionCount() == 1; }, std::chrono::seconds{5}));

    bool advanced = false;
    player.setOnTrackAdvanced([&](Engine::TrackAdvanced const&) { advanced = true; });
    auto const preparedRes = player.prepareNext(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{51}, .input = PlaybackInput{.filePath = "second.flac"}});
    REQUIRE(preparedRes);
    REQUIRE(preparedRes->transition == Engine::PreparedTransitionMode::Gapless);
    auto* const target = probePtr->target();
    REQUIRE(target != nullptr);
    auto output = std::array<std::byte, 4>{};
    REQUIRE(target->renderPcm(output).bytesWritten == output.size());
    REQUIRE(target->renderPcm(output).bytesWritten == output.size());

    REQUIRE(
      executor.tryDrainUntil([&] { return advanced && probePtr->subscriptionCount() == 2; }, std::chrono::seconds{5}));
    auto const lock = std::scoped_lock{probePtr->mutex};
    CHECK(probePtr->activeRoute == "route-a");
  }

  TEST_CASE("Player - prepared source failure preserves item and audio generation on executor forwarding",
            "[concurrency]")
  {
    auto const format = PcmFormat{.sampleRate = 44100, .channels = 2, .encoding = SampleEncoding::Signed16Le};
    auto const factory = [format](std::filesystem::path const& path, std::optional<SampleEncoding> optOutputEncoding)
    {
      auto const sourceFormat = signalFormat(format);
      auto decoderPtr = std::make_unique<ScriptedDecoderSession>(DecodedStreamInfo{
        .sourceFormat = sourceFormat,
        .outputFormat = pcmFormat(sourceFormat, optOutputEncoding.value_or(format.encoding)),
        .duration = std::chrono::seconds{1},
        .isLossy = false,
        .codec = AudioCodec::Flac,
      });

      if (auto data = std::vector<std::byte>(100000, std::byte{0}); path == "prepared-failure.flac")
      {
        decoderPtr->setReadScript({
          {.data = data, .endOfStream = false},
          {
            .endOfStream = false,
            .res = std::unexpected{Error{.code = Error::Code::IoError, .message = "prepared decode failed"}},
          },
        });
      }
      else
      {
        decoderPtr->setReadScript({{.data = std::move(data), .endOfStream = false}, {.endOfStream = true}});
      }

      return decoderPtr;
    };
    auto const probePtr = std::make_shared<BarrierBackendProbe>();
    auto executor = QueuedExecutor{};
    auto player = Player{executor, factory};
    player.addProvider(std::make_unique<BarrierProvider>(probePtr));
    executor.drain();
    REQUIRE(player.setOutputDevice(kBarrierBackend, DeviceId{"barrier-device"}, kProfileShared));
    REQUIRE(player.play(
      Engine::PlaybackItem{.id = Engine::PlaybackItemId{20}, .input = PlaybackInput{.filePath = "current.flac"}}));
    executor.drain();

    auto failures = std::vector<Engine::PlaybackFailure>{};
    player.setOnPlaybackFailure([&](Engine::PlaybackFailure const& failure) { failures.push_back(failure); });
    auto const preparedItem = Engine::PlaybackItem{
      .id = Engine::PlaybackItemId{21},
      .input = PlaybackInput{.filePath = "prepared-failure.flac"},
    };
    auto const preparedRes = player.prepareNext(preparedItem);
    REQUIRE(preparedRes);
    REQUIRE(executor.tryDrainUntil([&] { return !failures.empty(); }, std::chrono::seconds{5}));

    REQUIRE(failures.size() == 1);
    CHECK(failures.front().kind == Engine::PlaybackFailureKind::Decode);
    CHECK(failures.front().itemId == preparedItem.id);
    CHECK(failures.front().generation == preparedRes->generation);
    CHECK(failures.front().error.message == "prepared decode failed");
    CHECK(failures.front().recoverable);
    CHECK(player.transport() == Transport::Playing);
  }

  TEST_CASE("Player - adding a null provider leaves output availability unchanged")
  {
    auto executor = rt::test::InlineExecutor{};
    auto player = Player{executor};

    player.addProvider(nullptr);

    auto const snap = player.status();
    CHECK(snap.availableBackends.empty());
    CHECK(snap.engine.backendId == kBackendNone);
    CHECK(snap.engine.currentDeviceId == "null");
  }

  TEST_CASE("Player - seeking without a source leaves elapsed unchanged")
  {
    auto executor = rt::test::InlineExecutor{};
    auto player = Player{executor};

    player.seek(std::chrono::seconds{1});

    CHECK(player.status().engine.elapsed == std::chrono::milliseconds{0});
  }

  TEST_CASE("Player - volume and mute controls update engine-backed status")
  {
    auto executor = rt::test::InlineExecutor{};
    auto player = Player{executor};

    CHECK(player.setVolume(0.6F));
    CHECK(player.status().engine.volume == Catch::Approx{0.6F});

    CHECK(player.setMuted(true));
    CHECK(player.status().engine.muted == true);

    CHECK(player.toggleMute());
    CHECK(player.status().engine.muted == false);
  }

  TEST_CASE("Player - provider state outlives backend shutdown")
  {
    struct Events final
    {
      void recordEvent(std::string_view eventName) noexcept
      {
        if (count >= values.size())
        {
          hasOverflow = true;
          return;
        }

        values[count++] = eventName;
      }

      std::array<std::string_view, 3> values{};
      std::size_t count = 0;
      bool hasOverflow = false;
    };

    struct LifetimeBackend final : NullBackend
    {
      explicit LifetimeBackend(Events& eventsRef)
        : events{eventsRef}
      {
      }

      LifetimeBackend(LifetimeBackend const&) = delete;
      LifetimeBackend& operator=(LifetimeBackend const&) = delete;
      LifetimeBackend(LifetimeBackend&&) = delete;
      LifetimeBackend& operator=(LifetimeBackend&&) = delete;

      ~LifetimeBackend() override { close(); }

      void close() noexcept override
      {
        if (!closed)
        {
          events.recordEvent("backend close");
          closed = true;
        }
      }

      BackendId backendId() const override { return kBackendAlsa; }
      ProfileId profileId() const override { return kProfileExclusive; }

      Events& events;
      bool closed = false;
    };

    struct LifetimeProvider final : BackendProvider
    {
      explicit LifetimeProvider(Events& eventsRef)
        : events{eventsRef}
      {
      }

      LifetimeProvider(LifetimeProvider const&) = delete;
      LifetimeProvider& operator=(LifetimeProvider const&) = delete;
      LifetimeProvider(LifetimeProvider&&) = delete;
      LifetimeProvider& operator=(LifetimeProvider&&) = delete;

      ~LifetimeProvider() override { events.recordEvent("provider destroy"); }

      void shutdown() noexcept override { events.recordEvent("provider shutdown"); }

      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        callback({
          Device{
            .id = DeviceId{"alsa-device"},
            .displayName = "ALSA Device",
            .description = "ALSA",
            .backendId = kBackendAlsa,
          },
        });
        return {};
      }

      Status status() const override
      {
        return {
          .descriptor = {.id = kBackendAlsa, .supportedProfiles = {{.id = kProfileExclusive}}},
          .devices =
            {
              Device{
                .id = DeviceId{"alsa-device"},
                .displayName = "ALSA Device",
                .description = "ALSA",
                .backendId = kBackendAlsa,
              },
            },
        };
      }

      std::unique_ptr<Backend> createBackend(Device const& /*device*/, ProfileId const& /*profile*/) override
      {
        return std::make_unique<LifetimeBackend>(events);
      }

      utility::ScopedRegistration subscribeGraph(std::string_view /*routeAnchor*/,
                                                 OnGraphChangedCallback /*callback*/) override
      {
        return {};
      }

      Events& events;
    };

    auto events = Events{};

    {
      auto executor = rt::test::InlineExecutor{};
      auto player = Player{executor};
      player.addProvider(std::make_unique<LifetimeProvider>(events));
      CHECK(player.setOutputDevice(kBackendAlsa, DeviceId{"alsa-device"}, kProfileExclusive));
    }

    // Order: provider shutdown, engine destroy (backend close), provider destroy. Backends that touch
    // provider-owned state during close() (e.g. AlsaGraphRegistry) need the provider still alive.
    CHECK_FALSE(events.hasOverflow);
    CHECK(events.count == events.values.size());
    CHECK(events.values == std::array{std::string_view{"provider shutdown"},
                                      std::string_view{"backend close"},
                                      std::string_view{"provider destroy"}});
  }
} // namespace ao::audio::test
