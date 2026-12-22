// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"

#include <ao/i18n/MessageCatalog.h>

#include <stdexcept>
#include <string_view>
#include <utility>

namespace ao::test
{
  i18n::MessageCatalog messageCatalog(std::string_view const locale)
  {
    auto catalogRes = i18n::MessageCatalog::create(locale);

    if (!catalogRes)
    {
      throw std::runtime_error{catalogRes.error().message};
    }

    return std::move(*catalogRes);
  }

  i18n::MessageCatalog const& englishMessageCatalog()
  {
    static auto const kCatalog = messageCatalog("en");
    return kCatalog;
  }
} // namespace ao::test
