// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "uimodel/library/track/TrackFilterPolicy.h"
#include <ao/query/Parser.h>
#include <ao/query/Serializer.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/utility/String.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace ao::uimodel;

namespace ao::uimodel::test
{
  TEST_CASE("TrackFilterResolution - resolves quick search terms")
  {
    SECTION("Empty filter")
    {
      auto const resolved = resolveTrackFilter("");
      CHECK(resolved.mode == TrackFilterMode::None);
      CHECK(resolved.expression.empty());
    }

    SECTION("Single term")
    {
      auto const resolved = resolveTrackFilter("beatles");
      CHECK(resolved.mode == TrackFilterMode::Quick);
      CHECK(resolved.expression ==
            "($title ~ \"beatles\" or $artist ~ \"beatles\" or $album ~ \"beatles\" or $albumArtist ~ "
            "\"beatles\" or $genre ~ \"beatles\" or $composer ~ \"beatles\" or $work ~ \"beatles\" or "
            "#beatles)");
    }

    SECTION("Multiple terms join the non-empty groups directly")
    {
      auto const resolved = resolveTrackFilter(R"(beatles "" help live)");
      CHECK(resolved.mode == TrackFilterMode::Quick);
      CHECK(resolved.expression == resolveTrackFilter("beatles").expression + " and " +
                                     resolveTrackFilter("help").expression + " and " +
                                     resolveTrackFilter("live").expression);
      CHECK(query::parse(resolved.expression).has_value());
    }

    SECTION("Quoted terms")
    {
      auto const resolved = resolveTrackFilter("\"the beatles\"");
      CHECK(resolved.mode == TrackFilterMode::Quick);
      CHECK(resolved.expression.contains("\"the beatles\""));
      CHECK(resolved.expression.contains(R"(#"the beatles")"));
    }

    SECTION("Numeric terms are valid tag names")
    {
      auto const resolved = resolveTrackFilter("123");
      CHECK(resolved.mode == TrackFilterMode::Quick);
      CHECK(resolved.expression.contains("or #123"));
    }
  }

  TEST_CASE("TrackFilterResolution - Quick classification agrees with decoded search terms")
  {
    auto const check = [](std::string_view text, std::vector<std::string> const& expectedTerms)
    {
      CAPTURE(text);
      auto const expectedMode = expectedTerms.empty() ? TrackFilterMode::None : TrackFilterMode::Quick;
      CHECK(classifyTrackFilter(text) == expectedMode);
      CHECK(detail::splitQuickFilterTerms(utility::trim(text)) == expectedTerms);
      auto const resolved = resolveTrackFilter(text);
      CHECK(resolved.mode == expectedMode);
      CHECK(resolved.expression.empty() == expectedTerms.empty());
    };

    check("   ", {});
    check(R"(  '' ""  )", {});
    check("'  ", {});
    check("' '", {" "});
    check(R"("'")", {"'"});
    check("'\\", {"\\"});
    check(R"("\"")", {"\""});
    check(R"("\x41" '' "\q")", {"A", R"(\q)"});
    check("'' Bach", {"Bach"});
  }

  TEST_CASE("TrackFilterResolution - empty quotes clear only a Quick search")
  {
    CHECK(resolveTrackFilter("\"\"").mode == TrackFilterMode::None);
    CHECK(resolveTrackFilter("  ", TrackFilterSyntax::Expression).mode == TrackFilterMode::None);
    auto const expression = resolveTrackFilter("\"\"", TrackFilterSyntax::Expression);
    CHECK(expression.mode == TrackFilterMode::Expression);
    CHECK(expression.expression == "\"\"");
  }

  TEST_CASE("TrackFilterResolution - resolves complex expressions")
  {
    SECTION("Expression starting with $")
    {
      auto const resolved = resolveTrackFilter("$year > 2000");
      CHECK(resolved.mode == TrackFilterMode::Expression);
      CHECK(resolved.expression == "$year > 2000");
    }

    SECTION("Expression starting with @")
    {
      auto const resolved = resolveTrackFilter("@jazz");
      CHECK(resolved.mode == TrackFilterMode::Expression);
      CHECK(resolved.expression == "@jazz");
    }

    SECTION("Expression starting after parentheses and unary negation")
    {
      for (auto const* const expression : {"($year > 2000)", "not $year?", "NOT ($year?)", "!$year?"})
      {
        CHECK(resolveTrackFilter(expression).mode == TrackFilterMode::Expression);
      }
    }
  }

  TEST_CASE("TrackFilterResolution - punctuation inside plain text remains a Quick filter")
  {
    for (auto const* const filter : {"P!nk", "Live (1999)", "A+B", "rock $year"})
    {
      INFO(filter);
      CHECK(resolveTrackFilter(filter).mode == TrackFilterMode::Quick);
    }
  }

  TEST_CASE("TrackFilterResolution - decodes serialized Quick-filter terms without losing escapes")
  {
    auto const value = std::string{R"(C:\Music "Live")"};
    auto const serialized = query::serialize(query::ConstantExpression{value});
    auto const resolved = resolveTrackFilter(serialized);

    CHECK(resolved.mode == TrackFilterMode::Quick);
    CHECK(resolved.expression.contains(serialized));
    CHECK(query::parse(resolved.expression).has_value());
  }

  TEST_CASE("TrackFilterResolution - decodes quoted escapes and preserves literal spellings")
  {
    using EscapeCase = std::pair<std::string_view, std::string_view>;

    for (auto const& [input, term] : std::array{
           EscapeCase{R"('Code\xaFA')",
                      "Code\u00AF"
                      "A"},
           EscapeCase{R"("Code\nNext\tEnd\r")", "Code\nNext\tEnd\r"},
           EscapeCase{R"("Code\x8G")", R"(Code\x8G)"},
           EscapeCase{R"('Code\x8')", R"(Code\x8)"},
           EscapeCase{R"("Code\X85")", R"(Code\X85)"},
           EscapeCase{R"(Code\x85)", R"(Code\x85)"},
           EscapeCase{R"("Code\\x85")", R"(Code\x85)"},
         })
    {
      CAPTURE(input);
      auto const resolved = resolveTrackFilter(input);
      auto const quoted = query::serialize(query::ConstantExpression{std::string{term}});
      CHECK(resolved.mode == TrackFilterMode::Quick);
      CHECK(resolved.expression.contains("$title ~ " + quoted));
    }
  }

  TEST_CASE("TrackFilterResolution - distinguishes a hex escape from literal text in title and tag branches")
  {
    auto const control = resolveTrackFilter(R"("Code\x85")");
    CHECK(control.mode == TrackFilterMode::Quick);
    CHECK(control.expression.contains(R"($title ~ "Code\x85")"));
    CHECK(control.expression.contains(R"(#"Code\x85")"));

    auto const literal = resolveTrackFilter(R"("Code\\x85")");
    CHECK(literal.mode == TrackFilterMode::Quick);
    CHECK(literal.expression.contains(R"($title ~ "Code\\x85")"));
    CHECK(literal.expression.contains(R"(#"Code\\x85")"));
  }

  TEST_CASE("TrackFilterResolution - preserves quick terms containing both quote styles")
  {
    auto const resolved = resolveTrackFilter(R"FILTER("a'b"'"')FILTER");

    CHECK(resolved.mode == TrackFilterMode::Quick);
    CHECK(resolved.expression.contains(R"FILTER($title ~ "a'b\"")FILTER"));
    CHECK(resolved.expression.contains(R"FILTER(#"a'b\"")FILTER"));
    CHECK_FALSE(resolved.expression.contains(R"FILTER($title ~ "a'b'")FILTER"));
    CHECK(query::parse(resolved.expression).has_value());
  }
} // namespace ao::uimodel::test
