// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <span>

namespace ao::i18n::detail
{
  std::span<std::byte const> embeddedCatalogData() noexcept;
} // namespace ao::i18n::detail
