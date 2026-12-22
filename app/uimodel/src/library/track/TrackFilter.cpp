// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/track/TrackFilter.h>

#include "uimodel/library/track/TrackFilterPolicy.h"
#include <ao/Contract.h>
#include <ao/query/Expression.h>
#include <ao/query/Serializer.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/WritableTagList.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/utility/String.h>

#include <array>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace ao::uimodel
{
  namespace
  {
    std::array<std::string, rt::kQuickFilterFields.size()> const& quickSearchVariables()
    {
      static auto const kVariables = []
      {
        auto variables = std::array<std::string, rt::kQuickFilterFields.size()>{};

        for (std::size_t index = 0; index < rt::kQuickFilterFields.size(); ++index)
        {
          variables[index] = rt::trackFieldFilterExpressionVariable(rt::kQuickFilterFields[index]);
          AO_INVARIANT(!variables[index].empty());
        }

        return variables;
      }();

      return kVariables;
    }

    std::string buildQuickTermExpression(std::string_view term)
    {
      auto const quoted = query::serialize(query::ConstantExpression{std::string{term}});
      auto const& variables = quickSearchVariables();
      auto expression = std::string{"("};

      for (std::size_t index = 0; index < variables.size(); ++index)
      {
        if (index > 0)
        {
          expression += " or ";
        }

        expression += std::format("{} ~ {}", variables[index], quoted);
      }

      expression += std::format(" or {})", rt::serializeTagExpression(term));

      return expression;
    }
  } // namespace

  std::string trackFieldTextEqualityFilter(rt::TrackField const field, std::string_view const value)
  {
    auto const variable = rt::trackFieldFilterExpressionVariable(field);

    if (value.empty() || variable.empty())
    {
      return {};
    }

    return std::format("{} = {}", variable, query::serialize(query::ConstantExpression{std::string{value}}));
  }

  ResolvedTrackFilter resolveTrackFilter(std::string_view rawFilter, TrackFilterSyntax const syntax)
  {
    auto const mode = classifyTrackFilter(rawFilter, syntax);

    if (mode == TrackFilterMode::None)
    {
      return {};
    }

    auto const trimmed = utility::trim(rawFilter);

    if (mode == TrackFilterMode::Expression)
    {
      return {.mode = mode, .expression = std::string{trimmed}};
    }

    auto expression = std::string{};

    for (auto const& term : detail::splitQuickFilterTerms(trimmed))
    {
      if (!expression.empty())
      {
        expression += " and ";
      }

      expression += buildQuickTermExpression(term);
    }

    return {.mode = mode, .expression = std::move(expression)};
  }
} // namespace ao::uimodel
