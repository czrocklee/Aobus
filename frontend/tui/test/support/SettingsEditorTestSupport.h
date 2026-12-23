// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/preference/Preferences.h"
#include "tui/preference/SettingsEditor.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace ao::tui::test
{
  struct SettingsFixture final
  {
    i18n::MessageCatalog catalog;
    Preferences preferences;
    uimodel::KeymapModel keymap;
    bool fail = false;
    std::string playingTitle = "Playing track";
    std::int32_t previewCalls = 0;
    SettingsEditor editor;

    SettingsFixture();

    void page(SettingsPage target);
    void click(std::string_view label, std::int32_t columns = 80);
    std::string render(std::int32_t columns = 80, std::int32_t rows = 24) const;
  };
} // namespace ao::tui::test
