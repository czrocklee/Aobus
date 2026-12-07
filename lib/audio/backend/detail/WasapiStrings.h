// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <string>
#include <string_view>

namespace ao::audio::backend::detail
{
  std::wstring utf8ToWide(std::string_view text);

  std::string wideToUtf8(std::wstring_view text);
} // namespace ao::audio::backend::detail
