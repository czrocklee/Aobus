// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#ifdef _MSC_VER
// lexy's expression parser instantiates unreachable fallback branches when the
// grammar's operator set is exhaustive; the templates are instantiated at the
// end of the translation unit, after any warning(pop), so C4702 stays disabled
// for the whole file.
#pragma warning(disable : 4702)
// MSVC emits C4305 while probing std::variant's converting constructor with
// lexy's captureless callback lambdas (function pointer -> bool); that
// alternative is never selected, so the truncation warning is noise.
#pragma warning(push)
#pragma warning(disable : 4305)
#endif

#include <ao/query/Parser.h>

#include "query/detail/CompletionPredicate.h"
#include "query/detail/CompletionTokenizer.h"
#include "query/detail/Lexical.h"
#include "query/detail/Normalize.h"
#include "query/detail/Predicate.h"
#include <ao/Error.h>
#include <ao/query/Expression.h>

#include <lexy/action/match.hpp>
#include <lexy/action/parse.hpp>
#include <lexy/action/scan.hpp>
#include <lexy/callback/adapter.hpp>
#include <lexy/callback/composition.hpp>
#include <lexy/callback/container.hpp>
#include <lexy/callback/forward.hpp>
#include <lexy/callback/noop.hpp>
#include <lexy/callback/string.hpp>
#include <lexy/code_point.hpp>
#include <lexy/dsl/ascii.hpp>
#include <lexy/dsl/brackets.hpp>
#include <lexy/dsl/branch.hpp>
#include <lexy/dsl/choice.hpp>
#include <lexy/dsl/eof.hpp>
#include <lexy/dsl/error.hpp>
#include <lexy/dsl/expression.hpp>
#include <lexy/dsl/list.hpp>
#include <lexy/dsl/literal.hpp>
#include <lexy/dsl/operator.hpp>
#include <lexy/dsl/peek.hpp>
#include <lexy/dsl/production.hpp>
#include <lexy/dsl/punctuator.hpp>
#include <lexy/dsl/scan.hpp>
#include <lexy/dsl/separator.hpp>
#include <lexy/dsl/sequence.hpp>
#include <lexy/encoding.hpp>
#include <lexy/input/string_input.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
  constexpr std::size_t kMaximumExpressionBytes = 65536;

  enum class TokenAdmission : std::uint8_t
  {
    Allowed,
    OverBudget,
    MalformedList,
  };

  // Bound work before constructing recursively owned nodes. List elements are
  // flat scalar storage; quoted text and lists remain bounded by the byte cap.
  // This structural guard does not replace lexy syntax validation.
  TokenAdmission admitTokens(std::span<ao::query::detail::CompletionToken const> tokens)
  {
    constexpr std::size_t kMaximumStructuralTokens = 512;
    constexpr std::size_t kMaximumGroupDepth = 64;

    std::size_t structuralTokens = 0;
    std::size_t groupDepth = 0;
    bool inList = false;

    for (auto const& token : tokens)
    {
      using Kind = ao::query::detail::CompletionTokenKind;

      if (token.kind == Kind::Whitespace)
      {
        continue;
      }

      if (inList)
      {
        // Only flat scalar storage is exempt from structural counting. An
        // unclosed list must not hide later operators or recursive groups.
        switch (token.kind)
        {
          case Kind::CloseList: inList = false; continue;
          case Kind::StringLiteral:
          case Kind::Bareword:
          case Kind::BooleanLiteral:
          case Kind::IntegerLiteral:
          case Kind::UnitLiteral:
          case Kind::Comma: continue;
          default: return TokenAdmission::MalformedList;
        }
      }

      inList = token.kind == Kind::OpenList;

      if (++structuralTokens > kMaximumStructuralTokens)
      {
        return TokenAdmission::OverBudget;
      }

      if (token.kind == Kind::OpenGroup && ++groupDepth > kMaximumGroupDepth)
      {
        return TokenAdmission::OverBudget;
      }

      if (token.kind == Kind::CloseGroup && groupDepth != 0)
      {
        --groupDepth;
      }
    }

    return inList ? TokenAdmission::MalformedList : TokenAdmission::Allowed;
  }

  std::unexpected<ao::Error> complexityLimitError()
  {
    return ao::makeError(
      ao::Error::Code::FormatRejected,
      "Query expression exceeds complexity limits (65536 bytes, 512 structural tokens, 64 nested groups)");
  }

  // LEXY grammar: rule/value/op/operand/operation names follow framework conventions.
  namespace dsl = lexy::dsl;
  using namespace ao::query;
  using detail::Constant;
  using detail::Variable;

  // lexy discovers production members by these exact framework names.
  // NOLINTBEGIN(readability-identifier-naming)
  struct ConstantList final
  {
    static constexpr auto rule = dsl::square_bracketed.list(dsl::p<Constant>, dsl::sep(dsl::comma));
    static constexpr auto value = lexy::as_list<std::vector<ConstantExpression>> >>
                                  lexy::callback<ListExpression>(
                                    [](std::vector<ConstantExpression> values)
                                    { return ListExpression{.values = std::move(values)}; });
  };

  struct ConstantRange final
  {
    static constexpr auto rule =
      dsl::peek(dsl::p<Constant> + LEXY_LIT("..")) >> (dsl::p<Constant> + LEXY_LIT("..") + dsl::p<Constant>);
    static constexpr auto value = lexy::callback<RangeExpression>(
      [](ConstantExpression lower, ConstantExpression upper)
      { return RangeExpression{.lower = std::move(lower), .upper = std::move(upper)}; });
  };

  struct Expr : lexy::expression_production
  {
    struct ExpectedOperand
    {
      static constexpr auto name = "expected operand";
    };

    struct ExprAtom
    {
      static constexpr auto rule = dsl::list(dsl::parenthesized(dsl::p<Expr>) | dsl::p<Variable> |
                                             dsl::p<ConstantList> | dsl::p<ConstantRange> | dsl::p<Constant>);
      static constexpr auto value = lexy::as_list<std::vector<Expression>> >>
                                    lexy::callback<Expression>(
                                      [](std::vector<Expression> list)
                                      {
                                        if (list.empty())
                                        {
                                          return Expression{};
                                        }

                                        auto result = Expression{std::move(list.back())};

                                        for (auto& item : list | std::views::reverse | std::views::drop(1))
                                        {
                                          auto binaryPtr = std::make_unique<BinaryExpression>();
                                          binaryPtr->operand = std::move(item);
                                          binaryPtr->optOperation = BinaryExpression::Operation{
                                            .op = Operator::Add,
                                            .operand = std::move(result),
                                          };
                                          result = Expression{std::move(binaryPtr)};
                                        }

                                        return result;
                                      });
    };

    static constexpr auto atom = dsl::p<ExprAtom> | dsl::error<ExpectedOperand>;

    struct MathExists : dsl::postfix_op
    {
      static constexpr auto op = dsl::op<Operator::Exists>(detail::oplit::kExists);
      using operand = dsl::atom;
    };

    struct MathNot : dsl::prefix_op
    {
      static constexpr auto op =
        dsl::op<Operator::Not>(detail::oplit::kNotWord) / dsl::op<Operator::Not>(detail::oplit::kNotSymbol);
      using operand = MathExists;
    };

    struct MathAdd : dsl::infix_op_right
    {
      static constexpr auto op = dsl::op<Operator::Add>(detail::oplit::kAdd);
      using operand = MathNot;
    };

    struct MathRelational : dsl::infix_op_right
    {
      static constexpr auto op =
        dsl::op<Operator::Equal>(detail::oplit::kEqual) / dsl::op<Operator::NotEqual>(detail::oplit::kNotEqual) /
        dsl::op<Operator::LessEqual>(detail::oplit::kLessEqual) /
        dsl::op<Operator::GreaterEqual>(detail::oplit::kGreaterEqual) / dsl::op<Operator::Like>(detail::oplit::kLike) /
        dsl::op<Operator::In>(detail::oplit::kIn) / dsl::op<Operator::Less>(detail::oplit::kLess) /
        dsl::op<Operator::Greater>(detail::oplit::kGreater);
      using operand = MathAdd;
    };

    struct MathAnd : dsl::infix_op_right
    {
      static constexpr auto op =
        dsl::op<Operator::And>(detail::oplit::kAndWord) / dsl::op<Operator::And>(detail::oplit::kAndSymbol);
      using operand = MathRelational;
    };

    struct MathOr : dsl::infix_op_right
    {
      static constexpr auto op =
        dsl::op<Operator::Or>(detail::oplit::kOrWord) / dsl::op<Operator::Or>(detail::oplit::kOrSymbol);
      using operand = MathAnd;
    };

    using operation = MathOr;

    static constexpr auto value = lexy::callback<Expression>([](Expression lhs) { return lhs; },
                                                             [](Operator op, Expression expr)
                                                             {
                                                               auto unaryPtr = std::make_unique<UnaryExpression>();
                                                               unaryPtr->op = op;
                                                               unaryPtr->operand = std::move(expr);
                                                               return Expression{std::move(unaryPtr)};
                                                             },
                                                             [](Expression expr, Operator op)
                                                             {
                                                               auto unaryPtr = std::make_unique<UnaryExpression>();
                                                               unaryPtr->op = op;
                                                               unaryPtr->operand = std::move(expr);
                                                               return Expression{std::move(unaryPtr)};
                                                             },
                                                             [](Expression lhs, Operator op, Expression rhs)
                                                             {
                                                               auto binaryPtr = std::make_unique<BinaryExpression>();
                                                               binaryPtr->operand = std::move(lhs);
                                                               binaryPtr->optOperation = BinaryExpression::Operation{
                                                                 .op = op,
                                                                 .operand = std::move(rhs),
                                                               };
                                                               return Expression{std::move(binaryPtr)};
                                                             });
  };

  struct Stmt final
  {
    static constexpr auto whitespace = dsl::ascii::space;
    static constexpr auto rule = dsl::p<Expr> + dsl::eof;
    static constexpr auto value = lexy::forward<Expression>;
  };
  // NOLINTEND(readability-identifier-naming)

  std::optional<Expression> parseAdmittedExpression(std::string_view expr)
  {
    auto const input = lexy::string_input<lexy::utf8_char_encoding>{expr};

    if (auto optResult = lexy::parse<Stmt>(input, lexy::noop); optResult)
    {
      auto root = Expression{std::move(optResult).value()};
      normalize(root);
      return root;
    }

    return std::nullopt;
  }
} // namespace

namespace ao::query
{
  std::size_t appendDecodedQuotedEscape(std::string_view source, std::string& output)
  {
    auto const input = lexy::string_input<lexy::utf8_char_encoding>{source};
    auto scanner = lexy::scan(input, lexy::noop);
    auto scalar = lexy::scan_result<lexy::code_point>{};
    scanner.parse(scalar, detail::kStringEscapeBody);
    auto const end = scanner.position();

    if (!scalar || !std::move(scanner).finish().is_success())
    {
      return 0;
    }

    auto const consumed = static_cast<std::size_t>(end - source.data());
    output += lexy::as_string<std::string, lexy::utf8_char_encoding>(scalar.value());
    return consumed;
  }

  bool matchesExpressionSyntax(std::string_view expr)
  {
    if (expr.size() > kMaximumExpressionBytes ||
        admitTokens(detail::tokenizeCompletionQuery(expr)) != TokenAdmission::Allowed)
    {
      return false;
    }

    auto const input = lexy::string_input<lexy::utf8_char_encoding>{expr};
    return lexy::match<Stmt>(input);
  }

  Result<Expression> parse(std::string_view expr)
  {
    if (expr.size() > kMaximumExpressionBytes)
    {
      return complexityLimitError();
    }

    switch (admitTokens(detail::tokenizeCompletionQuery(expr)))
    {
      case TokenAdmission::OverBudget: return complexityLimitError();
      case TokenAdmission::MalformedList:
        return makeError(Error::Code::FormatRejected, "Query expression contains a malformed scalar list");
      case TokenAdmission::Allowed: break;
    }

    if (auto optExpression = parseAdmittedExpression(expr); optExpression)
    {
      return std::move(*optExpression);
    }

    return makeError(Error::Code::FormatRejected, std::format("failed to parse query expression '{}'", expr));
  }

  bool detail::hasCompletionPredicateShape(std::string_view prefix, std::span<CompletionToken const> tokens)
  {
    if (prefix.size() > kMaximumExpressionBytes)
    {
      return false;
    }

    if (!tokens.empty() && tokens.front().kind == CompletionTokenKind::Whitespace)
    {
      tokens = tokens.subspan(1);
    }

    if (tokens.empty())
    {
      return false;
    }

    if (tokens.size() == 1 && tokens.front().kind == CompletionTokenKind::Variable)
    {
      // The scanner uses the complete variable grammar. Only a tag is a
      // predicate by itself; the sigil classifies it without building an AST.
      return prefix[tokens.front().begin] == '#';
    }

    if (admitTokens(tokens) != TokenAdmission::Allowed)
    {
      return false;
    }

    auto const optExpression = parseAdmittedExpression(prefix);
    return optExpression && isPredicateExpression(*optExpression);
  }
} // namespace ao::query

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#ifdef _MSC_VER
#pragma warning(pop)
#endif
