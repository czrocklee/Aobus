// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include <ao/query/Serializer.h>

#include <ao/query/Expression.h>
#include <ao/query/Parser.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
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
  } // namespace

  TEST_CASE("Serializer - serializes system variable prefixes")
  {
    CHECK(serialize(VariableExpression{.type = VariableType::Metadata, .name = "artist"}) == "$artist");
    CHECK(serialize(VariableExpression{.type = VariableType::Property, .name = "duration"}) == "@duration");
  }

  TEST_CASE("Serializer - serializes user variable names")
  {
    SECTION("Simple names stay bare")
    {
      CHECK(serialize(VariableExpression{.type = VariableType::Tag, .name = "rock"}) == "#rock");
      CHECK(serialize(VariableExpression{.type = VariableType::Custom, .name = "isrc"}) == "%isrc");
    }

    SECTION("Numeric names stay bare")
    {
      CHECK(serialize(VariableExpression{.type = VariableType::Tag, .name = "123"}) == "#123");
      CHECK(serialize(VariableExpression{.type = VariableType::Custom, .name = "123"}) == "%123");
    }

    SECTION("Complex names are quoted and escaped")
    {
      auto const escaped = VariableExpression{.type = VariableType::Custom, .name = "quote\"and\\slash"};

      CHECK(serialize(VariableExpression{.type = VariableType::Tag, .name = "90s Rock"}) == R"(#"90s Rock")");
      CHECK(serialize(escaped) == R"(%"quote\"and\\slash")");
      CHECK(serialize(VariableExpression{.type = VariableType::Custom, .name = "with\nnewline"}) ==
            R"(%"with\nnewline")");
    }

    SECTION("Quoted names round-trip with stable spelling")
    {
      auto const cases = {
        std::pair{VariableExpression{.type = VariableType::Tag, .name = ""}, R"(#"")"},
        std::pair{VariableExpression{.type = VariableType::Custom, .name = ""}, R"(%"")"},
        std::pair{VariableExpression{.type = VariableType::Custom, .name = "Replay Gain"}, R"(%"Replay Gain")"},
        std::pair{VariableExpression{.type = VariableType::Tag, .name = std::string{"a\0b", 3}}, R"(#"a\x00b")"},
        std::pair{VariableExpression{.type = VariableType::Custom, .name = "a\u008Db"}, R"(%"a\x8Db")"},
      };

      for (auto const& [variable, expected] : cases)
      {
        CAPTURE(expected);
        auto const serialized = serialize(variable);
        CHECK(serialized == expected);
        auto const reparsed = parseOk(serialized);
        auto const* actual = std::get_if<VariableExpression>(&reparsed);
        REQUIRE(actual != nullptr);
        CHECK(actual->type == variable.type);
        CHECK(actual->name == variable.name);
        CHECK(serialize(reparsed) == serialized);
      }
    }
  }

  TEST_CASE("Serializer - serializes boolean constants")
  {
    CHECK(serialize(ConstantExpression{true}) == "true");
    CHECK(serialize(ConstantExpression{false}) == "false");
  }

  TEST_CASE("Serializer - serializes integer constants")
  {
    CHECK(serialize(ConstantExpression{std::int64_t{123}}) == "123");
    CHECK(serialize(ConstantExpression{std::int64_t{-7}}) == "-7");
  }

  TEST_CASE("Serializer - serializes unit constants")
  {
    CHECK(serialize(ConstantExpression{UnitConstantExpression{"44.1k"}}) == "44.1k");
  }

  TEST_CASE("Serializer - serializes string constants with quotes")
  {
    CHECK(serialize(ConstantExpression{std::string{"Bach"}}) == "\"Bach\"");
    CHECK(serialize(ConstantExpression{std::string{"quote\"and\\slash"}}) == R"("quote\"and\\slash")");
    CHECK(serialize(ConstantExpression{std::string{"line1\nline2"}}) == R"("line1\nline2")");
    CHECK(serialize(ConstantExpression{std::string{"col1\tcol2"}}) == R"("col1\tcol2")");
    CHECK(serialize(ConstantExpression{std::string{"cr\rlf"}}) == R"("cr\rlf")");
    CHECK(serialize(ConstantExpression{std::string{"has'apostrophe"}}) == R"("has'apostrophe")");
  }

  TEST_CASE("Serializer - round-trips string constants with control characters")
  {
    auto const original = std::string{"a\0\x1F\x7F", 4} + "\u0080\u009F\u00A0中\"\\\n\t\r";
    auto const serialized = serialize(ConstantExpression{original});
    CHECK(serialized == "\"a\\x00\\x1F\\x7F\\x80\\x9F\u00A0中"
                        R"(\"\\\n\t\r")");
    auto const reparsed = parseOk(serialized);

    auto const* constant = std::get_if<ConstantExpression>(&reparsed);
    REQUIRE(constant != nullptr);
    auto const* value = std::get_if<std::string>(constant);
    REQUIRE(value != nullptr);
    CHECK(*value == original);
    CHECK(serialize(reparsed) == serialized);
  }

  TEST_CASE("Serializer - serializes unary not")
  {
    SECTION("Variable operand")
    {
      auto unaryPtr = std::make_unique<UnaryExpression>();
      unaryPtr->op = Operator::Not;
      unaryPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "artist"};
      CHECK(serialize(Expression{std::move(unaryPtr)}) == "not $artist");
    }

    SECTION("Grouped comparison retains its negation after parsing")
    {
      auto binaryPtr = std::make_unique<BinaryExpression>();
      binaryPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "year"};
      binaryPtr->optOperation = BinaryExpression::Operation{.op = Operator::Equal, .operand = std::int64_t{2020}};
      auto unaryPtr = std::make_unique<UnaryExpression>();
      unaryPtr->op = Operator::Not;
      unaryPtr->operand = std::move(binaryPtr);

      auto const serialized = serialize(Expression{std::move(unaryPtr)});
      CHECK(serialized == "not ($year = 2020)");
      auto const reparsed = parseOk(serialized);
      auto const* negation = std::get_if<std::unique_ptr<UnaryExpression>>(&reparsed);
      REQUIRE(negation != nullptr);
      REQUIRE(*negation);
      CHECK((*negation)->op == Operator::Not);
      auto const* comparison = std::get_if<std::unique_ptr<BinaryExpression>>(&(*negation)->operand);
      REQUIRE(comparison != nullptr);
      REQUIRE(*comparison);
      auto const* field = std::get_if<VariableExpression>(&(*comparison)->operand);
      REQUIRE(field != nullptr);
      CHECK(field->type == VariableType::Metadata);
      CHECK(field->name == "year");
      REQUIRE((*comparison)->optOperation);
      CHECK((*comparison)->optOperation->op == Operator::Equal);
      auto const* constant = std::get_if<ConstantExpression>(&(*comparison)->optOperation->operand);
      REQUIRE(constant != nullptr);
      auto const* year = std::get_if<std::int64_t>(constant);
      REQUIRE(year != nullptr);
      CHECK(*year == 2020);
    }
  }

  TEST_CASE("Serializer - serializes existence tests")
  {
    CHECK(serialize(parseOk("$year?")) == "$year?");
    CHECK(serialize(parseOk("!$year?")) == "not $year?");
    CHECK(serialize(parseOk("not $composer?")) == "not $composer?");
    CHECK(serialize(parseOk("!@duration?")) == "not @duration?");
    CHECK(serialize(parseOk("!%rating?")) == "not %rating?");
    CHECK(serialize(parseOk("#favorite?")) == "#favorite?");
    CHECK(serialize(parseOk(R"(%"Replay Gain"?)")) == R"(%"Replay Gain"?)");

    auto binaryPtr = std::make_unique<BinaryExpression>();
    binaryPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "year"};
    binaryPtr->optOperation = BinaryExpression::Operation{.op = Operator::Equal, .operand = std::int64_t{1990}};

    auto unaryPtr = std::make_unique<UnaryExpression>();
    unaryPtr->op = Operator::Exists;
    unaryPtr->operand = std::move(binaryPtr);
    CHECK(serialize(Expression{std::move(unaryPtr)}) == "($year = 1990)?");
  }

  TEST_CASE("Serializer - serializes each binary operator token")
  {
    struct Case final
    {
      Operator op;
      std::string expected;
    };
    auto const cases = {Case{.op = Operator::And, .expected = "$a and $b"},
                        Case{.op = Operator::Or, .expected = "$a or $b"},
                        Case{.op = Operator::Less, .expected = "$a < $b"},
                        Case{.op = Operator::LessEqual, .expected = "$a <= $b"},
                        Case{.op = Operator::Greater, .expected = "$a > $b"},
                        Case{.op = Operator::GreaterEqual, .expected = "$a >= $b"},
                        Case{.op = Operator::Equal, .expected = "$a = $b"},
                        Case{.op = Operator::NotEqual, .expected = "$a != $b"},
                        Case{.op = Operator::Like, .expected = "$a ~ $b"},
                        Case{.op = Operator::In, .expected = "$a in $b"},
                        Case{.op = Operator::Add, .expected = "$a + $b"}};

    for (auto const& c : cases)
    {
      auto binaryPtr = std::make_unique<BinaryExpression>();
      binaryPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "a"};
      binaryPtr->optOperation = BinaryExpression::Operation{
        .op = c.op, .operand = VariableExpression{.type = VariableType::Metadata, .name = "b"}};

      CAPTURE(c.expected);
      CHECK(serialize(Expression{std::move(binaryPtr)}) == c.expected);
    }
  }

  TEST_CASE("Serializer - parenthesizes nested binary expressions")
  {
    // ($artist = "Bach") and ($year >= 2020)
    auto lhsPtr = std::make_unique<BinaryExpression>();
    lhsPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "artist"};
    lhsPtr->optOperation = BinaryExpression::Operation{.op = Operator::Equal, .operand = std::string{"Bach"}};

    auto rhsPtr = std::make_unique<BinaryExpression>();
    rhsPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "year"};
    rhsPtr->optOperation = BinaryExpression::Operation{.op = Operator::GreaterEqual, .operand = std::int64_t{2020}};

    auto rootPtr = std::make_unique<BinaryExpression>();
    rootPtr->operand = std::move(lhsPtr);
    rootPtr->optOperation = BinaryExpression::Operation{.op = Operator::And, .operand = std::move(rhsPtr)};

    auto result = serialize(Expression{std::move(rootPtr)});
    CHECK(result == "($artist = \"Bach\") and ($year >= 2020)");
  }

  TEST_CASE("Serializer - omits parentheses around root binary expressions")
  {
    auto binaryPtr = std::make_unique<BinaryExpression>();
    binaryPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "a"};
    binaryPtr->optOperation = BinaryExpression::Operation{.op = Operator::Equal, .operand = std::int64_t{1}};
    CHECK(serialize(Expression{std::move(binaryPtr)}) == "$a = 1");
  }

  TEST_CASE("Serializer - serializes in lists")
  {
    auto binaryPtr = std::make_unique<BinaryExpression>();
    binaryPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "artist"};
    binaryPtr->optOperation = BinaryExpression::Operation{
      .op = Operator::In, .operand = ListExpression{.values = {std::string{"Bach"}, std::string{"Mozart"}}}};

    CHECK(serialize(Expression{std::move(binaryPtr)}) == R"($artist in ["Bach", "Mozart"])");
  }

  TEST_CASE("Serializer - serializes in ranges")
  {
    auto binaryPtr = std::make_unique<BinaryExpression>();
    binaryPtr->operand = VariableExpression{.type = VariableType::Property, .name = "duration"};
    binaryPtr->optOperation = BinaryExpression::Operation{
      .op = Operator::In,
      .operand = RangeExpression{.lower = UnitConstantExpression{"2m30s"}, .upper = UnitConstantExpression{"5m"}}};

    CHECK(serialize(Expression{std::move(binaryPtr)}) == "@duration in 2m30s..5m");
  }

  TEST_CASE("Serializer - preserves canonical shape across parse serialize parse")
  {
    struct Case final
    {
      std::string_view input;
      std::string_view expected;
    };
    auto const queries = {
      Case{R"($artist = "Bach" and $year >= 2020)", R"(($artist = "Bach") and ($year >= 2020))"},
      Case{"not ($year = 2020)", "not ($year = 2020)"},
      Case{R"($title ~ "Bach" or $composer ~ "Mozart")", R"(($title ~ "Bach") or ($composer ~ "Mozart"))"},
      Case{R"(%isrc = "X" and @duration >= 3m)", R"((%isrc = "X") and (@duration >= 3m))"},
      Case{R"($artist in ["Bach", "Mozart"])", R"($artist in ["Bach", "Mozart"])"},
      Case{"@duration in 2m30s..5m", "@duration in 2m30s..5m"},
      Case{R"(#"90s Rock" and %"Replay Gain" = "high")", R"(#"90s Rock" and (%"Replay Gain" = "high"))"},
      Case{R"($year? and %"Replay Gain"?)", R"($year? and %"Replay Gain"?)"},
      Case{R"($title = "A \"quote\"")", R"($title = "A \"quote\"")"},
    };

    for (auto const& query : queries)
    {
      CAPTURE(query.input);
      auto const expr1 = parseOk(query.input);
      auto const s1 = serialize(expr1);
      auto const expr2 = parseOk(s1);
      auto const s2 = serialize(expr2);

      CHECK(s1 == query.expected);
      CHECK(s1 == s2);
    }
  }

  TEST_CASE("Serializer - handles empty or incomplete expressions defensively")
  {
    SECTION("Empty Expression")
    {
      // Default-constructed Expression is a Metadata variable with an empty name
      auto const empty = Expression{};
      CHECK(serialize(empty) == "$");
    }

    SECTION("Null Unary Operand")
    {
      auto unaryPtr = std::make_unique<UnaryExpression>();
      unaryPtr->op = Operator::Not;
      // unaryPtr->operand is default-constructed ($)
      CHECK(serialize(Expression{std::move(unaryPtr)}) == "not $");
    }

    SECTION("Null Binary Left Operand")
    {
      auto binaryPtr = std::make_unique<BinaryExpression>();
      // binaryPtr->operand is default-constructed ($)
      binaryPtr->optOperation = BinaryExpression::Operation{.op = Operator::And, .operand = ConstantExpression{true}};
      CHECK(serialize(Expression{std::move(binaryPtr)}) == "$ and true");
    }

    SECTION("Null Binary Right Operation")
    {
      auto binaryPtr = std::make_unique<BinaryExpression>();
      binaryPtr->operand = ConstantExpression{true};
      // binaryPtr->optOperation is nullopt
      CHECK(serialize(Expression{std::move(binaryPtr)}) == "true");
    }
  }
} // namespace ao::query::test
