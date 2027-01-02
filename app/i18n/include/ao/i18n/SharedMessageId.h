// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

namespace ao::i18n
{
  enum class SharedMessageId : std::uint16_t
  {
#define AO_I18N_MESSAGE(id, key) id, // NOLINT(cppcoreguidelines-macro-usage)
#include <ao/i18n/SharedMessageInventory.def>
#undef AO_I18N_MESSAGE
    Count,
  };
} // namespace ao::i18n
