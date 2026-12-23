// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/preference/TerminalTitleFormat.h"

#include <ao/Error.h>
#include <ao/query/FormatPlan.h>

#include <expected>
#include <optional>
#include <string_view>
#include <utility>

namespace ao::tui
{
  Result<std::optional<query::FormatPlan>> compileTerminalTitleFormat(std::string_view const expression)
  {
    if (expression.empty())
    {
      return std::nullopt;
    }

    auto planRes = query::compileFormatText(expression);

    if (!planRes)
    {
      return std::unexpected{std::move(planRes.error())};
    }

    return std::move(*planRes);
  }
} // namespace ao::tui
