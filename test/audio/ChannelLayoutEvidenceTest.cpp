// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/audio/ChannelLayoutEvidence.h>

#include "lib/audio/detail/PlaybackFlow.h"
#include "lib/audio/detail/RouteTracker.h"
#include <ao/AudioCodec.h>
#include <ao/audio/AudioRouteFormatState.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/ChannelDeliveryEvidence.h>
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/NodeFormat.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/audio/flow/Graph.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <variant>

namespace ao::audio::test
{
  namespace
  {
    // WAVE-style four-speaker identity set: front pair plus back pair.
    constexpr std::uint32_t kQuadMask = 0x33;

    constexpr auto kQuadSourceFormat = SignalFormat{
      .sampleRate = 48000,
      .channels = 4,
      .precisionBits = 24,
      .sampleKind = SampleKind::Integer,
      .speakerMask = kQuadMask,
    };

    constexpr auto kQuadDecoderFormat = PcmFormat{
      .sampleRate = 48000,
      .channels = 4,
      .encoding = SampleEncoding::Signed24In32Le,
      .speakerMask = kQuadMask,
    };

    constexpr auto kQuadEngineFormat = PcmFormat{
      .sampleRate = 48000,
      .channels = 4,
      .encoding = SampleEncoding::Signed32Le,
      .speakerMask = kQuadMask,
    };

    ChannelLayoutEvidence identifiedQuadEvidence()
    {
      return ChannelLayoutEvidence{.origin = ChannelLayoutOrigin::Identified};
    }

    ChannelLayoutEvidence inferredQuadEvidence()
    {
      // Inferred layout: the same effective origin distinction, without raw history.
      return ChannelLayoutEvidence{.origin = ChannelLayoutOrigin::Inferred};
    }

    DecodedStreamInfo quadStreamInfo(ChannelLayoutEvidence evidence)
    {
      return DecodedStreamInfo{
        .sourceFormat = kQuadSourceFormat,
        .outputFormat = kQuadDecoderFormat,
        .isLossy = false,
        .codec = AudioCodec::Flac,
        .sourceChannelLayout = evidence,
      };
    }

    AudioRouteFormatState quadRouteState(ChannelLayoutEvidence evidence)
    {
      return AudioRouteFormatState{
        .sourceFormat = kQuadSourceFormat,
        .decoderOutputFormat = kQuadDecoderFormat,
        .engineOutputFormat = kQuadEngineFormat,
        .isLossySource = false,
        .codec = AudioCodec::Flac,
        .sourceChannelLayout = evidence,
      };
    }
  } // namespace

  TEST_CASE("RouteTracker - decoder and engine updates retain effective speaker masks")
  {
    auto tracker = detail::RouteTracker{};

    SECTION("identified masks are copied into the route snapshot")
    {
      tracker.setDecoder(quadStreamInfo(identifiedQuadEvidence()));
      tracker.setEngineFormat(kQuadEngineFormat);

      auto const state = tracker.state();
      CHECK(state.sourceFormat == kQuadSourceFormat);
      CHECK(state.sourceFormat.speakerMask == kQuadMask);
      CHECK(state.decoderOutputFormat == kQuadDecoderFormat);
      CHECK(state.decoderOutputFormat.speakerMask == kQuadMask);
      CHECK(state.engineOutputFormat == kQuadEngineFormat);
      CHECK(state.engineOutputFormat.speakerMask == kQuadMask);
    }

    SECTION("a channel count alone keeps every mask at zero")
    {
      auto const countOnlySource = SignalFormat{
        .sampleRate = 48000,
        .channels = 4,
        .precisionBits = 24,
        .sampleKind = SampleKind::Integer,
      };
      auto const countOnlyOutput = PcmFormat{
        .sampleRate = 48000,
        .channels = 4,
        .encoding = SampleEncoding::Signed24In32Le,
      };

      tracker.setDecoder(DecodedStreamInfo{
        .sourceFormat = countOnlySource,
        .outputFormat = countOnlyOutput,
        .isLossy = false,
        .codec = AudioCodec::Flac,
        .sourceChannelLayout = ChannelLayoutEvidence{},
      });

      auto const state = tracker.state();
      CHECK(state.sourceFormat.speakerMask == 0);
      CHECK(state.decoderOutputFormat.speakerMask == 0);
      // The engine output stays wholly unassigned until it is set.
      CHECK(state.engineOutputFormat == PcmFormat{});
      CHECK(state.engineOutputFormat.speakerMask == 0);
    }
  }

  TEST_CASE("RouteTracker - an evidence-only decoder refresh changes the snapshot without changing formats")
  {
    auto tracker = detail::RouteTracker{};
    tracker.setDecoder(quadStreamInfo(identifiedQuadEvidence()));
    auto const before = tracker.state();

    tracker.setDecoder(quadStreamInfo(inferredQuadEvidence()));
    auto const after = tracker.state();

    // The effective format chain is unchanged...
    CHECK(before.sourceFormat == after.sourceFormat);
    CHECK(before.decoderOutputFormat == after.decoderOutputFormat);
    CHECK(before.engineOutputFormat == after.engineOutputFormat);
    CHECK(before.codec == after.codec);
    CHECK(before.isLossySource == after.isLossySource);
    // ...but each setDecoder copies the current source evidence, so the
    // snapshot itself differs.
    CHECK(before != after);
    CHECK(before.sourceChannelLayout == identifiedQuadEvidence());
    CHECK(after.sourceChannelLayout == inferredQuadEvidence());
  }

  TEST_CASE("RouteTracker - clear resets formats, evidence, and anchor")
  {
    auto tracker = detail::RouteTracker{};
    tracker.setDecoder(quadStreamInfo(identifiedQuadEvidence()));
    tracker.setEngineFormat(kQuadEngineFormat);
    tracker.setAnchor(kBackendNone, "hw:0,0");
    REQUIRE(tracker.anchor());
    CHECK(tracker.anchor()->id == "hw:0,0");
    REQUIRE(tracker.state() != AudioRouteFormatState{});

    tracker.clear();

    CHECK(tracker.state() == AudioRouteFormatState{});
    CHECK(tracker.state().sourceChannelLayout == ChannelLayoutEvidence{});
    CHECK_FALSE(tracker.anchor().has_value());
  }

  TEST_CASE("PlaybackFlow - a route carries source evidence and keeps format masks on every node")
  {
    auto const graph = detail::mergePlaybackFlow(quadRouteState(identifiedQuadEvidence()), flow::Graph{});
    REQUIRE(graph.nodes.size() == 3);

    auto const sourceIt = std::ranges::find(graph.nodes, std::string_view{"ao-source"}, &flow::Node::id);
    REQUIRE(sourceIt != graph.nodes.end());
    CHECK(sourceIt->type == flow::NodeType::Source);
    // Only the source node carries the decoder's layout evidence.
    CHECK(sourceIt->sourceChannelLayout == identifiedQuadEvidence());
    REQUIRE(sourceIt->optFormat);
    CHECK(*sourceIt->optFormat == NodeFormat{kQuadSourceFormat});
    CHECK(std::get<SignalFormat>(*sourceIt->optFormat).speakerMask == kQuadMask);

    auto const decoderIt = std::ranges::find(graph.nodes, std::string_view{"ao-decoder"}, &flow::Node::id);
    REQUIRE(decoderIt != graph.nodes.end());
    REQUIRE(decoderIt->optFormat);
    CHECK(*decoderIt->optFormat == NodeFormat{kQuadDecoderFormat});
    CHECK(std::get<PcmFormat>(*decoderIt->optFormat).speakerMask == kQuadMask);
    CHECK(decoderIt->sourceChannelLayout == ChannelLayoutEvidence{});

    auto const engineIt = std::ranges::find(graph.nodes, std::string_view{"ao-engine"}, &flow::Node::id);
    REQUIRE(engineIt != graph.nodes.end());
    REQUIRE(engineIt->optFormat);
    CHECK(*engineIt->optFormat == NodeFormat{kQuadEngineFormat});
    CHECK(std::get<PcmFormat>(*engineIt->optFormat).speakerMask == kQuadMask);
    CHECK(engineIt->sourceChannelLayout == ChannelLayoutEvidence{});
  }

  TEST_CASE("PlaybackFlow - changing only source layout evidence changes the merged graph without changing formats")
  {
    auto const before = detail::mergePlaybackFlow(quadRouteState(identifiedQuadEvidence()), flow::Graph{});
    auto const after = detail::mergePlaybackFlow(quadRouteState(inferredQuadEvidence()), flow::Graph{});

    CHECK(before != after);
    CHECK(before.connections == after.connections);
    REQUIRE(before.nodes.size() == after.nodes.size());

    for (std::size_t index = 0; index < before.nodes.size(); ++index)
    {
      CHECK(before.nodes[index].id == after.nodes[index].id);
      CHECK(before.nodes[index].type == after.nodes[index].type);
      CHECK(before.nodes[index].name == after.nodes[index].name);
      CHECK(before.nodes[index].optFormat == after.nodes[index].optFormat);
    }

    auto const sourceBefore = std::ranges::find(before.nodes, std::string_view{"ao-source"}, &flow::Node::id);
    auto const sourceAfter = std::ranges::find(after.nodes, std::string_view{"ao-source"}, &flow::Node::id);
    REQUIRE(sourceBefore != before.nodes.end());
    REQUIRE(sourceAfter != after.nodes.end());
    CHECK(sourceBefore->sourceChannelLayout == identifiedQuadEvidence());
    CHECK(sourceAfter->sourceChannelLayout == inferredQuadEvidence());
  }

  TEST_CASE("PlaybackFlow - changing source layout evidence preserves mapped system channel delivery")
  {
    auto const canonical =
      PcmFormat{.sampleRate = 48000, .channels = 2, .encoding = SampleEncoding::Signed16Le, .speakerMask = 0x3};
    auto native = canonical;
    native.speakerMask = 0;
    auto const delivery = ChannelDeliveryEvidence{.isMapped = true, .nativeSpeakerMask = 0x3};
    auto const systemGraph = flow::Graph{
      .nodes = {flow::Node{.id = "native-stream",
                           .type = flow::NodeType::Stream,
                           .optFormat = native,
                           .channelDelivery = delivery},
                flow::Node{
                  .id = "native-sink", .type = flow::NodeType::Sink, .optFormat = native, .channelDelivery = delivery}},
      .connections = {{.sourceId = "native-stream", .destinationId = "native-sink"}},
    };
    auto const routeWith = [&](ChannelLayoutEvidence evidence)
    {
      return AudioRouteFormatState{.sourceFormat = signalFormat(canonical),
                                   .decoderOutputFormat = canonical,
                                   .engineOutputFormat = canonical,
                                   .sourceChannelLayout = evidence};
    };
    auto const identifiedEvidence = ChannelLayoutEvidence{.origin = ChannelLayoutOrigin::Identified};
    auto const inferredEvidence = ChannelLayoutEvidence{.origin = ChannelLayoutOrigin::Inferred};

    auto const identified = detail::mergePlaybackFlow(routeWith(identifiedEvidence), systemGraph);
    REQUIRE(identified.nodes.size() == 5);
    REQUIRE(analyzeAudioQuality(identified).channelConfidence == ChannelConfidence::Verified);

    auto const inferred = detail::mergePlaybackFlow(routeWith(inferredEvidence), systemGraph);
    REQUIRE(inferred.nodes.size() == 5);
    auto const quality = analyzeAudioQuality(inferred);
    CHECK(quality.channelConfidence == ChannelConfidence::Inferred);
    CHECK(quality.pipelineQuality == Quality::BitwisePerfect);
    CHECK(inferred.nodes[0].sourceChannelLayout == inferredEvidence);
    CHECK(inferred.nodes[3].channelDelivery == identified.nodes[3].channelDelivery);
  }

  TEST_CASE("QualityAnalyzer - identified and inferred source histories retain equal numerical quality")
  {
    // A pure synthetic playback path. The native sink keeps an explicit raw
    // mask of zero and no delivery evidence: it never inherits the source
    // history, and no channel verification is asserted.
    auto const makeGraph = [](ChannelLayoutEvidence evidence)
    {
      auto const sourceFormat = SignalFormat{
        .sampleRate = 48000,
        .channels = 4,
        .precisionBits = 32,
        .sampleKind = SampleKind::Integer,
        .speakerMask = kQuadMask,
      };
      auto const concreteFormat = PcmFormat{
        .sampleRate = 48000,
        .channels = 4,
        .encoding = SampleEncoding::Signed32Le,
        .speakerMask = kQuadMask,
      };
      auto const nativeSinkFormat = PcmFormat{
        .sampleRate = 48000,
        .channels = 4,
        .encoding = SampleEncoding::Signed32Le,
        .speakerMask = 0,
      };

      return flow::Graph{
        .nodes =
          {
            flow::Node{.id = "ao-source",
                       .type = flow::NodeType::Source,
                       .name = "FLAC",
                       .optFormat = sourceFormat,
                       .sourceChannelLayout = evidence},
            flow::Node{.id = "ao-decoder", .type = flow::NodeType::Decoder, .optFormat = concreteFormat},
            flow::Node{.id = "ao-engine", .type = flow::NodeType::Engine, .optFormat = concreteFormat},
            flow::Node{.id = "native-sink", .type = flow::NodeType::Sink, .optFormat = nativeSinkFormat},
          },
        .connections =
          {
            flow::Connection{.sourceId = "ao-source", .destinationId = "ao-decoder", .isActive = true},
            flow::Connection{.sourceId = "ao-decoder", .destinationId = "ao-engine", .isActive = true},
            flow::Connection{.sourceId = "ao-engine", .destinationId = "native-sink", .isActive = true},
          },
      };
    };

    auto const identifiedResult = analyzeAudioQuality(makeGraph(identifiedQuadEvidence()));
    auto const inferredResult = analyzeAudioQuality(makeGraph(inferredQuadEvidence()));

    // Origin history never creates a numerical intervention or a hidden PCM
    // mode key. Native delivery stays unproved for both histories.
    CHECK(identifiedResult.sourceQuality == inferredResult.sourceQuality);
    CHECK(identifiedResult.pipelineQuality == inferredResult.pipelineQuality);
    CHECK(identifiedResult.overall == inferredResult.overall);
    CHECK(identifiedResult.channelConfidence == inferredResult.channelConfidence);
    CHECK(identifiedResult.channelConfidence == ChannelConfidence::Unverified);
    // fullyVerified keeps its format-presence contract: every node reported a
    // format and the path reaches a Sink. This is not channel verification.
    CHECK(identifiedResult.fullyVerified);
    CHECK(identifiedResult.overall == Quality::BitwisePerfect);
    REQUIRE(identifiedResult.assessments.size() == 4);
    REQUIRE(inferredResult.assessments.size() == 4);
    CHECK(identifiedResult.assessments[0].nodeId == "ao-source");
    CHECK(identifiedResult.assessments[3].nodeId == "native-sink");
  }
} // namespace ao::audio::test
