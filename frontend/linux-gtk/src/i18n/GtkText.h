// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/i18n/MessageRef.h>

#include <string>
#include <string_view>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::gtk
{
  /// Owning GTK boundary adapter for an argument-free message; invalid selections fail closed.
  std::string gtkText(i18n::MessageCatalog const& catalog, i18n::MessageRef id);

  std::string fileSelectionError(i18n::MessageCatalog const& catalog,
                                 std::string_view operation,
                                 std::string_view message);
} // namespace ao::gtk
