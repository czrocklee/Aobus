// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/LibraryWindowLifecycle.h"

#include "linux-gtk/app/AppConfigStore.h"
#include "linux-gtk/app/GtkMainContextExecutor.h"
#include "linux-gtk/app/MainWindow.h"
#include "linux-gtk/app/ShellLayoutComponentStateStore.h"
#include "linux-gtk/app/ShellLayoutStore.h"
#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/audio/BackendProvider.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/Log.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/utility/PlatformDirectories.h>

#include <gtkmm/application.h>

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <utility>

namespace ao::gtk
{
  Result<Glib::RefPtr<MainWindow>> prepareLibraryWindow(
    LibraryWindowPaths paths,
    std::shared_ptr<AppConfigStore> appConfigStorePtr,
    std::shared_ptr<ShellLayoutStore> shellLayoutStorePtr,
    std::shared_ptr<ShellLayoutComponentStateStore> componentStateStorePtr,
    i18n::MessageCatalog const& textCatalog,
    rt::TextOrderingPolicy const* textOrderingPolicy)
  {
    return prepareLibraryWindow(std::move(paths),
                                std::move(appConfigStorePtr),
                                std::move(shellLayoutStorePtr),
                                std::move(componentStateStorePtr),
                                textCatalog,
                                textOrderingPolicy,
                                std::nullopt);
  }

  Result<Glib::RefPtr<MainWindow>> prepareLibraryWindow(
    LibraryWindowPaths paths,
    std::shared_ptr<AppConfigStore> appConfigStorePtr,
    std::shared_ptr<ShellLayoutStore> shellLayoutStorePtr,
    std::shared_ptr<ShellLayoutComponentStateStore> componentStateStorePtr,
    i18n::MessageCatalog const& textCatalog,
    rt::TextOrderingPolicy const* textOrderingPolicy,
    std::optional<CompletionAliasPolicies> optAliasPolicies)
  {
    AO_EXPECTS(!optAliasPolicies || optAliasPolicies->workerPtr != nullptr);

    auto executorPtr = std::make_unique<GtkMainContextExecutor>();

    auto const workspaceConfigPath = paths.databasePath / "workspace.yaml";
    auto workspaceConfigStorePtr = std::make_unique<rt::ConfigStore>(workspaceConfigPath);

    // Nothing names a home or profile location. What lives there is derived, so
    // the session opens without a cache rather than refusing to start: cover
    // reads then re-extract from the media files, which costs latency only.
    auto const cacheDirRes = utility::applicationCacheDirectory();

    if (!cacheDirRes)
    {
      APP_LOG_WARN("Aobus caches no cover art this session: {}", cacheDirRes.error().message);
    }

    auto runtimeRes = rt::AppRuntimeOwner::open(rt::AppRuntimeDependencies{
      .executorPtr = std::move(executorPtr),
      .musicRoot = std::move(paths.musicRoot),
      .databasePath = std::move(paths.databasePath),
      .cacheDirectory = cacheDirRes ? *cacheDirRes : std::filesystem::path{},
      .workspaceConfigStorePtr = std::move(workspaceConfigStorePtr),
      .playbackSessionConfigStore = &appConfigStorePtr->playbackSessionStore(),
      .textOrderingPolicy = textOrderingPolicy,
      .completionAliasPolicy = optAliasPolicies ? &optAliasPolicies->owner.get() : nullptr,
    });

    if (!runtimeRes)
    {
      return makeError(runtimeRes.error().code, "Failed to open library: " + runtimeRes.error().message);
    }

    struct WindowOwner final
    {
      // Reverse destruction retires the window, runtime, then the borrowed store.
      std::shared_ptr<AppConfigStore> configStorePtr;
      rt::AppRuntimeOwner runtimeOwner;
      std::unique_ptr<MainWindow> windowPtr;
    };

    auto const ownerPtr = std::make_shared<WindowOwner>(std::move(appConfigStorePtr), std::move(*runtimeRes), nullptr);
    auto& runtimeOwner = ownerPtr->runtimeOwner;
    auto& runtime = runtimeOwner.runtime();
    runtime.completion().enableQuickPreparation(optAliasPolicies ? std::move(optAliasPolicies->workerPtr)
                                                                 : std::unique_ptr<rt::CompletionAliasPolicy>{});

    for (auto& providerPtr : audio::createPlatformBackendProviders())
    {
      runtime.addAudioProvider(std::move(providerPtr));
    }

    ownerPtr->windowPtr = std::make_unique<MainWindow>(
      runtimeOwner, ownerPtr->configStorePtr, shellLayoutStorePtr, textCatalog, componentStateStorePtr);
    // RefPtr aliases shared_ptr. Own the unmanaged C++ wrapper, not merely a
    // GObject reference: C finalization alone does not destroy its observers.
    auto windowPtr = Glib::RefPtr<MainWindow>{ownerPtr, ownerPtr->windowPtr.get()};

    if (auto const preparedRes = windowPtr->prepareSession(); !preparedRes)
    {
      return std::unexpected{preparedRes.error()};
    }

    return windowPtr;
  }

  Result<> activateLibraryWindow(Gtk::Application& app,
                                 Glib::RefPtr<MainWindow> const& windowPtr,
                                 MainWindow::PlaybackRestoreMode const restoreMode)
  {
    app.add_window(*windowPtr);

    if (auto const activatedRes = windowPtr->activateSession(restoreMode); !activatedRes)
    {
      app.remove_window(*windowPtr);
      return std::unexpected{activatedRes.error()};
    }

    windowPtr->present();
    return {};
  }
} // namespace ao::gtk
