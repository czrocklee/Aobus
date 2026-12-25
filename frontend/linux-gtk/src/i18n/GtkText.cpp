// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "linux-gtk/i18n/GtkText.h"

#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>

#include <string>
#include <string_view>

namespace ao::gtk
{
  using i18n::requiredFormat;
  using i18n::SharedMessageId;

  std::string gtkText(i18n::MessageCatalog const& catalog, i18n::MessageRef const id)
  {
    return std::string{i18n::requiredText(catalog, id)};
  }

  std::string fileSelectionError(i18n::MessageCatalog const& catalog,
                                 std::string_view const operation,
                                 std::string_view const message)
  {
    return requiredFormat(catalog,
                          SharedMessageId::LibraryFileSelectionError,
                          {i18n::MessageArgument{"operation", operation}, i18n::MessageArgument{"message", message}});
  }
} // namespace ao::gtk
