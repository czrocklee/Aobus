// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/MenuController.h"

#include "linux-gtk/app/WindowActionRegistry.h"
#include "linux-gtk/i18n/GtkText.h"
#include <ao/i18n/GtkMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>

#include <giomm/menu.h>

namespace ao::gtk
{
  MenuController::MenuController(i18n::MessageCatalog const& textCatalog)
  {
    auto const text = [&textCatalog](i18n::MessageRef const id) { return gtkText(textCatalog, id); };
    _menuModelPtr = Gio::Menu::create();

    auto const fileMenuPtr = Gio::Menu::create();
    fileMenuPtr->append(text(i18n::SharedMessageId::ShellOpenLibrary),
                        WindowActionRegistry::detailedWindowAction(WindowActionRegistry::kOpenLibrary));
    fileMenuPtr->append(text(i18n::SharedMessageId::ShellScanLibrary),
                        WindowActionRegistry::detailedWindowAction(WindowActionRegistry::kScanLibrary));

    auto const dataMenuPtr = Gio::Menu::create();
    dataMenuPtr->append(text(i18n::SharedMessageId::ShellImportLibraryData),
                        WindowActionRegistry::detailedWindowAction(WindowActionRegistry::kImportLibrary));
    dataMenuPtr->append(text(i18n::SharedMessageId::ShellExportLibraryData),
                        WindowActionRegistry::detailedWindowAction(WindowActionRegistry::kExportLibrary));
    fileMenuPtr->append_section(dataMenuPtr);

    fileMenuPtr->append(text(i18n::GtkMessageId::ShellQuit), "app.quit");
    _menuModelPtr->append_submenu(text(i18n::SharedMessageId::ShellMenuFile), fileMenuPtr);

    auto const editMenuPtr = Gio::Menu::create();
    editMenuPtr->append(text(i18n::SharedMessageId::ShellPreferences), "app.preferences");
    _menuModelPtr->append_submenu(text(i18n::SharedMessageId::ShellMenuEdit), editMenuPtr);

    auto const viewMenuPtr = Gio::Menu::create();
    viewMenuPtr->append(text(i18n::GtkMessageId::ShellEditLayout),
                        WindowActionRegistry::detailedWindowAction(WindowActionRegistry::kEditLayout));
    viewMenuPtr->append(
      text(i18n::GtkMessageId::ShellSavePanelSizesAsLayoutDefaults),
      WindowActionRegistry::detailedWindowAction(WindowActionRegistry::kSavePanelSizesAsLayoutDefaults));
    viewMenuPtr->append(text(i18n::GtkMessageId::ShellResetRuntimeLayoutState),
                        WindowActionRegistry::detailedWindowAction(WindowActionRegistry::kResetRuntimeLayoutState));
    _menuModelPtr->append_submenu(text(i18n::SharedMessageId::ShellMenuView), viewMenuPtr);

    auto const helpMenuPtr = Gio::Menu::create();
    helpMenuPtr->append(text(i18n::GtkMessageId::ShellAbout), "app.about");
    _menuModelPtr->append_submenu(text(i18n::SharedMessageId::ShellMenuHelp), helpMenuPtr);
  }
} // namespace ao::gtk
