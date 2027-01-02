// SPDX-License-Identifier: MIT

#pragma once

#include <ao/Error.h>

#include <filesystem>

namespace ao::winui
{
  struct DesktopSettings;

  /** Prepare a desktop-settings candidate without mutating the live settings snapshot. */
  Result<DesktopSettings> prepareSelectedRootCommit(DesktopSettings const& settings, std::filesystem::path const& root);
} // namespace ao::winui
