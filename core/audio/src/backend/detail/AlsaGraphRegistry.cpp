// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/backend/detail/AlsaGraphRegistry.h"

#include "audio/backend/detail/AudioBackendVolumeMath.h"
#include "audio/backend/detail/BackendGraphRegistry.h"
#include "audio/backend/detail/BackendObserverDispatcher.h"
#include <ao/audio/ChannelDeliveryEvidence.h>
#include <ao/audio/NodeFormat.h>
#include <ao/audio/flow/Graph.h>
#include <ao/utility/ScopedRegistration.h>

#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ao::audio::backend::detail
{
  struct AlsaGraphPublicationState final
  {
    explicit AlsaGraphPublicationState(std::shared_ptr<BackendObserverDispatcher> dispatcherPtr)
      : registry{std::move(dispatcherPtr)}
    {
    }

    BackendGraphRegistry registry;
  };

  namespace
  {
    bool isUnity(float volume) noexcept
    {
      return std::abs(volume - 1.0F) < kVolumeEpsilon;
    }

    flow::Graph buildGraph(AlsaRouteState const& state)
    {
      auto graph = flow::Graph{};

      auto optStreamFormat = std::optional<NodeFormat>{};
      auto optSinkFormat = std::optional<NodeFormat>{};

      if (state.optMode)
      {
        // This native stream may be privately permuted. PcmFormat's mask
        // implies canonical slot order, so it must not label native slots with
        // the render target's canonical input mask. Keep storage facts here;
        // delivery evidence and the endpoint set describe the established map.
        auto nativeStorage = state.optMode->clientFormat;
        nativeStorage.speakerMask = 0;
        optStreamFormat = nativeStorage;

        // Hardware precision remains useful even when positions are unknown.
        if (state.optMode->optEndpoint)
        {
          optSinkFormat = state.optMode->optEndpoint->signalFormat;
        }
      }

      graph.nodes.push_back({
        .id = "alsa-stream",
        .type = flow::NodeType::Stream,
        .name = "ALSA Stream",
        .optFormat = optStreamFormat,
        .objectPath = "",
        .channelDelivery = state.optMode ? state.optMode->channelDelivery : ChannelDeliveryEvidence{},
      });

      auto sink = flow::Node{
        .id = "alsa-sink",
        .type = flow::NodeType::Sink,
        .name = state.displayName.empty() ? "ALSA" : state.displayName,
        .optFormat = optSinkFormat,
        .objectPath = state.routeAnchor,
        .channelDelivery = state.optMode ? state.optMode->channelDelivery : ChannelDeliveryEvidence{},
      };

      sink.isMuted = state.muted;

      if (state.volumeMode == AlsaVolumeControlMode::SoftwareGain)
      {
        sink.maxSoftwareGain = state.volume;
        sink.minSoftwareGain = state.volume;
      }

      if (!isUnity(state.volume))
      {
        if (state.volumeMode == AlsaVolumeControlMode::HardwareMixer)
        {
          sink.hardwareVolumeNotUnity = true;
        }
        else if (state.volumeMode == AlsaVolumeControlMode::SoftwareGain)
        {
          sink.softwareVolumeNotUnity = true;
        }
        else
        {
          sink.unclassifiedVolumeNotUnity = true;
        }
      }

      graph.nodes.push_back(std::move(sink));
      graph.connections.push_back(
        {.sourceId = "alsa-stream", .destinationId = "alsa-sink", .isActive = state.optMode.has_value()});

      return graph;
    }
  } // namespace

  AlsaGraphPublisher::AlsaGraphPublisher(std::shared_ptr<AlsaGraphPublicationState> statePtr)
    : _statePtr{std::move(statePtr)}
  {
  }

  BackendGraphRegistry::PendingDelivery AlsaGraphPublisher::preparePublish(AlsaRouteState const& state) const
  {
    if (!_statePtr)
    {
      return {};
    }

    return _statePtr->registry.preparePublish(state.routeAnchor, buildGraph(state));
  }

  void AlsaGraphPublisher::publish(AlsaRouteState state) const
  {
    preparePublish(state).deliver();
  }

  void AlsaGraphPublisher::clear(std::string_view const routeAnchor) const
  {
    if (_statePtr)
    {
      _statePtr->registry.clear(routeAnchor);
    }
  }

  AlsaGraphRegistry::AlsaGraphRegistry(std::shared_ptr<BackendObserverDispatcher> dispatcherPtr)
    : _statePtr{std::make_shared<AlsaGraphPublicationState>(std::move(dispatcherPtr))}
  {
  }

  AlsaGraphRegistry::~AlsaGraphRegistry()
  {
    shutdown();
  }

  utility::ScopedRegistration AlsaGraphRegistry::subscribe(std::string_view const routeAnchor, Callback callback)
  {
    auto const statePtr = _statePtr;
    auto const anchor = std::string{routeAnchor};
    return statePtr->registry.subscribe(anchor, std::move(callback), buildGraph(AlsaRouteState{.routeAnchor = anchor}));
  }

  utility::ScopedRegistration AlsaGraphRegistry::subscribeWithDelivery(std::string_view const routeAnchor,
                                                                       DeliveryCallback callback)
  {
    auto const statePtr = _statePtr;
    auto const anchor = std::string{routeAnchor};
    return statePtr->registry.subscribeWithDelivery(
      anchor, std::move(callback), buildGraph(AlsaRouteState{.routeAnchor = anchor}));
  }

  AlsaGraphPublisher AlsaGraphRegistry::publisher() const
  {
    return AlsaGraphPublisher{_statePtr};
  }

  void AlsaGraphRegistry::publish(AlsaRouteState state) const
  {
    publisher().publish(std::move(state));
  }

  void AlsaGraphRegistry::clear(std::string_view const routeAnchor) const
  {
    publisher().clear(routeAnchor);
  }

  void AlsaGraphRegistry::shutdown(bool const deliverTerminal) noexcept
  {
    auto const statePtr = _statePtr;
    statePtr->registry.shutdown(deliverTerminal);
  }
} // namespace ao::audio::backend::detail
