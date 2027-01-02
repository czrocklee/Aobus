// SPDX-License-Identifier: MIT

#pragma once

#include <ao/uimodel/preference/ThemePreset.h>

#include <string_view>

namespace ao::gtk
{
  std::string_view themeCssClass(uimodel::ThemePreset preset);
} // namespace ao::gtk
