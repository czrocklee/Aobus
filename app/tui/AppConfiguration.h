// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace ao::rt
{
  class ConfigStore;
  class NotificationService;
  class PlaybackService;
  class TextOrderingPolicy;
}

namespace ao::uimodel
{
  class KeymapModel;
  class ListPresentations;
  class OutputDeviceIntent;
  class TrackColumnLayouts;
}

namespace ao::tui
{
  class KeymapPlan;
  class LayoutStateStore;
  struct AppOptions;
  struct PanelWidths;
  struct Preferences;
  enum class CoverArtDeliveryMode : std::uint8_t;

  namespace detail
  {
    struct WorkspaceLocale final
    {
      i18n::MessageCatalog catalog;
      std::shared_ptr<rt::TextOrderingPolicy const> orderingPtr;
    };

    Result<WorkspaceLocale> createWorkspaceLocale(std::string_view language);
    Result<std::optional<WorkspaceLocale>> savePreferencesWithLocale(rt::ConfigStore& store,
                                                                     Preferences const& candidate,
                                                                     Preferences const& current);

    void checkpointLayout(LayoutStateStore& store,
                          uimodel::TrackColumnLayouts const& columns,
                          uimodel::ListPresentations const& presentations,
                          bool navigationEnabled,
                          PanelWidths widths,
                          rt::NotificationService& notifications,
                          i18n::MessageCatalog const& textCatalog,
                          bool& reportedFailure,
                          bool& dirty);
    Result<KeymapPlan> saveKeymapPlan(rt::ConfigStore& store, uimodel::KeymapModel const& candidate);

    CoverArtDeliveryMode coverDeliveryModeFor(AppOptions const& options, Preferences const& preferences);
    std::string coverModeDescription(CoverArtDeliveryMode mode, bool overridden);

    /// Frontends share a schema but need separate files. ConfigStore rewrites
    /// its first-read snapshot, so concurrent frontends could drop each other's groups.
    std::optional<std::filesystem::path> resolveAppConfigPath();

    /// When the platform names no location or the directory cannot be made,
    /// return a non-persistent store so the session can continue.
    std::unique_ptr<rt::ConfigStore> openAppConfigStore(std::optional<std::filesystem::path> const& optAppConfigPath);

    /// The runtime does not discover platform application directories. An empty
    /// path disables caching; cover reads re-extract from the media files instead.
    std::filesystem::path resolveCacheDirectory();

    /// The callback borrows @p store to record the exact route the user picked.
    uimodel::OutputDeviceIntent makeOutputDeviceIntent(rt::ConfigStore& store);

    /// Restore only after platform providers have published their catalog.
    void restoreOutputDeviceSelection(rt::ConfigStore& store, rt::PlaybackService& playback);
  } // namespace detail
} // namespace ao::tui
