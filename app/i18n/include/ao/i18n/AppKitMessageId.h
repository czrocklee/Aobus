// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstdint>

namespace ao::i18n
{
  // Keep the opaque declaration in MessageRef.h stable across the 255-entry boundary.
  enum class AppKitMessageId : std::uint16_t // NOLINT(performance-enum-size)
  {
#define AO_I18N_MESSAGE(id, key) id, // NOLINT(cppcoreguidelines-macro-usage)
#include <ao/i18n/AppKitMessageInventory.def>
#undef AO_I18N_MESSAGE
    Count,
  };
} // namespace ao::i18n
