// SPDX-License-Identifier: MIT

#pragma once

#include <string_view>

namespace ao::library::detail
{
  bool isCanonicalLibraryUri(std::string_view text) noexcept;
} // namespace ao::library::detail
