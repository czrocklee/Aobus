// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/ThemePreset.h"

#include <ao/uimodel/preference/ThemePreset.h>

#include <catch2/catch_test_macros.hpp>

namespace ao::gtk::test
{
  TEST_CASE("ThemePreset - maps GTK CSS classes for each preset")
  {
    CHECK(themeCssClass(uimodel::ThemePreset::Classic) == "ao-theme-classic");
    CHECK(themeCssClass(uimodel::ThemePreset::Modern) == "ao-theme-modern");
  }
} // namespace ao::gtk::test
