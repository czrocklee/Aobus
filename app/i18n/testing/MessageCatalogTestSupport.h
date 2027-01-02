// SPDX-License-Identifier: MIT

#pragma once

#include <ao/i18n/MessageCatalog.h>

#include <string_view>

namespace ao::test
{
  i18n::MessageCatalog messageCatalog(std::string_view locale);
  i18n::MessageCatalog const& englishMessageCatalog();
} // namespace ao::test
