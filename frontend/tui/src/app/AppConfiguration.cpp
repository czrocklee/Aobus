// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/app/AppConfiguration.h"

#include "tui/app/App.h"
#include "tui/image/CoverArt.h"
#include "tui/input/Keymap.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/LayoutStateStore.h"
#include "tui/shell/PanelWidths.h"
#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppState.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/input/KeymapStore.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>
#include <ao/uimodel/playback/output/OutputSelection.h>
#include <ao/utility/PlatformDirectories.h>

#include <algorithm>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace ao::tui::detail
{
  namespace
  {
    std::string environmentValue(char const* name)
    {
      auto const* const value = std::getenv(name);
      return value != nullptr ? value : "";
    }
  } // namespace

  Result<WorkspaceLocale> createWorkspaceLocale(std::string_view language)
  {
    auto catalogRes =
      language.empty() ? i18n::MessageCatalog::createForSystemLocale() : i18n::MessageCatalog::create(language);

    if (!catalogRes)
    {
      return std::unexpected{catalogRes.error()};
    }

    auto orderingRes = i18n::createIcuTextOrderingPolicy(catalogRes->requestedLocale());

    if (!orderingRes)
    {
      return std::unexpected{orderingRes.error()};
    }

    return WorkspaceLocale{.catalog = std::move(*catalogRes), .orderingPtr = std::move(*orderingRes)};
  }

  Result<std::optional<WorkspaceLocale>> savePreferencesWithLocale(rt::ConfigStore& store,
                                                                   Preferences const& candidate,
                                                                   Preferences const& current)
  {
    auto optLocale = std::optional<WorkspaceLocale>{};

    if (candidate.language != current.language)
    {
      auto localeRes = createWorkspaceLocale(candidate.language);

      if (!localeRes)
      {
        return std::unexpected{localeRes.error()};
      }

      optLocale = std::move(*localeRes);
    }

    if (auto const res = savePreferences(store, candidate); !res)
    {
      return std::unexpected{res.error()};
    }

    return optLocale;
  }

  void checkpointLayout(LayoutStateStore& store,
                        uimodel::TrackColumnLayouts const& columns,
                        uimodel::ListPresentations const& presentations,
                        bool navigationEnabled,
                        PanelWidths const widths,
                        rt::NotificationService& notifications,
                        i18n::MessageCatalog const& textCatalog,
                        bool& reportedFailure,
                        bool& dirty)
  {
    if (!dirty)
    {
      return;
    }

    if (auto const res = store.save(columns.snapshot(), presentations.snapshot(), navigationEnabled, widths); !res)
    {
      APP_LOG_WARN("TUI: failed to persist layout state: {}", res.error().message);

      if (!std::exchange(reportedFailure, true))
      {
        notifications.post({
          .severity = rt::NotificationSeverity::Warning,
          .message = i18n::requiredFormat(
            textCatalog, i18n::SharedMessageId::LayoutSaveFailed, {{"detail", res.error().message}}),
          .lifetime = rt::NotificationLifetime::history(),
        });
      }

      return;
    }

    reportedFailure = false;
    dirty = false;
  }

  Result<KeymapPlan> saveKeymapPlan(rt::ConfigStore& store, uimodel::KeymapModel const& candidate)
  {
    if (!store.hasLocation())
    {
      return makeError(Error::Code::NotFound, "No persistent TUI configuration location");
    }

    auto plan = KeymapPlan{candidate};

    if (auto const res = uimodel::saveKeymap(store, candidate); !res)
    {
      return std::unexpected{res.error()};
    }

    return plan;
  }

  CoverArtDeliveryMode coverDeliveryModeFor(AppOptions const& options, Preferences const& preferences)
  {
    auto const& name = options.coverArtMode.empty() ? preferences.coverArtMode : options.coverArtMode;
    auto const modes = std::span{kCoverArtModes};
    auto const mode = std::ranges::find(modes, name, &CoverArtModeDescriptor::name);
    AO_EXPECTS(mode != modes.end(), "Cover art mode must be validated before delivery selection");

    if (mode->optDeliveryMode)
    {
      return *mode->optDeliveryMode;
    }

    return automaticCoverArtMode({
      .term = environmentValue("TERM"),
      .termProgram = environmentValue("TERM_PROGRAM"),
      .inVimTerminal = !environmentValue("VIM_TERMINAL").empty(),
      .inTmux = !environmentValue("TMUX").empty(),
      .inScreen = !environmentValue("STY").empty(),
      .inZellij = !environmentValue("ZELLIJ").empty(),
      .hasKittyWindowId = !environmentValue("KITTY_WINDOW_ID").empty(),
      .hasWezTermExecutable = !environmentValue("WEZTERM_EXECUTABLE").empty(),
    });
  }

  std::string coverModeDescription(CoverArtDeliveryMode mode, bool overridden)
  {
    auto const modes = std::span{kCoverArtModes};
    auto const descriptor = std::ranges::find(modes, std::optional{mode}, &CoverArtModeDescriptor::optDeliveryMode);
    AO_EXPECTS(descriptor != modes.end(), "Effective cover renderer must have a mode descriptor");
    return std::string{descriptor->name} + (overridden ? " (--cover-art-mode)" : "");
  }

  Result<std::filesystem::path> resolveAppConfigPath()
  {
    return utility::applicationConfigDirectory().transform([](auto const& directory)
                                                           { return directory / "tui.yaml"; });
  }

  std::unique_ptr<rt::ConfigStore> openAppConfigStore(Result<std::filesystem::path> const& configPathRes)
  {
    if (!configPathRes)
    {
      APP_LOG_INFO("TUI: keeping no application preferences: {}", configPathRes.error().message);
      return std::make_unique<rt::ConfigStore>(rt::ConfigStore::NoLocation{});
    }

    auto ec = std::error_code{};
    std::filesystem::create_directories(configPathRes->parent_path(), ec);

    if (ec)
    {
      APP_LOG_WARN("TUI: keeping no application preferences: {}", ec.message());
      return std::make_unique<rt::ConfigStore>(rt::ConfigStore::NoLocation{});
    }

    return std::make_unique<rt::ConfigStore>(*configPathRes);
  }

  std::filesystem::path resolveCacheDirectory()
  {
    auto dirRes = utility::applicationCacheDirectory();

    if (!dirRes)
    {
      APP_LOG_INFO("TUI: caching no cover art: {}", dirRes.error().message);
      return {};
    }

    return *std::move(dirRes);
  }

  uimodel::OutputDeviceIntent makeOutputDeviceIntent(rt::ConfigStore& store)
  {
    return uimodel::OutputDeviceIntent::recordedBy(
      [configStore = &store](audio::OutputDeviceSelection const& selection)
      {
        auto prefs = rt::AppPrefsState{};
        rt::loadAppPrefs(*configStore, prefs);
        prefs.preferredOutputSelection = selection;

        if (auto const res = rt::saveAppPrefs(*configStore, prefs); !res)
        {
          APP_LOG_WARN("TUI: failed to record the requested output route: {}", res.error().message);
        }
      });
  }

  void restoreOutputDeviceSelection(rt::ConfigStore& store, rt::PlaybackService& playback)
  {
    auto prefs = rt::AppPrefsState{};
    rt::loadAppPrefs(store, prefs);

    // Unlike GTK, the TUI keeps no last-active output in its session.
    // Restore only the route explicitly requested in global preferences.
    auto const optSelection = uimodel::resolveOutputDeviceSelectionToRestore(
      prefs.preferredOutputSelection, {}, playback.snapshot().transport.output);

    if (optSelection)
    {
      playback.commands().setOutputDevice(*optSelection);
    }
  }
} // namespace ao::tui::detail
