// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <string_view>

namespace ao::rt
{
  class ConfigStore;
}

namespace ao::uimodel
{
  inline constexpr auto kKeymapConfigGroup = std::string_view{"shortcuts"};

  /**
   * Merges persisted overrides from the "shortcuts" group onto @p defaults. A missing group yields the plain
   * defaults. Unparseable chord strings are skipped and not reported.
   */
  KeymapModel loadKeymap(rt::ConfigStore& store, KeymapBindings defaults);

  /** Failure is returned to the caller; presentation owners report it once, so this helper does not log it. */
  Result<> saveKeymap(rt::ConfigStore& store, KeymapModel const& keymap);
} // namespace ao::uimodel
