// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackPresentation.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ao::rt
{
  class WorkspaceService;
}

namespace ao::uimodel
{
  enum class TrackPresentationMenuItemType : std::uint8_t
  {
    Preset,
    Separator,
    CreateCustomView,
  };

  struct TrackPresentationMenuItem final
  {
    TrackPresentationMenuItemType type = TrackPresentationMenuItemType::Separator;
    std::optional<rt::TrackPresetId> optId = {};
    std::string label = {};
    bool enabled = true;
    std::string disabledReason = {};

    bool operator==(TrackPresentationMenuItem const&) const = default;
  };

  class TrackPresentationCatalog final
  {
  public:
    TrackPresentationCatalog(rt::WorkspaceService& workspace, i18n::MessageCatalog textCatalog);

    std::span<rt::TrackPresentationPreset const> builtinPresets() const noexcept;
    std::span<rt::CustomTrackPresentationPreset const> customPresentations() const noexcept;

    std::optional<rt::TrackPresentationSpec> specForId(rt::TrackPresetId const& id) const;
    std::string labelFor(rt::TrackPresetId const& id) const;
    std::vector<TrackPresentationMenuItem> menuItems() const;

    void addCustomPresentation(rt::CustomTrackPresentationPreset const& state);

    async::Signal<>& signalChanged() noexcept { return _changed; }

    void setTextCatalog(i18n::MessageCatalog textCatalog);

  private:
    rt::CustomTrackPresentationPreset const* findCustomPresetById(rt::CustomPresetId id) const;

    rt::WorkspaceService& _workspace;
    async::Subscription _customPresetsSub;
    async::Signal<> _changed;
    i18n::MessageCatalog _textCatalog;
  };
} // namespace ao::uimodel
