// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

// Canonical serialized spelling and predicate shape for each AST operator.
// Accepted spellings and precedence are defined by the parser grammar.

#include <ao/Contract.h>
#include <ao/query/Expression.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace ao::query::detail
{
  enum class OperatorClass : std::uint8_t
  {
    Logical,    // and/or: a predicate iff both operands are predicates
    Boolean,    // =,!=,~,<,<=,>,>=,in: always yields a boolean predicate
    Arithmetic, // +: never a predicate
    Unary,      // not/exists: arity-1, predicate decided structurally by the caller
  };

  struct OperatorDescriptor
  {
    Operator op;
    std::string_view spelling; // canonical source token, no surrounding spaces
    OperatorClass cls;
  };

  inline constexpr auto kOperatorTable = std::to_array<OperatorDescriptor>({
    {.op = Operator::And, .spelling = "and", .cls = OperatorClass::Logical},
    {.op = Operator::Or, .spelling = "or", .cls = OperatorClass::Logical},
    {.op = Operator::Not, .spelling = "not", .cls = OperatorClass::Unary},
    {.op = Operator::Equal, .spelling = "=", .cls = OperatorClass::Boolean},
    {.op = Operator::NotEqual, .spelling = "!=", .cls = OperatorClass::Boolean},
    {.op = Operator::Like, .spelling = "~", .cls = OperatorClass::Boolean},
    {.op = Operator::Less, .spelling = "<", .cls = OperatorClass::Boolean},
    {.op = Operator::LessEqual, .spelling = "<=", .cls = OperatorClass::Boolean},
    {.op = Operator::Greater, .spelling = ">", .cls = OperatorClass::Boolean},
    {.op = Operator::GreaterEqual, .spelling = ">=", .cls = OperatorClass::Boolean},
    {.op = Operator::In, .spelling = "in", .cls = OperatorClass::Boolean},
    {.op = Operator::Add, .spelling = "+", .cls = OperatorClass::Arithmetic},
    {.op = Operator::Exists, .spelling = "?", .cls = OperatorClass::Unary},
  });

  static_assert(kOperatorTable.size() == static_cast<std::size_t>(Operator::Exists) + 1,
                "kOperatorTable must have exactly one entry per Operator enumerator");
  static_assert(
    []
    {
      for (std::size_t index = 0; index < kOperatorTable.size(); ++index)
      {
        if (kOperatorTable[index].op != static_cast<Operator>(index))
        {
          return false;
        }
      }

      return true;
    }(),
    "kOperatorTable must list Operator enumerators in declaration order");

  constexpr OperatorDescriptor const& operatorDescriptor(Operator op)
  {
    auto const index = static_cast<std::size_t>(op);
    AO_EXPECTS(index < kOperatorTable.size());
    return kOperatorTable[index];
  }
} // namespace ao::query::detail
