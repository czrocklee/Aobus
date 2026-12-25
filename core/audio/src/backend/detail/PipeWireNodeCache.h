// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "audio/backend/detail/PipeWireFormatParsing.h"
#include "audio/backend/detail/PipeWireMonitorParsing.h"
#include "audio/backend/detail/PipeWireRuntime.h"
#include <ao/audio/flow/Graph.h>

extern "C"
{
#include <pipewire/node.h>
}

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace ao::audio::backend::detail
{
  struct PipeWireMonitorState;

  struct PipeWireNodeBinding final
  {
    std::uint32_t id = kPwIdAny;
    PipeWireMonitorState* state = nullptr;
    PwProxyPtr<::pw_node> proxyPtr;
    SpaHookGuard listener;
  };

  class PipeWireNodeCache final
  {
  public:
    auto const& records() const noexcept { return _records; }
    NodeRecord& record(std::uint32_t id);
    auto& formats() noexcept { return _formats; }
    SinkProps& props(std::uint32_t id);

    bool hasStreamBinding(std::uint32_t id) const;
    bool hasSinkBinding(std::uint32_t id) const;
    void bindStream(std::unique_ptr<PipeWireNodeBinding> bindingPtr);
    void bindSink(std::unique_ptr<PipeWireNodeBinding> bindingPtr);
    void clearBindings();
    bool tryRemoveNode(std::uint32_t id);
    void detachUnsubscribedStreams(std::unordered_set<std::uint32_t> const& subscribedStreamIds);
    flow::Node convertToAudioNode(std::uint32_t id,
                                  std::uint32_t streamId,
                                  std::unordered_set<std::uint32_t> const& downstreamNodeIdSet) const;

  private:
    void clearObservations(std::uint32_t id);

    std::unordered_map<std::uint32_t, NodeRecord> _records;
    std::unordered_map<std::uint32_t, RawStreamFormat> _formats;
    std::unordered_map<std::uint32_t, SinkProps> _props;
    std::unordered_map<std::uint32_t, std::unique_ptr<PipeWireNodeBinding>> _streamBindings;
    std::unordered_map<std::uint32_t, std::unique_ptr<PipeWireNodeBinding>> _sinkBindings;
  };
} // namespace ao::audio::backend::detail
