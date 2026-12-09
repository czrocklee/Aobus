// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include <ao/query/Parser.h>

#include <ao/query/Expression.h>
#include <ao/query/FormatExpression.h>
#include <ao/query/QueryCompilation.h>
#include <ao/query/Serializer.h>
#include <ao/utility/VariantVisitor.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

namespace ao::query::test
{
  namespace
  {
    Expression parseOk(std::string_view text)
    {
      auto res = ::ao::query::parse(text);
      REQUIRE(res.has_value());
      return std::move(*res);
    }

    bool isParseRejected(std::string_view text)
    {
      return !::ao::query::parse(text).has_value();
    }

    char const* toString(Operator op)
    {
      switch (op)
      {
        case Operator::And: return "and";
        case Operator::Or: return "or";
        case Operator::Not: return "not";
        case Operator::Equal: return "eq";
        case Operator::NotEqual: return "ne";
        case Operator::Like: return "like";
        case Operator::Less: return "lt";
        case Operator::LessEqual: return "le";
        case Operator::Greater: return "gt";
        case Operator::GreaterEqual: return "ge";
        case Operator::In: return "in";
        case Operator::Add: return "add";
        case Operator::Exists: return "exists";
        default: return "unknown";
      }
    }

    struct Canonicalizer final
    {
      void operator()(std::unique_ptr<BinaryExpression> const& binaryPtr)
      {
        if (!binaryPtr)
        {
          return;
        }

        oss << "[b{" << toString(binaryPtr->optOperation->op) << "}";
        std::visit(*this, binaryPtr->operand);
        oss << ",";
        std::visit(*this, binaryPtr->optOperation->operand);
        oss << "]";
      }

      void operator()(std::unique_ptr<UnaryExpression> const& unaryPtr)
      {
        if (!unaryPtr)
        {
          return;
        }

        oss << "[u{" << toString(unaryPtr->op) << "}";
        std::visit(*this, unaryPtr->operand);
        oss << "]";
      }

      void operator()(VariableExpression const& variable)
      {
        oss << "[v{";

        switch (variable.type)
        {
          case VariableType::Metadata: oss << 'm'; break;
          case VariableType::Property: oss << 'p'; break;
          case VariableType::Tag: oss << 't'; break;
          case VariableType::Custom: oss << 'c'; break;
        }

        oss << "}" << variable.name << "]";
      }

      void operator()(ConstantExpression const& constant)
      {
        oss << "[c{";
        std::visit(utility::makeVisitor([this](std::monostate) { oss << "n}"; },
                                        [this](bool val) { oss << "b}" << (val ? "true" : "false"); },
                                        [this](std::int64_t val) { oss << "i}" << val; },
                                        [this](UnitConstantExpression const& val) { oss << "u}" << val.lexeme; },
                                        [this](std::string_view val) { oss << "s}" << val; }),
                   constant);
        oss << "]";
      }

      void operator()(ListExpression const& list)
      {
        oss << "[l";

        for (auto const& value : list.values)
        {
          std::visit(*this, Expression{value});
        }

        oss << "]";
      }

      void operator()(RangeExpression const& range)
      {
        oss << "[r";
        std::visit(*this, Expression{range.lower});
        oss << ",";
        std::visit(*this, Expression{range.upper});
        oss << "]";
      }

      std::ostringstream oss;
    };

    std::string canonicalize(Expression const& expr)
    {
      auto canonicalizer = Canonicalizer{};
      std::visit(canonicalizer, expr);
      return canonicalizer.oss.str();
    }
  } // namespace

  TEST_CASE("Parser - parses string literals")
  {
    CHECK("[c{s}Artist]" == canonicalize(parseOk("Artist")));
    CHECK("[c{s}Artist]" == canonicalize(parseOk("\"Artist\"")));
    CHECK("[c{s}Artist]" == canonicalize(parseOk("'Artist'")));
    CHECK("[c{s}A \"quote\"]" == canonicalize(parseOk(R"("A \"quote\"")")));
    CHECK("[c{s}A 'quote']" == canonicalize(parseOk(R"('A \'quote\'')")));
  }

  TEST_CASE("Parser - parses string escape sequences")
  {
    CHECK("[c{s}quote\"and\\slash]" == canonicalize(parseOk(R"("quote\"and\\slash")")));
    CHECK("[c{s}quote\"and\\slash]" == canonicalize(parseOk(R"('quote\"and\\slash')")));
    CHECK("[c{s}line1\nline2]" == canonicalize(parseOk(R"("line1\nline2")")));
    CHECK("[c{s}line1\nline2]" == canonicalize(parseOk(R"('line1\nline2')")));
    CHECK("[c{s}col1\tcol2]" == canonicalize(parseOk(R"("col1\tcol2")")));
    CHECK("[c{s}cr\rlf]" == canonicalize(parseOk(R"("cr\rlf")")));
  }

  TEST_CASE("Parser - decodes two-digit hex escapes as Unicode scalars")
  {
    CHECK(std::string_view{"[c{s}\0\u008DF\u00FA]", 12} == canonicalize(parseOk(R"('\x00\x8dF\xfA')")));
  }

  TEST_CASE("Parser - appends one quoted escape and reports source bytes consumed")
  {
    auto output = std::string{"prefix:"};

    SECTION("Short escape leaves trailing text unread")
    {
      CHECK(appendDecodedQuotedEscape("n\u0080", output) == 1);
      CHECK(output == "prefix:\n");
    }

    SECTION("Hex escape appends a UTF-8 scalar without consuming a trailing hex digit")
    {
      CHECK(appendDecodedQuotedEscape("x80F", output) == 3);
      CHECK(output == "prefix:\u0080");
    }

    SECTION("Hex escape can append a NUL byte")
    {
      CHECK(appendDecodedQuotedEscape("x00B", output) == 3);
      CHECK(output == std::string_view{"prefix:\0", 8});
    }
  }

  TEST_CASE("Parser - leaves output unchanged for missing or invalid quoted escapes")
  {
    for (auto const source : {std::string_view{}, std::string_view{"z00"}, std::string_view{"x8"}})
    {
      DYNAMIC_SECTION("Source: " << source)
      {
        auto output = std::string{"prefix:"};
        CHECK(appendDecodedQuotedEscape(source, output) == 0);
        CHECK(output == "prefix:");
      }
    }
  }

  TEST_CASE("Parser - parses system variables")
  {
    CHECK("[v{m}title]" == canonicalize(parseOk("$title")));
    CHECK("[v{m}artist]" == canonicalize(parseOk("$artist")));
    CHECK("[v{m}composer]" == canonicalize(parseOk("$composer")));
    CHECK("[v{m}work]" == canonicalize(parseOk("$work")));
    CHECK("[v{m}w]" == canonicalize(parseOk("$w")));
    CHECK("[v{p}duration]" == canonicalize(parseOk("@duration")));
  }

  TEST_CASE("Parser - parses user variable names")
  {
    SECTION("Bare tag and custom names allow numeric starts")
    {
      CHECK("[v{t}Tag]" == canonicalize(parseOk("#Tag")));
      CHECK("[v{t}123]" == canonicalize(parseOk("#123")));
      CHECK("[v{c}isrc]" == canonicalize(parseOk("%isrc")));
      CHECK("[v{c}123]" == canonicalize(parseOk("%123")));
      CHECK("[v{c}replaygaintrackgaindb]" == canonicalize(parseOk("%replaygaintrackgaindb")));
    }

    SECTION("Quoted names support spaces, Unicode, and escapes")
    {
      CHECK("[v{t}90s Rock]" == canonicalize(parseOk(R"(#"90s Rock")")));
      CHECK("[v{t}你说得对]" == canonicalize(parseOk(R"(#"你说得对")")));
      CHECK("[v{c}Replay Gain]" == canonicalize(parseOk(R"(%"Replay Gain")")));
      CHECK("[v{c}quote\"and\\slash]" == canonicalize(parseOk(R"(%"quote\"and\\slash")")));
      CHECK("[v{c}quote'and\nnewline]" == canonicalize(parseOk(R"(%"quote\'and\nnewline")")));
    }

    SECTION("Bracketed quoted accepted as well")
    {
      CHECK("[v{t}90s Rock]" == canonicalize(parseOk(R"(#["90s Rock"])")));
      CHECK("[v{c}Replay Gain]" == canonicalize(parseOk(R"(%["Replay Gain"])")));
    }
  }

  TEST_CASE("Parser - parses explicitly quoted empty user variable names")
  {
    CHECK("[v{t}]" == canonicalize(parseOk(R"(#"")")));
    CHECK("[v{c}]" == canonicalize(parseOk(R"(%"")")));
    CHECK("[v{t}]" == canonicalize(parseOk(R"(#[""])")));
    CHECK("[v{c}]" == canonicalize(parseOk(R"(%[""])")));
  }

  TEST_CASE("Parser - parses variable shortcuts")
  {
    CHECK("[v{m}t]" == canonicalize(parseOk("$t")));
    CHECK("[v{m}a]" == canonicalize(parseOk("$a")));
    CHECK("[v{m}al]" == canonicalize(parseOk("$al")));
    CHECK("[v{m}g]" == canonicalize(parseOk("$g")));
    CHECK("[v{m}c]" == canonicalize(parseOk("$c")));
    CHECK("[v{m}y]" == canonicalize(parseOk("$y")));
    CHECK("[v{m}tn]" == canonicalize(parseOk("$tn")));
    CHECK("[v{p}l]" == canonicalize(parseOk("@l")));
    CHECK("[v{p}br]" == canonicalize(parseOk("@br")));
    CHECK("[v{p}sr]" == canonicalize(parseOk("@sr")));
    CHECK("[v{p}bd]" == canonicalize(parseOk("@bd")));
  }

  TEST_CASE("Parser - parses implicit and explicit string concatenation")
  {
    CHECK("[b{add}[c{s}Artist],[c{s}Album]]" == canonicalize(parseOk("Artist + Album")));
    CHECK("[b{add}[c{s}Artist],[v{m}Album]]" == canonicalize(parseOk("Artist + $Album")));
    CHECK("[b{add}[c{s}Artist],[v{m}Album]]" == canonicalize(parseOk("Artist$Album")));
  }

  TEST_CASE("Parser - parses equality expressions")
  {
    CHECK("[b{eq}[v{m}artist],[c{s}Bach]]" == canonicalize(parseOk("$artist=Bach")));
    CHECK("[b{eq}[v{m}trackNumber],[c{i}12]]" == canonicalize(parseOk("$trackNumber=12")));
    CHECK("[b{eq}[v{m}year],[c{i}2020]]" == canonicalize(parseOk("$year=2020")));
  }

  TEST_CASE("Parser - parses Boolean-prefixed barewords as string predicate operands")
  {
    auto const withUnderscore = parseOk("$title = TRUE_9");
    auto const withDigit = parseOk("$title = FALSE0");

    CHECK("[b{eq}[v{m}title],[c{s}TRUE_9]]" == canonicalize(withUnderscore));
    CHECK("[b{eq}[v{m}title],[c{s}FALSE0]]" == canonicalize(withDigit));
    CHECK(compileQuery(withUnderscore));
    CHECK(compileQuery(withDigit));
  }

  TEST_CASE("Parser - parses inequality expressions")
  {
    CHECK("[b{ne}[v{m}artist],[c{s}Bach]]" == canonicalize(parseOk("$artist!=Bach")));
    CHECK("[b{ne}[v{m}year],[c{i}2020]]" == canonicalize(parseOk("$year!=2020")));
  }

  TEST_CASE("Parser - parses relational expressions")
  {
    CHECK("[b{lt}[v{m}year],[c{i}2000]]" == canonicalize(parseOk("$year<2000")));
    CHECK("[b{le}[v{m}year],[c{i}2000]]" == canonicalize(parseOk("$year<=2000")));
    CHECK("[b{gt}[v{p}duration],[c{i}180000]]" == canonicalize(parseOk("@duration>180000")));
    CHECK("[b{ge}[v{p}bitrate],[c{i}320]]" == canonicalize(parseOk("@bitrate>=320")));
  }

  TEST_CASE("Parser - parses like expressions")
  {
    CHECK("[b{like}[v{m}title],[c{s}Love]]" == canonicalize(parseOk("$title~Love")));
    CHECK("[b{like}[v{m}artist],[c{s}Bach]]" == canonicalize(parseOk("$artist~Bach")));
    CHECK(isParseRejected("$title~*Love"));
  }

  TEST_CASE("Parser - parses in lists")
  {
    CHECK("[b{in}[v{m}artist],[l[c{s}Bach][c{s}Mozart]]]" == canonicalize(parseOk(R"($artist in ["Bach", "Mozart"])")));
    CHECK("[b{in}[v{m}year],[l[c{i}1990][c{i}1991]]]" == canonicalize(parseOk("$year in [1990, 1991]")));
    CHECK("[b{in}[v{p}duration],[l[c{u}3m][c{u}4m]]]" == canonicalize(parseOk("@duration in [3m, 4m]")));
  }

  TEST_CASE("Parser - parses in ranges")
  {
    CHECK("[b{in}[v{m}year],[r[c{i}1990],[c{i}1999]]]" == canonicalize(parseOk("$year in 1990..1999")));
    CHECK("[b{in}[v{p}duration],[r[c{u}2m30s],[c{u}5m]]]" == canonicalize(parseOk("@duration in 2m30s..5m")));
    CHECK("[b{in}[v{p}sampleRate],[r[c{u}44.1k],[c{u}48k]]]" == canonicalize(parseOk("@sampleRate in 44.1k..48k")));
  }

  TEST_CASE("Parser - parses logical operators")
  {
    CHECK("[b{and}[b{eq}[v{m}artist],[c{s}Bach]],[c{b}true]]" == canonicalize(parseOk("$artist=Bach && true")));
    CHECK("[b{and}[b{eq}[v{m}artist],[c{s}Bach]],[c{b}true]]" == canonicalize(parseOk("$artist=Bach and true")));
    CHECK("[b{or}[b{eq}[v{m}artist],[c{s}Bach]],[c{b}true]]" == canonicalize(parseOk("$artist=Bach || true")));
    CHECK("[b{or}[b{eq}[v{m}artist],[c{s}Bach]],[c{b}true]]" == canonicalize(parseOk("$artist=Bach or true")));
    CHECK("[u{not}[v{m}artist]]" == canonicalize(parseOk("not $artist")));
    CHECK("[u{not}[v{m}artist]]" == canonicalize(parseOk("!$artist")));
  }

  TEST_CASE("Parser - parses existence tests")
  {
    CHECK("[u{exists}[v{m}year]]" == canonicalize(parseOk("$year?")));
    CHECK("[u{exists}[v{p}duration]]" == canonicalize(parseOk("@duration?")));
    CHECK("[u{exists}[v{c}rating]]" == canonicalize(parseOk("%rating?")));
    CHECK("[u{exists}[v{c}Replay Gain]]" == canonicalize(parseOk(R"(%"Replay Gain"?)")));
    CHECK("[u{exists}[v{c}Replay Gain]]" == canonicalize(parseOk(R"(%["Replay Gain"]?)")));
    CHECK("[u{exists}[v{t}favorite]]" == canonicalize(parseOk("#favorite?")));
    CHECK("[u{not}[u{exists}[v{m}year]]]" == canonicalize(parseOk("!$year?")));
    CHECK("[u{not}[u{exists}[v{m}year]]]" == canonicalize(parseOk("not $year?")));

    CHECK("[u{exists}[b{eq}[v{m}year],[c{i}1990]]]" == canonicalize(parseOk("($year = 1990)?")));
    CHECK("[u{exists}[c{i}1990]]" == canonicalize(parseOk("1990?")));
    CHECK("[u{exists}[c{s}Bach]]" == canonicalize(parseOk(R"("Bach"?)")));
  }

  TEST_CASE("Parser - applies precedence and grouping")
  {
    SECTION("And Binds Tighter Than Or")
    {
      CHECK("[b{or}[b{eq}[v{m}a],[c{s}x]],[b{and}[b{eq}[v{m}b],[c{s}y]],[b{eq}[v{m}c],[c{s}z]]]]" ==
            canonicalize(parseOk("$a = x or $b = y and $c = z")));
    }

    SECTION("Parentheses Override Precedence")
    {
      CHECK("[b{and}[b{or}[b{eq}[v{m}a],[c{s}x]],[b{eq}[v{m}b],[c{s}y]]],[b{eq}[v{m}c],[c{s}z]]]" ==
            canonicalize(parseOk("($a = x or $b = y) and $c = z")));
    }

    SECTION("Add Binds Tighter Than Relational")
    {
      CHECK("[b{eq}[b{add}[v{m}trackNumber],[c{i}1]],[c{i}12]]" == canonicalize(parseOk("$trackNumber + 1 = 12")));
    }

    SECTION("Nested Parentheses Parse Correctly")
    {
      CHECK("[b{eq}[v{m}artist],[c{s}Bach]]" == canonicalize(parseOk("(($artist = Bach))")));
    }
  }

  TEST_CASE("Parser - applies keyword boundaries and token rules")
  {
    SECTION("Bareword CanContainKeywordSubstring")
    {
      CHECK("[c{s}Bandroid]" == canonicalize(parseOk("Bandroid")));
      CHECK("[c{s}oratorio]" == canonicalize(parseOk("oratorio")));
      CHECK("[c{s}notation]" == canonicalize(parseOk("notation")));
      CHECK("[c{s}in9]" == canonicalize(parseOk("in9")));
      CHECK("[c{s}in_value]" == canonicalize(parseOk("in_value")));
    }

    SECTION("Keyword Operators Honor Bareword Boundary")
    {
      // and/or/not must only act as operators when standing as a complete token, exactly like in.
      // A trailing digit or underscore keeps them part of a bareword rather than splitting off.
      CHECK("[c{s}and9]" == canonicalize(parseOk("and9")));
      CHECK("[c{s}or9]" == canonicalize(parseOk("or9")));
      CHECK("[c{s}not9]" == canonicalize(parseOk("not9")));
      CHECK("[c{s}and_x]" == canonicalize(parseOk("and_x")));
      CHECK("[c{s}or_x]" == canonicalize(parseOk("or_x")));
      CHECK("[c{s}not_x]" == canonicalize(parseOk("not_x")));

      // In operator position, a near-keyword token must stay a single bareword (here concatenated
      // onto the preceding operand) rather than being mis-split into an operator plus a residual.
      CHECK("[b{add}[v{m}a],[c{s}and_b]]" == canonicalize(parseOk("$a and_b")));
      CHECK("[b{add}[v{m}a],[c{s}or_b]]" == canonicalize(parseOk("$a or_b")));
    }

    SECTION("Logical Keywords Are Case Insensitive")
    {
      // Any casing of and/or/not/in folds to the same operator (identical AST to the lowercase form).
      CHECK("[b{and}[b{eq}[v{m}artist],[c{s}Bach]],[c{b}true]]" == canonicalize(parseOk("$artist=Bach AND true")));
      CHECK("[b{and}[b{eq}[v{m}artist],[c{s}Bach]],[c{b}true]]" == canonicalize(parseOk("$artist=Bach And true")));
      CHECK("[u{not}[v{m}artist]]" == canonicalize(parseOk("NOT $artist")));
      CHECK("[u{not}[v{m}artist]]" == canonicalize(parseOk("Not $artist")));
      CHECK("[b{in}[v{m}year],[l[c{i}1990][c{i}1991]]]" == canonicalize(parseOk("$year IN [1990, 1991]")));

      // Boolean constants fold across casing too.
      CHECK("[c{b}true]" == canonicalize(parseOk("TRUE")));
      CHECK("[c{b}true]" == canonicalize(parseOk("True")));
      CHECK("[c{b}false]" == canonicalize(parseOk("FALSE")));

      // Reserved in any case: an unquoted bareword equal to a keyword (any casing) is rejected,
      // so it must be quoted; a longer bareword merely containing it stays a plain string.
      CHECK("[b{eq}[v{m}a],[c{s}AND]]" == canonicalize(parseOk("$a = 'AND'")));
      CHECK("[c{s}ANDROID]" == canonicalize(parseOk("ANDROID")));
    }

    SECTION("Custom Identifier Allows Underscore And Digits")
    {
      CHECK("[v{c}replaygain_track_gain_db]" == canonicalize(parseOk("%replaygain_track_gain_db")));
    }
  }

  TEST_CASE("Parser - parses arithmetic expressions")
  {
    CHECK("[b{add}[c{s}hello],[v{m}artist]]" == canonicalize(parseOk("hello + $artist")));
    CHECK("[b{add}[v{m}trackNumber],[c{i}12]]" == canonicalize(parseOk("$trackNumber + 12")));
    CHECK("[b{add}[v{p}duration],[c{i}1000]]" == canonicalize(parseOk("@duration+1000")));
  }

  TEST_CASE("Parser - parses boolean constants")
  {
    CHECK("[c{b}true]" == canonicalize(parseOk("true")));
    CHECK("[c{b}false]" == canonicalize(parseOk("false")));
  }

  TEST_CASE("Parser - parses integer constants")
  {
    CHECK("[c{i}0]" == canonicalize(parseOk("0")));
    CHECK("[c{i}123]" == canonicalize(parseOk("123")));
    CHECK("[c{i}-456]" == canonicalize(parseOk("-456")));
  }

  TEST_CASE("Parser - parses unit constants")
  {
    CHECK("[c{u}3m]" == canonicalize(parseOk("3m")));
    CHECK("[c{u}2m30s]" == canonicalize(parseOk("2m30s")));
    CHECK("[b{ge}[v{p}duration],[c{u}120s]]" == canonicalize(parseOk("@duration>=120s")));
    CHECK("[b{ge}[v{p}bitrate],[c{u}100k]]" == canonicalize(parseOk("@bitrate>=100k")));
    CHECK("[b{eq}[v{p}sampleRate],[c{u}44.1k]]" == canonicalize(parseOk("@sampleRate=44.1k")));
  }

  TEST_CASE("Parser - parses empty strings")
  {
    CHECK("[c{s}]" == canonicalize(parseOk("''")));
    CHECK("[c{s}]" == canonicalize(parseOk("\"\"")));
  }

  TEST_CASE("Parser - rejects invalid input")
  {
    SECTION("Empty and Whitespace")
    {
      CHECK(isParseRejected(""));
      CHECK(isParseRejected("   "));
    }

    SECTION("Variable Token Rules")
    {
      CHECK(isParseRejected("$1bad"));
      CHECK(isParseRejected("$123"));
      CHECK(isParseRejected("@123"));
      CHECK(isParseRejected("$"));
      CHECK(isParseRejected("@"));
      CHECK(isParseRejected("#"));
      CHECK(isParseRejected("%"));
    }

    SECTION("Unterminated Quotes")
    {
      CHECK(isParseRejected("'Bach"));
      CHECK(isParseRejected("\"Bach"));
    }

    SECTION("Malformed Parentheses")
    {
      CHECK(isParseRejected("()"));
      CHECK(isParseRejected("($artist = Bach"));
    }

    SECTION("Malformed Lists")
    {
      CHECK(isParseRejected("$artist in []"));
      CHECK(isParseRejected("$artist in [Bach,]"));
      CHECK(isParseRejected("$artist in [Bach Mozart]"));
    }

    SECTION("Malformed Ranges")
    {
      CHECK(isParseRejected("$year in 1990.."));
      CHECK(isParseRejected("$year in ..1999"));
      CHECK(isParseRejected("$year in 1990...1999"));
    }

    SECTION("Invalid Escape Sequences")
    {
      CHECK(isParseRejected(R"($title = "a \x")"));
      CHECK(isParseRejected(R"($title = 'a \x8')"));
      CHECK(isParseRejected(R"(%["bad\x8g"])"));
      CHECK(isParseRejected(R"("\xＦ0")"));
      CHECK(isParseRejected(R"("\X00")"));
      CHECK(isParseRejected(R"($title = "a \u")"));
      CHECK(isParseRejected(R"(%"bad\")"));
      CHECK(isParseRejected(R"xy(%"trailing\)xy"));
    }

    SECTION("Raw control characters in quoted text")
    {
      CHECK(isParseRejected(std::string_view{"\"a\0b\"", 5}));
      CHECK(isParseRejected("\"a\x1F\""));
      CHECK(isParseRejected("'a\x7F'"));
      CHECK(isParseRejected("#\"a\u0085\""));
    }
  }

  TEST_CASE("Parser - matches expression syntax without building AST")
  {
    SECTION("Accepts complete expressions")
    {
      CHECK(matchesExpressionSyntax("#rock"));
      CHECK(matchesExpressionSyntax(R"($artist = "Miles")"));
      CHECK(matchesExpressionSyntax("$title"));
      CHECK(matchesExpressionSyntax("3m"));
    }

    SECTION("Rejects incomplete or invalid expressions")
    {
      CHECK_FALSE(matchesExpressionSyntax(""));
      CHECK_FALSE(matchesExpressionSyntax("$artist ="));
      CHECK_FALSE(matchesExpressionSyntax(R"($artist in ["Miles",)"));
      CHECK_FALSE(matchesExpressionSyntax(R"(#"unterminated)"));
    }
  }

  TEST_CASE("Parser - reports syntax errors as Result errors")
  {
    auto const okRes = ::ao::query::parse("$artist = Bach");
    CHECK(okRes.has_value());

    auto const badRes = ::ao::query::parse("$artist =");
    REQUIRE_FALSE(badRes.has_value());
    CHECK(badRes.error().code == Error::Code::FormatRejected);
    CHECK_FALSE(badRes.error().message.empty());
  }

  TEST_CASE("Parser - admits bounded recursive work and rejects excessive flat and nested expressions")
  {
    auto adjacent = std::string{};

    for (std::size_t index = 0; index < 512; ++index)
    {
      adjacent += "1 ";
    }

    {
      auto admittedRes = ::ao::query::parse(adjacent);
      REQUIRE(admittedRes);
      CHECK_FALSE(serialize(*admittedRes).empty());
      std::ignore = compileQuery(*admittedRes);
      CHECK(compileFormat(*admittedRes));
    }

    adjacent += '1';

    for (auto const& excessive :
         {adjacent, std::string(65, '(') + "true" + std::string(65, ')'), std::string(65537, ' ')})
    {
      auto rejectedRes = ::ao::query::parse(excessive);
      REQUIRE_FALSE(rejectedRes);
      CHECK(rejectedRes.error().code == Error::Code::FormatRejected);
      CHECK(rejectedRes.error().message.contains("complexity"));
      CHECK_FALSE(matchesExpressionSyntax(excessive));
    }

    auto nestedRes = ::ao::query::parse(std::string(64, '(') + "true" + std::string(64, ')'));
    REQUIRE(nestedRes);
    CHECK(compileQuery(*nestedRes));
    CHECK(serialize(*nestedRes) == "true");
  }

  TEST_CASE("Parser - distinguishes malformed scalar lists from complexity limits")
  {
    for (auto const& expression : {std::string{"$year in [[1]]"},
                                   std::string{"$year in [1 + 2]"},
                                   std::string{"$year in [1, 2"},
                                   std::string{"$year in ["} + std::string(65000, '('),
                                   std::string{"$year in ["} + std::string(1000, '(') + "]"})
    {
      auto const res = ::ao::query::parse(expression);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message.contains("malformed scalar list"));
      CHECK_FALSE(matchesExpressionSyntax(expression));
    }
  }

  TEST_CASE("Parser - admission counts quoted values and scalar lists without artificial AST depth")
  {
    auto const quoted = std::string(1, '"') + std::string(1000, '(') + '"';
    CHECK(::ao::query::parse(quoted));
    auto list = std::string{"$year in ["};

    for (std::size_t index = 0; index < 1024; ++index)
    {
      if (index != 0)
      {
        list += ',';
      }

      list += std::to_string(index);
    }

    list += ']';
    auto expressionRes = ::ao::query::parse(list);
    REQUIRE(expressionRes);
    CHECK(compileQuery(*expressionRes));
    CHECK_FALSE(serialize(*expressionRes).empty());
    CHECK(::ao::query::parse(std::string(1, '"') + std::string(65534, 'x') + '"'));
  }
} // namespace ao::query::test
