// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "lib/audio/NullBackend.h"
#include "test/audio/AudioFixtureSupport.h"
#include "test/audio/BackendTestSupport.h"
#include "test/audio/ScriptedDecoderSession.h"
#include "test/runtime/AppRuntimeTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "test/runtime/PlaybackTransportTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/LoopExecutor.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/ChannelDeliveryEvidence.h>
#include <ao/audio/ChannelLayoutEvidence.h>
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputCatalog.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/Quality.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/Transport.h>
#include <ao/audio/flow/Graph.h>
#include <ao/rt/PlaybackState.h>

#include <catch2/catch_test_macros.hpp>
#include <fakeit.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    audio::flow::Graph verifiedSystemGraph()
    {
      auto const format =
        audio::PcmFormat{.sampleRate = 44100, .channels = 2, .encoding = audio::SampleEncoding::Signed16Le};
      return audio::flow::Graph{
        .nodes =
          {
            audio::flow::Node{.id = "system-stream",
                              .type = audio::flow::NodeType::Stream,
                              .name = "System Stream",
                              .optFormat = format},
            audio::flow::Node{
              .id = "system-sink", .type = audio::flow::NodeType::Sink, .name = "System Sink", .optFormat = format},
          },
        .connections =
          {
            audio::flow::Connection{.sourceId = "system-stream", .destinationId = "system-sink", .isActive = true},
          },
      };
    }
  } // namespace

  TEST_CASE("PlaybackTransport output device - publishes confirmed selection without premature quality")
  {
    auto fixture = PlaybackTransportFixture<InlineExecutor>{};

    fixture.onDevicesChangedCb(fixture.status.devices);

    bool outputChangedFired = false;
    auto lastOutputDevice = audio::OutputDeviceSelection{};
    auto sub2 = fixture.playbackTransport.onOutputDeviceChanged(
      [&](auto const& ev) noexcept
      {
        outputChangedFired = true;
        lastOutputDevice = ev;
      });

    auto qualityEvents = std::vector<PlaybackTransport::QualityChanged>{};
    auto sub3 =
      fixture.playbackTransport.onQualityChanged([&](auto const& ev) noexcept { qualityEvents.push_back(ev); });

    fixture.playbackTransport.setOutputDevice(
      audio::BackendId{"mock_backend"}, audio::DeviceId{"mock_device"}, audio::ProfileId{audio::kProfileShared});
    CHECK(outputChangedFired);
    // setOutputDevice publishes the engine-confirmed selection taken from the
    // refreshed state, not the raw request, so the emitted event mirrors
    // state().output.selectedDevice exactly (and stays consistent with the
    // auto-select path that also emits state.output.selectedDevice).
    CHECK(lastOutputDevice.backendId == audio::BackendId{"mock_backend"});
    CHECK(lastOutputDevice.deviceId == audio::DeviceId{"mock_device"});
    CHECK(lastOutputDevice.profileId == audio::ProfileId{audio::kProfileShared});
    CHECK(lastOutputDevice == fixture.playbackTransport.state().output.selectedDevice);
    CHECK(qualityEvents.empty());
  }

  TEST_CASE("PlaybackTransport output device - publishes confirmed quality after route readiness")
  {
    auto qualityFixture = PlaybackTransportFixture<QueuedExecutor>{};
    auto routedQualityEvents = std::vector<PlaybackTransport::QualityChanged>{};
    auto qualitySub = qualityFixture.playbackTransport.onQualityChanged([&](auto const& ev) noexcept
                                                                        { routedQualityEvents.push_back(ev); });

    qualityFixture.onDevicesChangedCb(qualityFixture.status.devices);
    qualityFixture.executor.drain();
    CHECK(routedQualityEvents.empty());

    auto const testFile = audio::test::requireAudioFixture("basic_metadata.flac");
    auto const desc =
      playbackRequest(TrackId{1}, testFile.string(), "Fake Track", "Fake Artist", std::chrono::minutes{2});
    REQUIRE(qualityFixture.playbackTransport.play(desc, ListId{1}));
    REQUIRE(qualityFixture.renderTarget != nullptr);

    qualityFixture.renderTarget->handleRouteReady("mock_anchor");
    REQUIRE(qualityFixture.executor.tryDrainUntil(
      [&] { return !routedQualityEvents.empty() && routedQualityEvents.back().ready; }));

    // Backends may publish intermediate graph updates while a route settles.
    // The service contract is the final ready payload, not an exact event count.
    auto const& qualityEvent = routedQualityEvents.back();
    auto const& state = qualityFixture.playbackTransport.state();
    CHECK(qualityEvent.quality.overall == audio::Quality::BitwisePerfect);
    CHECK(qualityEvent.quality == state.quality);
    CHECK(qualityEvent.ready);
    CHECK(qualityEvent.ready == state.ready);
  }

  TEST_CASE("PlaybackTransport output device - publishes channel confidence independently of numerical quality")
  {
    auto origin = audio::ChannelLayoutOrigin::Unknown;
    auto expectedConfidence = audio::ChannelConfidence::Unknown;

    SECTION("identified scripted source with mapped delivery")
    {
      origin = audio::ChannelLayoutOrigin::Identified;
      expectedConfidence = audio::ChannelConfidence::Verified;
    }

    SECTION("inferred scripted source with mapped delivery")
    {
      origin = audio::ChannelLayoutOrigin::Inferred;
      expectedConfidence = audio::ChannelConfidence::Inferred;
    }

    auto const format = audio::PcmFormat{
      .sampleRate = 44100, .channels = 2, .encoding = audio::SampleEncoding::Signed16Le, .speakerMask = 0x3};
    // Synthetic decoder facts exercise runtime propagation, not shipping decoder
    // provenance. Source history enters only through the existing decoder factory.
    auto const factory = [format, origin](auto const&, std::optional<audio::SampleEncoding> optOutputEncoding)
    {
      auto const sourceFormat = audio::signalFormat(format);
      auto decoderPtr = std::make_unique<audio::test::ScriptedDecoderSession>(audio::DecodedStreamInfo{
        .sourceFormat = sourceFormat,
        .outputFormat = audio::pcmFormat(sourceFormat, optOutputEncoding.value_or(format.encoding)),
        .duration = std::chrono::milliseconds{10},
        .isLossy = false,
        .sourceChannelLayout = {.origin = origin}});
      // PCM and EOF fit in preroll; no render loop or background decode wait is needed.
      decoderPtr->setReadScript({{.data = std::vector<std::byte>(1764, std::byte{0})}, {.endOfStream = true}});
      return decoderPtr;
    };
    auto fixture = PlaybackTransportFixture<QueuedExecutor>{factory};
    auto qualityEvents = std::vector<PlaybackTransport::QualityChanged>{};
    auto qualitySub =
      fixture.playbackTransport.onQualityChanged([&](auto const& event) noexcept { qualityEvents.push_back(event); });

    fixture.onDevicesChangedCb(fixture.status.devices);
    fixture.executor.drain();

    auto const request = playbackRequest(
      TrackId{1}, "scripted-channel-layout.flac", "Scripted Channel Layout", "Aobus", std::chrono::milliseconds{10});
    REQUIRE(fixture.playbackTransport.play(request, ListId{1}));
    REQUIRE(fixture.renderTarget != nullptr);

    fixture.renderTarget->handleRouteReady("mock_anchor");
    REQUIRE(fixture.executor.tryDrainUntil([&] { return static_cast<bool>(fixture.onGraphChangedCb); }));

    auto graph = verifiedSystemGraph();

    // The controlled provider independently reports FL/FR native delivery,
    // never source provenance or an ao-source.
    for (auto& node : graph.nodes)
    {
      node.channelDelivery = {.isMapped = true, .nativeSpeakerMask = 0x3};
    }

    fixture.onGraphChangedCb(graph);
    REQUIRE(fixture.executor.tryDrainUntil(
      [&]
      {
        return !qualityEvents.empty() && qualityEvents.back().ready &&
               qualityEvents.back().quality.channelConfidence == expectedConfidence;
      }));

    auto const mappedState = fixture.playbackTransport.state();
    auto const mappedEvent = qualityEvents.back();
    CHECK(mappedState.ready);
    CHECK(mappedState.quality.channelConfidence == expectedConfidence);
    CHECK(mappedState.quality.sourceQuality == audio::Quality::BitwisePerfect);
    CHECK(mappedState.quality.pipelineQuality == audio::Quality::BitwisePerfect);
    CHECK(mappedState.quality.overall == audio::Quality::BitwisePerfect);
    CHECK(mappedState.quality.fullyVerified);
    CHECK(mappedEvent.ready);
    CHECK(mappedEvent.quality.channelConfidence == expectedConfidence);
    CHECK(mappedEvent.quality == mappedState.quality);

    auto const eventCount = qualityEvents.size();
    // Withdraw only the sink's mapping proof, retaining its complete identity
    // and every numerical format. Confidence alone must reach state and observers.
    graph.nodes.back().channelDelivery.isMapped = false;
    fixture.onGraphChangedCb(graph);
    REQUIRE(fixture.executor.tryDrainUntil(
      [&]
      {
        return qualityEvents.size() > eventCount &&
               qualityEvents.back().quality.channelConfidence == audio::ChannelConfidence::Unverified;
      }));

    auto expectedQuality = mappedState.quality;
    expectedQuality.channelConfidence = audio::ChannelConfidence::Unverified;
    auto const& state = fixture.playbackTransport.state();
    auto const& event = qualityEvents.back();
    CHECK(state.quality.channelConfidence == audio::ChannelConfidence::Unverified);
    CHECK(state.quality == expectedQuality);
    CHECK(state.ready == mappedState.ready);
    CHECK(state.nowPlaying == mappedState.nowPlaying);
    CHECK(state.output == mappedState.output);
    CHECK(event.quality.channelConfidence == audio::ChannelConfidence::Unverified);
    CHECK(event.quality == expectedQuality);
    CHECK(event.ready == mappedEvent.ready);
  }

  TEST_CASE("PlaybackTransport output device - device notification auto-configures output device before first play")
  {
    // A fixture receives its first device notification just before the play
    // request; the notification auto-selects the first available output device.
    auto fixture = PlaybackTransportFixture<InlineExecutor>{};
    fixture.onDevicesChangedCb(fixture.status.devices);

    auto const fixturePath = audio::test::requireAudioFixture("basic_metadata.flac").string();
    auto const desc = playbackRequest(TrackId{1}, fixturePath, "Fake Track", "Fake Artist", std::chrono::minutes{2});

    CHECK(fixture.playbackTransport.play(desc, ListId{1}));
    CHECK(fixture.playbackTransport.state().nowPlaying.trackId == TrackId{1});
  }

  TEST_CASE("PlaybackTransport output device - paused playback continues to publish graph quality changes")
  {
    auto fixture = PlaybackTransportFixture<QueuedExecutor>{};
    auto qualityEvents = std::vector<PlaybackTransport::QualityChanged>{};
    auto qualitySub =
      fixture.playbackTransport.onQualityChanged([&](auto const& event) noexcept { qualityEvents.push_back(event); });

    fixture.onDevicesChangedCb(fixture.status.devices);
    fixture.executor.drain();

    auto const testFile = audio::test::requireAudioFixture("basic_metadata.flac");
    auto const request =
      playbackRequest(TrackId{1}, testFile.string(), "Paused Quality", "Aobus", std::chrono::minutes{2});
    REQUIRE(fixture.playbackTransport.play(request, ListId{1}));
    REQUIRE(fixture.renderTarget != nullptr);

    fixture.renderTarget->handleRouteReady("mock_anchor");
    REQUIRE(fixture.executor.tryDrainUntil([&] { return static_cast<bool>(fixture.onGraphChangedCb); }));

    fixture.onGraphChangedCb(verifiedSystemGraph());
    REQUIRE(fixture.executor.tryDrainUntil(
      [&]
      {
        return !qualityEvents.empty() &&
               qualityEvents.back().quality.pipelineQuality == audio::Quality::BitwisePerfect &&
               qualityEvents.back().quality.fullyVerified;
      }));

    fixture.playbackTransport.pause();
    REQUIRE(fixture.playbackTransport.state().transport == audio::Transport::Paused);

    auto interventionGraph = verifiedSystemGraph();
    interventionGraph.nodes.front().softwareVolumeNotUnity = true;
    interventionGraph.nodes.front().maxSoftwareGain = 0.5F;
    fixture.onGraphChangedCb(interventionGraph);
    REQUIRE(fixture.executor.tryDrainUntil(
      [&] { return qualityEvents.back().quality.pipelineQuality == audio::Quality::LinearIntervention; }));

    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Paused);
    CHECK(qualityEvents.back().ready);
    CHECK(qualityEvents.back().quality.pipelineQuality == audio::Quality::LinearIntervention);
  }

  TEST_CASE("PlaybackTransport - a restored concrete output cannot start the alternative route")
  {
    // The DAC refuses native open, independently of whether discovery still lists it.
    // The other backend instance represents a working system-default output.
    auto dac = PlaybackFixtureSpyBackend{};
    auto fixture = PlaybackTransportFixture<QueuedExecutor>{};
    auto const backend = fixture.status.descriptor.id;
    auto const dacId = audio::DeviceId{"studio-dac"};
    auto const systemDefault = audio::Device{.id = {}, .isDefault = true, .backendId = backend};
    fakeit::When(Method(dac.mock(), backendId)).AlwaysReturn(backend);
    fakeit::When(Method(dac.mock(), open))
      .AlwaysReturn(std::unexpected{
        audio::BackendOpenFailure{.error = Error{.code = Error::Code::DeviceNotFound, .message = "DAC disconnected"}}});
    fakeit::When(Method(fixture.mockProvider, createBackend))
      .AlwaysDo([&](audio::Device const& device, audio::ProfileId const&)
                { return device.id == dacId ? dac.makeProxy() : fixture.spyBackendPtr->makeProxy(); });

    bool expectDacOpen = false;

    SECTION("the DAC is requested before the first discovery callback")
    {
      fixture.playbackTransport.setOutputDevice(backend, dacId, audio::kProfileShared);
      fixture.onDevicesChangedCb({systemDefault});
      fixture.executor.drain();
    }

    SECTION("the default was already configured before the DAC was restored")
    {
      fixture.onDevicesChangedCb({systemDefault});
      fixture.executor.drain();
      fixture.playbackTransport.setOutputDevice(backend, dacId, audio::kProfileShared);
    }

    SECTION("the restored backend is not installed on this machine")
    {
      fixture.onDevicesChangedCb({systemDefault});
      fixture.executor.drain();
      fixture.playbackTransport.setOutputDevice(audio::BackendId{"absent-backend"}, dacId, audio::kProfileShared);
    }

    SECTION("the restored device is present but its preferred profile is unsupported")
    {
      fixture.onDevicesChangedCb({systemDefault, audio::Device{.id = dacId, .backendId = backend}});
      fixture.executor.drain();
      fixture.playbackTransport.setOutputDevice(backend, dacId, audio::kProfileExclusive);
      auto const request =
        audio::OutputDeviceSelection{.backendId = backend, .deviceId = dacId, .profileId = audio::kProfileExclusive};
      CHECK(fixture.playbackTransport.state().output.optPendingOutputSelection == request);
    }

    SECTION("a stale discovery result still lists the disconnected DAC")
    {
      fixture.onDevicesChangedCb({systemDefault, audio::Device{.id = dacId, .backendId = backend}});
      fixture.executor.drain();
      fixture.playbackTransport.setOutputDevice(backend, dacId, audio::kProfileShared);
      expectDacOpen = true;
    }

    auto const file = audio::test::requireAudioFixture("basic_metadata.flac");
    auto const request = playbackRequest(TrackId{1}, file.string(), "Track", "Artist", std::chrono::minutes{2});
    // Command admission alone is not evidence of playback: native open can fail after commit.
    std::ignore = fixture.playbackTransport.play(request, ListId{1});
    fixture.executor.drain();
    CHECK(fixture.playbackTransport.state().transport != audio::Transport::Playing);
    fakeit::Verify(Method(fixture.spyBackendPtr->mock(), open)).Never();
    fakeit::Verify(Method(fixture.spyBackendPtr->mock(), start)).Never();
    fakeit::Verify(Method(dac.mock(), start)).Never();

    if (expectDacOpen)
    {
      fakeit::Verify(Method(dac.mock(), open)).AtLeastOnce();
    }

    // Explicit selection, not a failed playback attempt, releases the alternative output.
    fixture.playbackTransport.setOutputDevice(backend, {}, audio::kProfileShared);
    REQUIRE(fixture.playbackTransport.play(request, ListId{1}));
    fixture.executor.drain();
    CHECK(fixture.playbackTransport.state().transport == audio::Transport::Playing);
    CHECK(fixture.playbackTransport.state().output.selectedDevice.deviceId.empty());
    fakeit::Verify(Method(fixture.spyBackendPtr->mock(), start)).AtLeastOnce();
  }

  TEST_CASE("PlaybackTransport - a fixed ALSA output waits for its exact catalog entry")
  {
    auto creations = std::vector<std::pair<audio::Device, audio::ProfileId>>{};
    auto fixture = PlaybackTransportFixture<InlineExecutor>{};
    auto& transport = fixture.playbackTransport;
    fixture.status.descriptor.id = audio::kBackendAlsa;
    fixture.status.descriptor.supportedProfiles = {{.id = audio::kProfileExclusive}};
    fakeit::When(Method(fixture.mockProvider, status)).AlwaysReturn(fixture.status);
    fakeit::When(Method(fixture.spyBackendPtr->mock(), backendId)).AlwaysReturn(audio::kBackendAlsa);
    fakeit::When(Method(fixture.spyBackendPtr->mock(), profileId)).AlwaysReturn(audio::kProfileExclusive);
    // Player passes references to local selection data; copy both arguments during the call.
    fakeit::When(Method(fixture.mockProvider, createBackend))
      .AlwaysDo(
        [&creations, &fixture](audio::Device const& device, audio::ProfileId const& profile)
        {
          creations.emplace_back(device, profile);
          return fixture.spyBackendPtr->makeProxy();
        });

    auto const preferred = audio::OutputDeviceSelection{
      .backendId = audio::kBackendAlsa,
      .deviceId = audio::DeviceId{"alsa:port:v1:47359d0aaf33dd9ba04fd82851402024382521124e14b484eddf41d9ff1e0b28"},
      .profileId = audio::kProfileExclusive,
    };
    auto const onboard = audio::Device{
      .id = audio::DeviceId{"alsa:port:v1:6526fdc23dd7845d319a78ee9969e4fca64c48b295da0331094f0a9b85af3571"},
      .displayName = "Onboard Audio",
      .isDefault = false,
      .backendId = audio::kBackendAlsa};
    auto const dac = audio::Device{
      .id = preferred.deviceId, .displayName = "USB DAC", .isDefault = false, .backendId = audio::kBackendAlsa};

    transport.setOutputDevice(preferred);
    // A missing or ambiguous identity has no entry in the provider catalog.
    fixture.onDevicesChangedCb({onboard});

    CHECK(transport.state().output.optPendingOutputSelection == preferred);
    CHECK(transport.state().output.selectedDevice.backendId == audio::kBackendNone);
    CHECK_FALSE(transport.state().ready);
    CHECK(creations.empty());

    fixture.onDevicesChangedCb({onboard, dac});

    CHECK(transport.state().output.selectedDevice == preferred);
    CHECK_FALSE(transport.state().output.optPendingOutputSelection);
    CHECK(transport.state().ready);
    REQUIRE(creations.size() == 1);
    auto const& [device, profile] = creations.front();
    CHECK(device == dac);
    CHECK(profile == audio::kProfileExclusive);
  }

  TEST_CASE("PlaybackTransport - a held output preserves the track and position for explicit resume")
  {
    auto fixture = PlaybackTransportFixture<QueuedExecutor>{};
    auto& transport = fixture.playbackTransport;
    fixture.onDevicesChangedCb(fixture.status.devices);
    fixture.executor.drain();
    auto const file = audio::test::requireAudioFixture("basic_metadata.flac");
    // Stale library duration must not turn the interrupted position into an end-of-track command.
    auto const request = playbackRequest(TrackId{1}, file.string(), "Track", "Artist", std::chrono::milliseconds{100});
    REQUIRE(transport.play(request, ListId{1}, std::chrono::milliseconds{250}));
    fixture.executor.drain();
    auto const elapsed = transport.elapsed();
    REQUIRE(elapsed > request.input.duration);
    REQUIRE(elapsed < transport.state().duration);

    auto const dac = audio::Device{.id = audio::DeviceId{"studio-dac"}, .backendId = fixture.status.descriptor.id};
    transport.setOutputDevice(dac.backendId, dac.id, audio::kProfileShared);
    transport.resume();
    fixture.executor.drain();
    REQUIRE(transport.state().transport == audio::Transport::Paused);
    CHECK(transport.elapsed() == elapsed);

    SECTION("A rejected replacement leaves the held track available for Resume")
    {
      auto const other = playbackRequest(TrackId{2}, file.string(), "Other", "Artist", std::chrono::minutes{2});
      CHECK_FALSE(transport.play(other, ListId{1}));
      fixture.onDevicesChangedCb({dac});
      fixture.executor.drain();
      REQUIRE(transport.state().ready);
      CHECK(transport.state().transport == audio::Transport::Paused);
      CHECK(transport.state().nowPlaying.trackId == request.item.trackId);
      fakeit::Verify(Method(fixture.spyBackendPtr->mock(), open)).Once();

      transport.resume();
      fixture.executor.drain();
      CHECK(transport.state().transport == audio::Transport::Playing);
      CHECK(transport.state().output.selectedDevice.deviceId == dac.id);
      CHECK(transport.elapsed() == elapsed);
      fakeit::Verify(Method(fixture.spyBackendPtr->mock(), open)).Exactly(2);
    }

    SECTION("Stop releases the held track but keeps the requested route")
    {
      auto const optPending = transport.state().output.optPendingOutputSelection;
      REQUIRE(optPending);
      std::ignore = transport.stop();
      REQUIRE(transport.state().output.optPendingOutputSelection == optPending);
      CHECK(transport.state().nowPlaying.trackId == kInvalidTrackId);

      fixture.onDevicesChangedCb({dac});
      fixture.executor.drain();
      REQUIRE(transport.state().ready);
      CHECK(transport.state().output.selectedDevice.deviceId == dac.id);
      transport.resume();
      fixture.executor.drain();
      CHECK(transport.state().transport == audio::Transport::Idle);
      fakeit::Verify(Method(fixture.spyBackendPtr->mock(), open)).Once();
    }
  }

  TEST_CASE("PlaybackTransport output device - auto-select notifies device list subscribers")
  {
    auto fixture = PlaybackTransportFixture<InlineExecutor>{};
    bool devicesChangedFired = false;
    auto sub = fixture.playbackTransport.onOutputDevicesChanged([&] noexcept { devicesChangedFired = true; });

    fixture.onDevicesChangedCb(fixture.status.devices);

    CHECK(devicesChangedFired);
    CHECK(fixture.playbackTransport.state().output.selectedDevice.backendId == audio::BackendId{"mock_backend"});
    REQUIRE(fixture.playbackTransport.state().output.availableBackends.size() == 1);
    REQUIRE(fixture.playbackTransport.state().output.availableBackends.front().devices.size() == 1);
  }

  TEST_CASE("PlaybackTransport output device - catalog updates preserve order and output selections")
  {
    auto fixture = PlaybackTransportFixture<InlineExecutor>{};
    auto& transport = fixture.playbackTransport;
    auto const& output = transport.state().output;
    auto const fallback = audio::OutputCatalogEntry{.descriptor = {.id = audio::BackendId{"fallback_backend"}}};

    fixture.status.descriptor.supportedProfiles.push_back(audio::ProfileDescriptor{.id = audio::kProfileExclusive});
    fakeit::When(Method(fixture.mockProvider, status)).AlwaysReturn(fixture.status);
    // Status supplies the descriptor, but the accepted callback supplies the devices.
    auto devices = std::vector{
      audio::Device{.id = audio::DeviceId{"usb-dac"},
                    .displayName = "USB DAC",
                    .description = "USB sound card",
                    .backendId = fixture.status.descriptor.id},
      fixture.status.devices.front(),
    };
    // The unselected device's backend ID must not be stamped from the enclosing descriptor.
    devices.back().backendId = fallback.descriptor.id;
    auto const catalog =
      std::vector{audio::OutputCatalogEntry{.descriptor = fixture.status.descriptor, .devices = devices}, fallback};

    CHECK(output.availableBackends.empty());
    fixture.onDevicesChangedCb(devices);
    addReadyAudioProvider(transport, fallback);
    auto const confirmed = output.selectedDevice;
    REQUIRE(confirmed.backendId == fixture.status.descriptor.id);
    REQUIRE(confirmed.deviceId == devices.front().id);

    SECTION("with only a confirmed route")
    {
      REQUIRE_FALSE(output.optPendingOutputSelection);
    }

    SECTION("while a different route is pending")
    {
      auto const pending = audio::OutputDeviceSelection{.backendId = confirmed.backendId,
                                                        .deviceId = audio::DeviceId{"missing-dac"},
                                                        .profileId = audio::kProfileShared};
      transport.setOutputDevice(pending);
      REQUIRE(output.optPendingOutputSelection == pending);
      REQUIRE(output.selectedDevice == confirmed);
    }

    auto const before = output;
    REQUIRE(before.availableBackends == catalog);
    auto updates = std::vector<OutputState>{};
    auto const devicesSub = transport.onOutputDevicesChanged([&] noexcept { updates.push_back(output); });
    bool selectionChanged = false;
    auto const selectionSub = transport.onOutputDeviceChanged([&](auto const&) noexcept { selectionChanged = true; });

    fixture.onDevicesChangedCb(devices);
    devices.back().description = "Updated mock device description";
    CHECK(output == before);
    fixture.onDevicesChangedCb(devices);
    fixture.onDevicesChangedCb({});

    auto changed = before;
    changed.availableBackends.front().devices = devices;
    auto emptied = before;
    emptied.availableBackends.front().devices.clear();
    REQUIRE(updates.size() == 3);
    CHECK(updates[0] == before);
    CHECK(updates[1] == changed);
    CHECK(updates[1] != before);
    CHECK(updates[2] == emptied);
    CHECK(output == emptied);
    CHECK(before.availableBackends == catalog);
    CHECK_FALSE(selectionChanged);
  }

  TEST_CASE("PlaybackTransport output device - discovery and Play fall back to shared under different conditions")
  {
    auto requestedProfiles = std::vector<audio::ProfileId>{};
    auto fixture = PlaybackTransportFixture<async::LoopExecutor>{};
    auto& transport = fixture.playbackTransport;
    auto const& state = transport.state();
    fakeit::When(Method(fixture.mockProvider, createBackend))
      .AlwaysDo(
        [&](audio::Device const&, audio::ProfileId const& profile)
        {
          requestedProfiles.push_back(profile);
          return fixture.spyBackendPtr->makeProxy();
        });

    SECTION("discovery skips exclusive for an empty default device ID")
    {
      fixture.status.devices.front().id = {};
      fixture.status.descriptor.supportedProfiles = {
        audio::ProfileDescriptor{.id = audio::kProfileExclusive},
        audio::ProfileDescriptor{.id = audio::kProfileShared},
      };
      fakeit::When(Method(fixture.mockProvider, status)).AlwaysReturn(fixture.status);
      fixture.onDevicesChangedCb(fixture.status.devices);
      CHECK(state.output.selectedDevice.deviceId.empty());
    }

    SECTION("Play tries shared when discovery finds no advertised profiles")
    {
      fixture.status.descriptor.supportedProfiles.clear();
      fakeit::When(Method(fixture.mockProvider, status)).AlwaysReturn(fixture.status);
      fixture.onDevicesChangedCb(fixture.status.devices);
      REQUIRE(state.output.availableBackends.size() == 1);
      CHECK(state.output.availableBackends.front().descriptor.supportedProfiles.empty());
      REQUIRE_FALSE(state.ready);
      CHECK(state.output.selectedDevice.backendId == audio::kBackendNone);
      CHECK_FALSE(state.output.optPendingOutputSelection);
      REQUIRE(requestedProfiles.empty());

      auto const file = audio::test::requireAudioFixture("basic_metadata.flac").string();
      auto const request = playbackRequest(TrackId{1}, file, "Track", "Artist", std::chrono::minutes{1});
      REQUIRE(transport.play(request, ListId{1}));
      CHECK(state.output.selectedDevice.deviceId == fixture.status.devices.front().id);
    }

    CHECK(requestedProfiles == std::vector{audio::kProfileShared});
    CHECK(state.ready);
    CHECK(state.output.selectedDevice.backendId == fixture.status.descriptor.id);
    CHECK(state.output.selectedDevice.profileId == audio::kProfileShared);
    CHECK_FALSE(state.output.optPendingOutputSelection);
  }
} // namespace ao::rt::test
