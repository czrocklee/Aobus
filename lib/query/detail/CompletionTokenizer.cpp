// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "query/detail/CompletionTokenizer.h"

#include "query/detail/CompletionTokenRules.h"
#include "query/detail/Lexical.h"
#include <ao/Contract.h>

#include <lexy/action/scan.hpp>
#include <lexy/callback/noop.hpp>
#include <lexy/dsl/ascii.hpp>
#include <lexy/dsl/base.hpp>
#include <lexy/dsl/capture.hpp>
#include <lexy/dsl/code_point.hpp>
#include <lexy/dsl/literal.hpp>
#include <lexy/dsl/production.hpp>
#include <lexy/dsl/scan.hpp>
#include <lexy/dsl/token.hpp>
#include <lexy/encoding.hpp>
#include <lexy/input/string_input.hpp>
#include <lexy/lexeme.hpp>

#include <cstddef>
#include <string_view>
#include <type_traits>
#include <vector>

namespace ao::query::detail
{
  namespace
  {
    constexpr bool isPartialTailStart(char ch)
    {
      return isVariableSigil(ch) || ch == '"' || ch == '\'';
    }

    std::size_t findClosingQuote(std::string_view text, std::size_t quoteBegin)
    {
      auto const quote = text[quoteBegin];

      for (auto offset = quoteBegin + 1; offset < text.size(); ++offset)
      {
        if (auto const ch = text[offset]; ch == '\\')
        {
          // An invalid or dangling escape makes the whole quoted literal unterminated,
          // so treat it as a PartialTail and do not let a later quote close it.
          auto const input = lexy::string_input<lexy::utf8_char_encoding>{text.substr(offset + 1)};
          auto reader = input.reader();

          if (!lexy::try_match_token(dsl::token(kStringEscapeBody), reader))
          {
            return std::string_view::npos;
          }

          offset = static_cast<std::size_t>(reader.position() - text.data()) - 1;
        }
        else if (ch == quote)
        {
          return offset;
        }
      }

      return std::string_view::npos;
    }

    bool isPartialTailAt(std::string_view text, std::size_t begin)
    {
      if (begin >= text.size() || !isPartialTailStart(text[begin]))
      {
        return false;
      }

      if (text[begin] == '"' || text[begin] == '\'')
      {
        return findClosingQuote(text, begin) == std::string_view::npos;
      }

      if (isSystemVariableSigil(text[begin]))
      {
        return text.size() - begin == 1 || !isQueryIdentifierStart(text[begin + 1]);
      }

      if (text.size() - begin == 1)
      {
        return true;
      }

      if (text[begin + 1] == '"')
      {
        return findClosingQuote(text, begin + 1) == std::string_view::npos;
      }

      if (text[begin + 1] == '[')
      {
        if (text.size() - begin <= 2 || text[begin + 2] != '"')
        {
          return true;
        }

        auto const quoteEnd = findClosingQuote(text, begin + 2);

        return quoteEnd == std::string_view::npos || text.size() - quoteEnd <= 1 || text[quoteEnd + 1] != ']';
      }

      return !isQueryIdentifierChar(text[begin + 1]);
    }

    constexpr std::size_t offsetFrom(std::string_view text, char const* address)
    {
      return static_cast<std::size_t>(address - text.data());
    }

    template<typename Scanner, typename Rule>
    bool tryBranchToken(Scanner& scanner,
                        Rule rule,
                        std::string_view text,
                        CompletionTokenKind kind,
                        std::vector<CompletionToken>& tokens)
    {
      using Reader = std::remove_cvref_t<decltype(scanner.remaining_input().reader())>;
      auto result = lexy::scan_result<lexy::lexeme<Reader>>{};

      if (!scanner.branch(result, lexy::dsl::capture(rule)))
      {
        return false;
      }

      if (!result)
      {
        return false;
      }

      tokens.push_back(CompletionToken{
        .kind = kind,
        .begin = offsetFrom(text, result.value().begin()),
        .end = offsetFrom(text, result.value().end()),
      });
      return true;
    }

    template<typename Scanner>
    bool tryBranchWhitespace(Scanner& scanner, std::string_view text, std::vector<CompletionToken>& tokens)
    {
      auto const begin = scanner.position();

      if (!scanner.branch(lexy::dsl::ascii::space))
      {
        return false;
      }

      while (scanner.branch(lexy::dsl::ascii::space))
      {
      }

      tokens.push_back(CompletionToken{
        .kind = CompletionTokenKind::Whitespace,
        .begin = offsetFrom(text, begin),
        .end = offsetFrom(text, scanner.position()),
      });
      return true;
    }

    template<typename Scanner>
    bool tryBranchKnownToken(Scanner& scanner, std::string_view text, std::vector<CompletionToken>& tokens)
    {
      namespace dsl = lexy::dsl;

      return tryBranchWhitespace(scanner, text, tokens) ||
             tryBranchToken(scanner, dsl::p<AsToken<SystemVariable>>, text, CompletionTokenKind::Variable, tokens) ||
             tryBranchToken(scanner, dsl::p<AsToken<UserVariable>>, text, CompletionTokenKind::Variable, tokens) ||
             tryBranchToken(
               scanner, dsl::p<AsToken<QuotedStringConstant>>, text, CompletionTokenKind::StringLiteral, tokens) ||
             tryBranchToken(scanner, dsl::p<AsToken<UnitConstant>>, text, CompletionTokenKind::UnitLiteral, tokens) ||
             tryBranchToken(
               scanner, dsl::p<AsToken<BooleanConstant>>, text, CompletionTokenKind::BooleanLiteral, tokens) ||
             tryBranchToken(
               scanner, dsl::p<AsToken<NegativeInteger>>, text, CompletionTokenKind::IntegerLiteral, tokens) ||
             tryBranchToken(
               scanner, dsl::p<AsToken<PositiveInteger>>, text, CompletionTokenKind::IntegerLiteral, tokens) ||
             tryBranchToken(
               scanner, dsl::p<LogicalOperatorToken>, text, CompletionTokenKind::LogicalOperator, tokens) ||
             tryBranchToken(
               scanner, dsl::p<RelationalOperatorToken>, text, CompletionTokenKind::RelationalOperator, tokens) ||
             tryBranchToken(scanner, dsl::p<PrefixOperatorToken>, text, CompletionTokenKind::PrefixOperator, tokens) ||
             tryBranchToken(
               scanner, dsl::p<PostfixOperatorToken>, text, CompletionTokenKind::PostfixOperator, tokens) ||
             tryBranchToken(scanner, dsl::p<AddOperatorToken>, text, CompletionTokenKind::AddOperator, tokens) ||
             tryBranchToken(scanner, LEXY_LIT(".."), text, CompletionTokenKind::RangeDelimiter, tokens) ||
             tryBranchToken(scanner, dsl::lit_c<'['>, text, CompletionTokenKind::OpenList, tokens) ||
             tryBranchToken(scanner, dsl::lit_c<']'>, text, CompletionTokenKind::CloseList, tokens) ||
             tryBranchToken(scanner, dsl::lit_c<'('>, text, CompletionTokenKind::OpenGroup, tokens) ||
             tryBranchToken(scanner, dsl::lit_c<')'>, text, CompletionTokenKind::CloseGroup, tokens) ||
             tryBranchToken(scanner, dsl::lit_c<','>, text, CompletionTokenKind::Comma, tokens) ||
             tryBranchToken(
               scanner, dsl::p<AsToken<BarewordStringConstant>>, text, CompletionTokenKind::Bareword, tokens);
    }
  } // namespace

  std::vector<CompletionToken> tokenizeCompletionQuery(std::string_view text)
  {
    auto const input = lexy::string_input<lexy::utf8_char_encoding>{text};
    auto scanner = lexy::scan(input, lexy::noop);
    auto tokens = std::vector<CompletionToken>{};

    while (scanner && !scanner.is_at_eof())
    {
      if (auto const tokenBegin = offsetFrom(text, scanner.position()); isPartialTailAt(text, tokenBegin))
      {
        tokens.push_back(
          CompletionToken{.kind = CompletionTokenKind::PartialTail, .begin = tokenBegin, .end = text.size()});
        break;
      }

      if (tryBranchKnownToken(scanner, text, tokens))
      {
        continue;
      }

      auto const begin = offsetFrom(text, scanner.position());

      if (begin < text.size() && isPartialTailStart(text[begin]))
      {
        tokens.push_back(CompletionToken{.kind = CompletionTokenKind::PartialTail, .begin = begin, .end = text.size()});
        break;
      }

      scanner.parse(lexy::dsl::code_point);
      tokens.push_back(CompletionToken{
        .kind = scanner ? CompletionTokenKind::Unknown : CompletionTokenKind::PartialTail,
        .begin = begin,
        .end = scanner ? offsetFrom(text, scanner.position()) : text.size(),
      });
    }

    return tokens;
  }

  std::string_view tokenText(std::string_view text, CompletionToken token)
  {
    AO_EXPECTS(
      token.begin <= token.end && token.end <= text.size(), "Completion token range must belong to the supplied text");
    return text.substr(token.begin, token.end - token.begin);
  }
} // namespace ao::query::detail
