// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "app/MainWindow.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>

#include <glibmm/refptr.h>

#include <filesystem>
#include <memory>
#include <utility>

namespace Gtk
{
  class Application;
}

namespace ao::rt
{
  class TextOrderingPolicy;
}

namespace ao::gtk
{
  class AppConfigStore;
  class ShellLayoutComponentStateStore;
  class ShellLayoutStore;

  struct LibraryWindowPaths final
  {
    std::filesystem::path musicRoot;
    std::filesystem::path databasePath;
  };

  // The borrowed owner policy must outlive the window. Transfer an independent, equivalent worker policy.
  using CompletionAliasPolicies =
    std::pair<rt::CompletionAliasPolicy const*, std::unique_ptr<rt::CompletionAliasPolicy>>;

  // The returned shared handle owns the C++ window and keeps its runtime alive
  // through wrapper destruction; a native GObject reference is not that owner.
  Result<Glib::RefPtr<MainWindow>> prepareLibraryWindow(
    LibraryWindowPaths paths,
    std::shared_ptr<AppConfigStore> appConfigStorePtr,
    std::shared_ptr<ShellLayoutStore> shellLayoutStorePtr,
    std::shared_ptr<ShellLayoutComponentStateStore> componentStateStorePtr,
    i18n::MessageCatalog const& textCatalog,
    rt::TextOrderingPolicy const* textOrderingPolicy = nullptr,
    CompletionAliasPolicies aliasPolicies = {});

  Result<> activateLibraryWindow(Gtk::Application& app,
                                 Glib::RefPtr<MainWindow> const& windowPtr,
                                 MainWindow::PlaybackRestoreMode restoreMode);
} // namespace ao::gtk
