// SPDX-License-Identifier: MIT

#pragma once

#include <ao/utility/StrongType.h>

#include <format>

namespace std
{
  template<typename T, typename Tag>
  struct formatter<ao::utility::StrongType<T, Tag>> : formatter<T>
  {
    auto format(ao::utility::StrongType<T, Tag> const& id, format_context& ctx) const
    {
      return formatter<T>::format(id.raw(), ctx);
    }
  };
} // namespace std
