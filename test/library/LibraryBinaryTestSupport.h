// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#pragma once

#include <ao/utility/ByteView.h>

#include <cstddef>
#include <string_view>
#include <type_traits>
#include <vector>

namespace ao::library::test
{
  template<typename T>
  std::vector<std::byte> serializeHeader(T const& header)
  {
    static_assert(std::is_trivially_copyable_v<T>, "Header must be trivially copyable");

    auto data = std::vector<std::byte>{};
    data.insert_range(data.end(), utility::bytes::view(header));
    return data;
  }

  void appendString(std::vector<std::byte>& payload, std::string_view str);
} // namespace ao::library::test
