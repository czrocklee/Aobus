// SPDX-License-Identifier: MIT

#pragma once

#include <ao/query/Expression.h>

#include <string>

namespace ao::query
{
  std::string serialize(Expression const& expr);
}
