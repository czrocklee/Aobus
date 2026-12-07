// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/audio/flow/Graph.h>

namespace ao::audio
{
  struct AudioRouteFormatState;
}

namespace ao::audio::detail
{
  /// Aobus source, decoder, and engine nodes followed by the system graph, with the engine feeding the first
  /// system stream node.
  flow::Graph mergePlaybackFlow(AudioRouteFormatState const& route, flow::Graph const& systemGraph);
} // namespace ao::audio::detail
