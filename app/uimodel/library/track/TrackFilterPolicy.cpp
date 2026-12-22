// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "uimodel/library/track/TrackFilterPolicy.h"

#include <ao/query/Parser.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/utility/String.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::uimodel
{
  namespace
  {
    enum class TermByte : std::uint8_t
    {
      Literal,
      Escaped,
      Syntax,
    };

    struct QuoteState final
    {
      char quote = '\0';
      bool escaped = false;
    };

    void skipSpaces(std::string_view text, std::size_t& position)
    {
      while (position < text.size() && utility::isAsciiWhitespace(text[position]))
      {
        ++position;
      }
    }

    bool startsWithNotOperator(std::string_view text, std::size_t position)
    {
      auto const isNot = text.size() - position >= 3 && utility::toAsciiLower(text[position]) == 'n' &&
                         utility::toAsciiLower(text[position + 1]) == 'o' &&
                         utility::toAsciiLower(text[position + 2]) == 't';

      if (!isNot)
      {
        return false;
      }

      auto const end = position + 3;
      return end == text.size() || utility::isAsciiWhitespace(text[end]) || text[end] == '(' || text[end] == '!';
    }

    bool isExpressionVariablePrefix(char ch)
    {
      return ch == '$' || ch == '@' || ch == '#' || ch == '%';
    }

    TermByte advanceQuoteState(QuoteState& state, char ch)
    {
      if (state.quote == '\0')
      {
        if (ch == '\'' || ch == '"')
        {
          state.quote = ch;
          return TermByte::Syntax;
        }

        return TermByte::Literal;
      }

      if (state.escaped)
      {
        state.escaped = false;
        return TermByte::Escaped;
      }

      if (ch == '\\')
      {
        state.escaped = true;
        return TermByte::Syntax;
      }

      if (ch == state.quote)
      {
        state.quote = '\0';
        return TermByte::Syntax;
      }

      return TermByte::Literal;
    }

    std::string decodeQuickFilterTerm(std::string_view text)
    {
      auto result = std::string{};
      result.reserve(text.size());
      auto state = QuoteState{};

      while (!text.empty())
      {
        switch (auto const ch = text.front(); advanceQuoteState(state, ch))
        {
          case TermByte::Escaped:
            if (auto const consumed = query::appendDecodedQuotedEscape(text, result); consumed != 0)
            {
              text.remove_prefix(consumed);
              continue;
            }

            // Quick input retains unknown and unfinished escapes as literal text.
            result.push_back('\\');
            [[fallthrough]];
          case TermByte::Literal: result.push_back(ch); break;
          case TermByte::Syntax: break;
        }

        text.remove_prefix(1);
      }

      if (state.escaped)
      {
        result.push_back('\\');
      }

      return result;
    }
  } // namespace

  bool isExplicitTrackFilterExpression(std::string_view text)
  {
    std::size_t position = 0;
    skipSpaces(text, position);

    while (position < text.size())
    {
      if (text[position] == '(' || text[position] == '!')
      {
        ++position;
        skipSpaces(text, position);
        continue;
      }

      if (startsWithNotOperator(text, position))
      {
        position += 3;
        skipSpaces(text, position);
        continue;
      }

      break;
    }

    return position < text.size() && isExpressionVariablePrefix(text[position]);
  }

  TrackFilterMode classifyTrackFilter(std::string_view text, TrackFilterSyntax const syntax)
  {
    text = utility::trim(text);

    if (text.empty())
    {
      return TrackFilterMode::None;
    }

    if (syntax == TrackFilterSyntax::Expression || isExplicitTrackFilterExpression(text))
    {
      return TrackFilterMode::Expression;
    }

    auto state = QuoteState{};

    for (auto const ch : text)
    {
      if (state.quote == '\0' && utility::isAsciiWhitespace(ch))
      {
        continue;
      }

      if (advanceQuoteState(state, ch) != TermByte::Syntax || state.escaped)
      {
        return TrackFilterMode::Quick;
      }
    }

    return TrackFilterMode::None;
  }
} // namespace ao::uimodel

namespace ao::uimodel::detail
{
  std::vector<std::string> splitQuickFilterTerms(std::string_view text)
  {
    auto result = std::vector<std::string>{};
    auto optTermBegin = std::optional<std::size_t>{};
    auto state = QuoteState{};

    for (std::size_t index = 0; index < text.size(); ++index)
    {
      auto const ch = text[index];

      if (state.quote == '\0' && utility::isAsciiWhitespace(ch))
      {
        if (optTermBegin)
        {
          if (auto term = decodeQuickFilterTerm(text.substr(*optTermBegin, index - *optTermBegin)); !term.empty())
          {
            result.push_back(std::move(term));
          }

          optTermBegin.reset();
        }

        continue;
      }

      if (!optTermBegin)
      {
        optTermBegin = index;
      }

      advanceQuoteState(state, ch);
    }

    if (optTermBegin)
    {
      if (auto term = decodeQuickFilterTerm(text.substr(*optTermBegin)); !term.empty())
      {
        result.push_back(std::move(term));
      }
    }

    return result;
  }

  std::optional<QuickFilterCompletionToken> analyzeQuickFilterCompletion(std::string_view text, std::size_t cursor)
  {
    if (cursor > text.size())
    {
      return std::nullopt;
    }

    std::size_t tokenBegin = 0;
    auto state = QuoteState{};

    for (std::size_t index = 0; index < cursor; ++index)
    {
      auto const ch = text[index];

      if (state.quote == '\0' && utility::isAsciiWhitespace(ch))
      {
        tokenBegin = index + 1;
        continue;
      }

      advanceQuoteState(state, ch);
    }

    auto tokenEnd = cursor;

    while (tokenEnd < text.size())
    {
      auto const ch = text[tokenEnd];

      if (state.quote == '\0' && utility::isAsciiWhitespace(ch))
      {
        break;
      }

      advanceQuoteState(state, ch);
      ++tokenEnd;
    }

    auto prefix = decodeQuickFilterTerm(text.substr(tokenBegin, cursor - tokenBegin));

    if (prefix.empty())
    {
      return std::nullopt;
    }

    return QuickFilterCompletionToken{
      .replaceBegin = tokenBegin,
      .replaceEnd = tokenEnd,
      .prefix = std::move(prefix),
    };
  }
} // namespace ao::uimodel::detail
