// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/layout/shell/LayoutSession.h>

#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/component/LayoutComponentStateStore.h>
#include <ao/uimodel/layout/component/LayoutStatePromoter.h>
#include <ao/uimodel/layout/component/LayoutSurface.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace ao::uimodel
{
  LayoutBuildSnapshot::LayoutBuildSnapshot(LayoutComponentStateDocument componentState,
                                           std::uint64_t const generation,
                                           bool const editMode)
    : _componentState{std::move(componentState)}, _generation{generation}, _editMode{editMode}
  {
  }

  ComponentStateBinding::ComponentStateBinding(LayoutSession& session,
                                               LayoutBuildSnapshot const& snapshot,
                                               LayoutSurface const surface,
                                               LayoutNode const& node)
    : _session{&session}
    , _componentId{node.id}
    , _type{node.type}
    , _presetId{snapshot.presetId()}
    , _baselineHash{componentBaselineHash(node)}
    , _generation{snapshot.generation()}
    , _persistable{!snapshot.isEditMode() && surface == LayoutSurface::Main && !node.id.empty() &&
                   !snapshot.presetId().empty() && session._componentStateStore != nullptr,}
    , _optRestored{resolveComponentState(snapshot.componentState(), _componentId, _type, _baselineHash)}
  {
  }

  bool ComponentStateBinding::canWrite() const noexcept
  {
    return _persistable && !_session->isEditMode() && _session->_generation == _generation &&
           _session->presetId() == _presetId;
  }

  void ComponentStateBinding::stage(LayoutValueMap state)
  {
    if (!canWrite())
    {
      return;
    }

    _session->_componentState.components[_componentId] = LayoutComponentStateEntry{
      .type = _type,
      .stateVersion = kStateEntryVersion,
      .baselineHash = _baselineHash,
      .state = std::move(state),
    };
    ++_session->_interactionRevision;
  }

  void ComponentStateBinding::flush()
  {
    if (canWrite())
    {
      _session->flushComponentState();
    }
  }

  void ComponentStateBinding::write(LayoutValueMap state)
  {
    stage(std::move(state));
    flush();
  }

  LayoutSession::LayoutSession(LayoutComponentStateStore* const componentStateStore)
    : _componentStateStore{componentStateStore}
  {
  }

  LayoutPresetSelection LayoutSession::selectPreset(std::string_view const requestedPresetId,
                                                    std::span<std::string_view const> const supportedPresetIds,
                                                    std::string_view const fallbackPresetId)
  {
    auto const requestedSupported =
      !requestedPresetId.empty() && std::ranges::contains(supportedPresetIds, requestedPresetId);

    if (requestedSupported)
    {
      return {.presetId = std::string{requestedPresetId}, .usedFallback = false};
    }

    return {.presetId = std::string{fallbackPresetId}, .usedFallback = !requestedPresetId.empty()};
  }

  std::string LayoutSession::activeOrDefaultPresetId(std::string_view const activePresetId)
  {
    return activePresetId.empty() ? std::string{kDefaultPresetId} : std::string{activePresetId};
  }

  LayoutComponentStateDocument LayoutSession::emptyComponentState(std::string_view const presetId)
  {
    return LayoutComponentStateDocument{.preset = std::string{presetId}};
  }

  std::optional<LayoutBuildSnapshot> LayoutSession::buildSnapshot() const
  {
    return buildSnapshot(_componentState, _editMode);
  }

  std::optional<LayoutBuildSnapshot> LayoutSession::buildSnapshot(LayoutComponentStateDocument const& componentState,
                                                                  bool const editMode) const
  {
    if (_generation == std::numeric_limits<std::uint64_t>::max())
    {
      return std::nullopt;
    }

    return LayoutBuildSnapshot{componentState, _generation + 1, editMode};
  }

  ComponentStateBinding LayoutSession::stateFor(LayoutBuildSnapshot const& snapshot,
                                                LayoutSurface const surface,
                                                LayoutNode const& node)
  {
    return ComponentStateBinding{*this, snapshot, surface, node};
  }

  void LayoutSession::flushComponentState()
  {
    if (_checkpointRevision != _interactionRevision && _componentStateStore->trySave(presetId(), _componentState))
    {
      _checkpointRevision = _interactionRevision;
    }
  }

  void LayoutSession::advanceGeneration(std::uint64_t const generation)
  {
    AO_EXPECTS(generation == _generation + 1, "A layout generation must commit exactly once and in order");
    _generation = generation;
  }

  void LayoutSession::apply(LayoutDocument layout,
                            LayoutComponentStateDocument componentState,
                            std::uint64_t const generation,
                            bool const retainPendingWrites)
  {
    advanceGeneration(generation);

    if (!retainPendingWrites || componentState.preset != presetId() || componentState.components.empty())
    {
      _checkpointRevision = _interactionRevision;
    }

    _layout = std::move(layout);
    _componentState = std::move(componentState);
  }

  Result<std::optional<PanelSizePromotion>> LayoutSession::preparePanelSizePromotion() const
  {
    auto promotionRes = promotePanelSizeDefaults(_layout, _componentState);

    if (promotionRes && presetId().empty())
    {
      if (auto& optPromotion = *promotionRes; optPromotion)
      {
        optPromotion->componentState.preset = kDefaultPresetId;
      }
    }

    return promotionRes;
  }
} // namespace ao::uimodel
