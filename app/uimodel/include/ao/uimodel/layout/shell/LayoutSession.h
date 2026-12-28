// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/component/LayoutStatePromoter.h>
#include <ao/uimodel/layout/component/LayoutSurface.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace ao::uimodel
{
  class LayoutComponentStateStore;

  struct LayoutPresetSelection final
  {
    std::string presetId;
    bool usedFallback = false;
  };

  /**
   * @brief Immutable inputs captured for one candidate layout build.
   *
   * The state document is owned rather than borrowed. A rejected candidate can
   * therefore tear down after its caller's working copy changes, while every
   * component binding still compares against the generation it was built for.
   */
  class LayoutBuildSnapshot final
  {
  public:
    std::string_view presetId() const noexcept { return _componentState.preset; }
    LayoutComponentStateDocument const& componentState() const noexcept { return _componentState; }
    std::uint64_t generation() const noexcept { return _generation; }
    bool isEditMode() const noexcept { return _editMode; }

  private:
    friend class LayoutSession;

    LayoutBuildSnapshot(LayoutComponentStateDocument componentState, std::uint64_t generation, bool editMode);

    LayoutComponentStateDocument _componentState;
    std::uint64_t _generation = 0;
    bool _editMode = false;
  };

  class LayoutSession;

  class ComponentStateBinding final
  {
  public:
    std::optional<LayoutComponentStateEntry> const& restored() const noexcept { return _optRestored; }
    bool canWrite() const noexcept;
    /// Stage changes in the live session without I/O. Any flush or write from this generation
    /// saves the whole preset, including other bindings' staged changes.
    void stage(LayoutValueMap state);
    void flush();
    void write(LayoutValueMap state);

  private:
    friend class LayoutSession;

    ComponentStateBinding(LayoutSession& session,
                          LayoutBuildSnapshot const& snapshot,
                          LayoutSurface surface,
                          LayoutNode const& node);

    LayoutSession* _session = nullptr;
    std::string _componentId;
    std::string _type;
    std::string _presetId;
    std::string _baselineHash;
    std::uint64_t _generation = 0;
    bool _persistable = false;
    std::optional<LayoutComponentStateEntry> _optRestored;
  };

  class LayoutSession final
  {
  public:
    static constexpr std::string_view kDefaultPresetId = "classic";

    explicit LayoutSession(LayoutComponentStateStore* componentStateStore = nullptr);
    ~LayoutSession() = default;

    LayoutSession(LayoutSession const&) = delete;
    LayoutSession& operator=(LayoutSession const&) = delete;
    LayoutSession(LayoutSession&&) = delete;
    LayoutSession& operator=(LayoutSession&&) = delete;

    static LayoutPresetSelection selectPreset(std::string_view requestedPresetId,
                                              std::span<std::string_view const> supportedPresetIds,
                                              std::string_view fallbackPresetId = kDefaultPresetId);
    static std::string activeOrDefaultPresetId(std::string_view activePresetId);
    static LayoutComponentStateDocument emptyComponentState(std::string_view presetId);

    std::string_view presetId() const noexcept { return _componentState.preset; }
    LayoutDocument const& layout() const noexcept { return _layout; }
    LayoutComponentStateDocument const& componentState() const noexcept { return _componentState; }
    std::uint64_t interactionRevision() const noexcept { return _interactionRevision; }
    std::uint64_t checkpointRevision() const noexcept { return _checkpointRevision; }
    std::uint64_t generation() const noexcept { return _generation; }
    bool isEditMode() const noexcept { return _editMode; }

    std::optional<LayoutBuildSnapshot> buildSnapshot() const;
    std::optional<LayoutBuildSnapshot> buildSnapshot(LayoutComponentStateDocument const& componentState,
                                                     bool editMode) const;

    ComponentStateBinding stateFor(LayoutBuildSnapshot const& snapshot, LayoutSurface surface, LayoutNode const& node);

    /// Checkpoint pending interactions before retiring a generation whose state should survive.
    void flushComponentState();
    void advanceGeneration(std::uint64_t generation);
    void apply(LayoutDocument layout,
               LayoutComponentStateDocument componentState,
               std::uint64_t generation,
               bool retainPendingWrites = false);
    void setEditMode(bool const editMode) noexcept { _editMode = editMode; }

    Result<std::optional<PanelSizePromotion>> preparePanelSizePromotion() const;

  private:
    friend class ComponentStateBinding;

    LayoutDocument _layout;
    LayoutComponentStateDocument _componentState;
    LayoutComponentStateStore* _componentStateStore = nullptr;
    std::uint64_t _generation = 1;
    std::uint64_t _interactionRevision = 0;
    std::uint64_t _checkpointRevision = 0;
    bool _editMode = false;
  };
} // namespace ao::uimodel
