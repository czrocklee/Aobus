// SPDX-License-Identifier: MIT

#pragma once

#include <ao/query/Expression.h>

namespace ao::query::detail
{
  bool isPredicateExpression(Expression const& expr);
} // namespace ao::query::detail
