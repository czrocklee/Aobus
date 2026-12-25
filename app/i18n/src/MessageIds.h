// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/i18n/AppKitMessageId.h>
#include <ao/i18n/GtkMessageId.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/i18n/WinUiMessageId.h>

#include <array>
#include <cstddef>
#include <string_view>
#include <utility>

namespace ao::i18n::detail
{
  struct MessageDefinition final
  {
    MessageRef id;
    std::string_view key;
  };

  constexpr auto kMessageDefinitions = std::to_array<MessageDefinition>({
#define AO_I18N_MESSAGE(id, key) {SharedMessageId::id, key}, // NOLINT(cppcoreguidelines-macro-usage)
#include <ao/i18n/SharedMessageInventory.def>
#undef AO_I18N_MESSAGE
#define AO_I18N_MESSAGE(id, key) {GtkMessageId::id, key}, // NOLINT(cppcoreguidelines-macro-usage)
#include <ao/i18n/GtkMessageInventory.def>
#undef AO_I18N_MESSAGE
#define AO_I18N_MESSAGE(id, key) {TuiMessageId::id, key}, // NOLINT(cppcoreguidelines-macro-usage)
#include <ao/i18n/TuiMessageInventory.def>
#undef AO_I18N_MESSAGE
#define AO_I18N_MESSAGE(id, key) {AppKitMessageId::id, key}, // NOLINT(cppcoreguidelines-macro-usage)
#include <ao/i18n/AppKitMessageInventory.def>
#undef AO_I18N_MESSAGE
#define AO_I18N_MESSAGE(id, key) {WinUiMessageId::id, key}, // NOLINT(cppcoreguidelines-macro-usage)
#include <ao/i18n/WinUiMessageInventory.def>
#undef AO_I18N_MESSAGE
  });

  constexpr std::size_t kMessageDefinitionCount = kMessageDefinitions.size();
  inline constexpr auto kDomainOffsets = []
  {
    auto offsets = std::to_array<std::size_t>({
      0,
      std::to_underlying(SharedMessageId::Count),
      std::to_underlying(GtkMessageId::Count),
      std::to_underlying(TuiMessageId::Count),
      std::to_underlying(AppKitMessageId::Count),
      std::to_underlying(WinUiMessageId::Count),
    });

    for (std::size_t index = 1; index < offsets.size(); ++index)
    {
      offsets[index] += offsets[index - 1];
    }

    return offsets;
  }();
  static_assert(kDomainOffsets.back() == kMessageDefinitionCount);

  constexpr std::size_t messageIndex(MessageRef const id) noexcept
  {
    std::size_t const domain = std::to_underlying(id.domain());
    std::size_t const index = kDomainOffsets[domain] + id.localIndex();
    return index < kDomainOffsets[domain + 1] ? index : kMessageDefinitionCount;
  }

  static_assert(
    []
    {
      for (std::size_t index = 0; index < kMessageDefinitionCount; ++index)
      {
        if (messageIndex(kMessageDefinitions[index].id) != index)
        {
          return false;
        }
      }

      return true;
    }());
} // namespace ao::i18n::detail
