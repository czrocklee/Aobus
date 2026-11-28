// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/WritableTagList.h>

#include <ao/Error.h>
#include <ao/query/Expression.h>
#include <ao/query/Parser.h>
#include <ao/query/Serializer.h>
#include <ao/utility/UnicodeText.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace ao::rt
{
  namespace
  {
    Result<bool> hasExpressionTagReference(query::Expression const& expression, std::string_view const normalizedTag)
    {
      if (auto const* variable = std::get_if<query::VariableExpression>(&expression);
          variable != nullptr && variable->type == query::VariableType::Tag)
      {
        return utility::normalizeUtf8Nfc(variable->name)
          .transform([normalizedTag](std::string const& name) { return name == normalizedTag; });
      }

      if (auto const* binary = std::get_if<std::unique_ptr<query::BinaryExpression>>(&expression);
          binary != nullptr && *binary != nullptr)
      {
        auto matchRes = hasExpressionTagReference((*binary)->operand, normalizedTag);

        if (!matchRes || *matchRes || !(*binary)->optOperation)
        {
          return matchRes;
        }

        return hasExpressionTagReference((*binary)->optOperation->operand, normalizedTag);
      }

      if (auto const* unary = std::get_if<std::unique_ptr<query::UnaryExpression>>(&expression);
          unary != nullptr && *unary != nullptr)
      {
        return hasExpressionTagReference((*unary)->operand, normalizedTag);
      }

      return false;
    }
  } // namespace

  std::string serializeTagExpression(std::string_view const tag)
  {
    return query::serialize(query::VariableExpression{.type = query::VariableType::Tag, .name = std::string{tag}});
  }

  std::optional<std::string> writableTagForListExpression(std::string_view const expression)
  {
    auto parsedRes = query::parse(expression);

    if (!parsedRes)
    {
      return std::nullopt;
    }

    auto const* const variable = std::get_if<query::VariableExpression>(&*parsedRes);

    if (variable == nullptr || variable->type != query::VariableType::Tag)
    {
      return std::nullopt;
    }

    return variable->name;
  }

  bool hasListExpressionTagReference(std::string_view const expression, std::string_view const tag)
  {
    auto normalizedTagRes = utility::normalizeUtf8Nfc(tag);
    return normalizedTagRes && checkNormalizedListTagReference(expression, *normalizedTagRes).value_or(false);
  }

  Result<bool> checkNormalizedListTagReference(std::string_view const expression, std::string_view const normalizedTag)
  {
    auto parsedRes = query::parse(expression);

    if (!parsedRes)
    {
      return false;
    }

    return hasExpressionTagReference(*parsedRes, normalizedTag);
  }
} // namespace ao::rt
