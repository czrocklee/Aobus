// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/backend/detail/PipeWireNodeCache.h"

#include "audio/backend/detail/PipeWireMonitorParsing.h"
#include <ao/audio/ChannelDeliveryEvidence.h>
#include <ao/audio/flow/Graph.h>

#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <unordered_set>
#include <utility>

namespace ao::audio::backend::detail
{
  NodeRecord& PipeWireNodeCache::record(std::uint32_t id)
  {
    return _records[id];
  }

  SinkProps& PipeWireNodeCache::props(std::uint32_t id)
  {
    return _props[id];
  }

  bool PipeWireNodeCache::hasStreamBinding(std::uint32_t id) const
  {
    return _streamBindings.contains(id);
  }

  bool PipeWireNodeCache::hasSinkBinding(std::uint32_t id) const
  {
    return _sinkBindings.contains(id);
  }

  void PipeWireNodeCache::bindStream(std::unique_ptr<PipeWireNodeBinding> bindingPtr)
  {
    _streamBindings[bindingPtr->id] = std::move(bindingPtr);
  }

  void PipeWireNodeCache::bindSink(std::unique_ptr<PipeWireNodeBinding> bindingPtr)
  {
    _sinkBindings[bindingPtr->id] = std::move(bindingPtr);
  }

  void PipeWireNodeCache::clearBindings()
  {
    _streamBindings.clear();
    _sinkBindings.clear();
  }

  bool PipeWireNodeCache::tryRemoveNode(std::uint32_t id)
  {
    auto const removedStream = _streamBindings.erase(id);
    auto const removedSink = _sinkBindings.erase(id);
    clearObservations(id);
    return _records.erase(id) != 0 || removedStream != 0 || removedSink != 0;
  }

  void PipeWireNodeCache::detachUnsubscribedStreams(std::unordered_set<std::uint32_t> const& subscribedStreamIds)
  {
    for (auto it = _streamBindings.begin(); it != _streamBindings.end();)
    {
      if (subscribedStreamIds.contains(it->first))
      {
        ++it;
        continue;
      }

      auto const id = it->first;
      it = _streamBindings.erase(it);

      if (!hasSinkBinding(id))
      {
        clearObservations(id);
      }
    }
  }

  flow::Node PipeWireNodeCache::convertToAudioNode(std::uint32_t id,
                                                   std::uint32_t streamId,
                                                   std::unordered_set<std::uint32_t> const& downstreamNodeIdSet) const
  {
    auto const it = _records.find(id);

    if (it == _records.end())
    {
      if (id == streamId)
      {
        return flow::Node{
          .id = std::format("{}", id),
          .type = flow::NodeType::Stream,
          .name = "Aobus Playback",
          .optFormat = std::nullopt,
        };
      }

      return flow::Node{};
    }

    bool const isSink = isSinkMediaClass(it->second.mediaClass);
    bool const isRs = (id == streamId);
    auto type = flow::NodeType::ExternalSource;

    if (isRs)
    {
      type = flow::NodeType::Stream;
    }
    else if (isSink)
    {
      type = flow::NodeType::Sink;
    }
    else if (downstreamNodeIdSet.contains(id))
    {
      type = flow::NodeType::Intermediary;
    }

    auto name = it->second.nodeNick;

    if (name.empty())
    {
      name = it->second.nodeName.empty() ? it->second.objectPath : it->second.nodeName;
    }

    auto node =
      flow::Node{.id = std::format("{}", id), .type = type, .name = name, .objectPath = it->second.objectPath};

    if (auto const optFormatIt = _formats.find(id); optFormatIt != _formats.end())
    {
      auto const& observed = optFormatIt->second;
      node.optFormat = observed.format;
      node.channelDelivery = observed.channelDelivery();
    }

    if (auto const propsIt = _props.find(id); propsIt != _props.end())
    {
      auto const& sinkProps = propsIt->second;
      auto const volumeCls = sinkProps.classifyVolume(isRs ? SinkProps::VolumeClassificationScope::Stream
                                                           : SinkProps::VolumeClassificationScope::Sink);
      node.hardwareVolumeNotUnity = volumeCls.hardwareNotUnity;
      node.softwareVolumeNotUnity = volumeCls.softwareNotUnity;
      node.maxSoftwareGain = volumeCls.maxSoftwareGain;
      node.minSoftwareGain = volumeCls.minSoftwareGain;
      node.unclassifiedVolumeNotUnity = volumeCls.unclassifiedNotUnity;
      node.maxUnclassifiedGain = volumeCls.maxUnclassifiedGain;
      node.minUnclassifiedGain = volumeCls.minUnclassifiedGain;
      node.isMuted = sinkProps.isMuted || sinkProps.isSoftMuted;
    }

    return node;
  }

  void PipeWireNodeCache::clearObservations(std::uint32_t id)
  {
    _formats.erase(id);
    _props.erase(id);
  }
} // namespace ao::audio::backend::detail
