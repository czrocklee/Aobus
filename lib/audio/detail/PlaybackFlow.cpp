// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "PlaybackFlow.h"

#include <ao/AudioCodecText.h>
#include <ao/audio/AudioRouteFormatState.h>
#include <ao/audio/flow/Graph.h>

#include <string>
#include <utility>

namespace ao::audio::detail
{
  flow::Graph mergePlaybackFlow(AudioRouteFormatState const& route, flow::Graph const& systemGraph)
  {
    auto const codecName = audioCodecName(route.codec);
    auto sourceName = codecName.empty() ? std::string{"Source"} : std::string{codecName};

    auto graph = flow::Graph{
      .nodes =
        {
          // The source node carries the track's native format and lossy-ness; the
          // decoder node carries the PCM it emits. Keeping them separate makes any
          // container padding (source -> decoder bit-depth change) a first-class
          // transition rather than a hidden property of a single conflated node.
          flow::Node{.id = "ao-source",
                     .type = flow::NodeType::Source,
                     .name = std::move(sourceName),
                     .optFormat = route.sourceFormat,
                     .isLossySource = route.isLossySource,
                     .sourceChannelLayout = route.sourceChannelLayout},
          flow::Node{.id = "ao-decoder",
                     .type = flow::NodeType::Decoder,
                     .name = "Decoded PCM",
                     .optFormat = route.decoderOutputFormat},
          flow::Node{.id = "ao-engine",
                     .type = flow::NodeType::Engine,
                     .name = "Aobus Engine",
                     .optFormat = route.engineOutputFormat},
        },
      .connections =
        {
          flow::Connection{.sourceId = "ao-source", .destinationId = "ao-decoder", .isActive = true},
          flow::Connection{.sourceId = "ao-decoder", .destinationId = "ao-engine", .isActive = true},
        },
    };

    for (auto const& node : systemGraph.nodes)
    {
      graph.nodes.push_back(node);
    }

    for (auto const& link : systemGraph.connections)
    {
      graph.connections.push_back(link);
    }

    auto streamNodeId = std::string{};

    for (auto const& node : systemGraph.nodes)
    {
      if (node.type == flow::NodeType::Stream)
      {
        streamNodeId = node.id;
        break;
      }
    }

    if (!streamNodeId.empty())
    {
      graph.connections.push_back({.sourceId = "ao-engine", .destinationId = streamNodeId, .isActive = true});
    }

    return graph;
  }
} // namespace ao::audio::detail
