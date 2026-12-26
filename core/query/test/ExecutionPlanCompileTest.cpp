// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "query/test/ExecutionPlanTestSupport.h"
#include <ao/AudioCodec.h>
#include <ao/Error.h>
#include <ao/query/Expression.h>
#include <ao/query/FieldIds.h>
#include <ao/query/detail/Bytecode.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ao::query::test
{
  TEST_CASE("ExecutionPlan - compiles simple expressions")
  {
    auto const expr = parseOk("$artist = Bach");
    auto plan = compileOk(expr);

    CHECK(plan.dictionarySymbols == std::vector<std::string>{"Bach"});
    CHECK(plan.stringConstants.empty());
    CHECK(plan.requiresDictionary);
    CHECK(checkComparison(plan, OpCode::Eq, Field::ArtistId, 0, 0)->operand == 1);
    CHECK_FALSE(plan.matchesAll);
  }

  TEST_CASE("ExecutionPlan - compiles constant true expressions")
  {
    auto const expr = parseOk("true");
    auto const plan = compileOk(expr);

    // Constant truth must not depend on the optional matchesAll shortcut.
    auto const constant = findInstruction(plan, OpCode::LoadConstant);
    CHECK(constant->operand == 0);
    CHECK(constant->constValue == 1);
    CHECK(plan.accessProfile == AccessProfile::NoTrackData);
    CHECK_FALSE(plan.requiresDictionary);
  }

  TEST_CASE("ExecutionPlan - compiles metadata fields")
  {
    auto const expr = parseOk("$title = 'Test'");
    auto plan = compileOk(expr);

    CHECK(plan.stringConstants == std::vector<std::string>{"Test"});
    CHECK(plan.dictionarySymbols.empty());
    CHECK(checkComparison(plan, OpCode::Eq, Field::Title, 0)->operand == 1);
  }

  TEST_CASE("ExecutionPlan - compiles property fields")
  {
    auto const expr = parseOk("@duration > 180000");
    auto const plan = compileOk(expr);

    CHECK(checkComparison(plan, OpCode::Gt, Field::Duration, 180000)->operand == 1);
  }

  TEST_CASE("ExecutionPlan - compiles codec constants")
  {
    SECTION("WAV")
    {
      auto plan = compileOk(parseOk("@codec = WAV"));

      auto it = std::ranges::find(plan.instructions, OpCode::LoadConstant, &Instruction::op);

      REQUIRE(it != plan.instructions.end());
      CHECK(std::cmp_equal(it->constValue, audioCodecStorageValue(AudioCodec::Wav)));
    }

    SECTION("Opus")
    {
      auto plan = compileOk(parseOk("@codec = Opus"));

      auto it = std::ranges::find(plan.instructions, OpCode::LoadConstant, &Instruction::op);

      REQUIRE(it != plan.instructions.end());
      CHECK(std::cmp_equal(it->constValue, audioCodecStorageValue(AudioCodec::Opus)));
    }
  }

  TEST_CASE("ExecutionPlan - rejects unsupported codec constants")
  {
    std::ignore = compileError(parseOk("@codec = VORBIS"));
    CHECK_THAT(
      compileError(parseOk("'FLAC' = @codec")).message, Catch::Matchers::ContainsSubstring("@codec on the left"));
  }

  TEST_CASE("ExecutionPlan - compiles logical and")
  {
    auto const expr = parseOk("$artist = Bach && $genre = Classical");
    auto plan = compileOk(expr);

    CHECK(plan.dictionarySymbols == std::vector<std::string>{"Bach", "Classical"});
    auto const artist = checkComparison(plan, OpCode::Eq, Field::ArtistId, 0, 0);
    auto const genre = checkComparison(plan, OpCode::Eq, Field::GenreId, 0, 1, 1);
    auto const conjunction = findInstruction(plan, OpCode::And);
    CHECK(artist < genre);
    CHECK(genre < conjunction);
    CHECK(artist->operand == 1);
    CHECK(genre->operand == artist->operand + 1);
    CHECK(conjunction->operand == genre->operand - 1);
  }

  TEST_CASE("ExecutionPlan - compiles logical or")
  {
    auto const expr = parseOk("$artist = Bach || $artist = Mozart");
    auto plan = compileOk(expr);

    CHECK(plan.dictionarySymbols == std::vector<std::string>{"Bach", "Mozart"});
    auto const bach = checkComparison(plan, OpCode::Eq, Field::ArtistId, 0, 0);
    auto const mozart = checkComparison(plan, OpCode::Eq, Field::ArtistId, 0, 1, 1);
    auto const disjunction = findInstruction(plan, OpCode::Or);
    CHECK(bach < mozart);
    CHECK(mozart < disjunction);
    CHECK(bach->operand == 1);
    CHECK(mozart->operand == bach->operand + 1);
    CHECK(disjunction->operand == mozart->operand - 1);
  }

  TEST_CASE("ExecutionPlan - compiles logical not")
  {
    auto const expr = parseOk("not #favorite");
    auto plan = compileOk(expr);

    CHECK(plan.dictionarySymbols == std::vector<std::string>{"favorite"});
    auto const tag = findInstruction(plan, OpCode::Exists);
    auto const negation = findInstruction(plan, OpCode::Not);
    CHECK(tag < negation);
    CHECK(tag->field == static_cast<std::uint8_t>(Field::Tag));
    CHECK(tag->dictionarySymbol == 0);
    CHECK(tag->operand == 0);
    CHECK(negation->operand == tag->operand);
  }

  TEST_CASE("ExecutionPlan - compiles existence tests")
  {
    SECTION("FieldExistenceEmitsExistsOpcode")
    {
      auto const plan = compileOk(parseOk("$year?"));

      REQUIRE(plan.instructions.size() == 1);
      CHECK(plan.instructions[0].op == OpCode::Exists);
      CHECK(plan.instructions[0].field == static_cast<std::uint8_t>(Field::Year));
      CHECK(plan.accessProfile == AccessProfile::HotOnly);
    }

    SECTION("ColdFieldExistenceUpdatesAccessProfile")
    {
      auto const plan = compileOk(parseOk("@duration?"));

      REQUIRE(plan.instructions.size() == 1);
      CHECK(plan.instructions[0].op == OpCode::Exists);
      CHECK(plan.instructions[0].field == static_cast<std::uint8_t>(Field::Duration));
      CHECK(plan.accessProfile == AccessProfile::ColdOnly);
    }
  }

  TEST_CASE("ExecutionPlan - rejects bare non-tag predicate operands")
  {
    std::ignore = compileError(parseOk("$year"));
    std::ignore = compileError(parseOk("@duration"));
    std::ignore = compileError(parseOk("%rating"));
    std::ignore = compileError(parseOk("not $year"));
    CHECK_THAT(compileError(parseOk("!$year")).message, Catch::Matchers::ContainsSubstring("!$year?"));
    std::ignore = compileError(parseOk("$artist and $year = 1990"));
    std::ignore = compileError(parseOk("$artist or $year = 1990"));
    std::ignore = compileError(parseOk("$year = 1990 or $artist"));
  }

  TEST_CASE("ExecutionPlan - diagnoses the first bare field in predicate position before a generic rejection")
  {
    auto const error = compileError(parseOk("1 or (not $year and $artist)"));
    CHECK_THAT(error.message, Catch::Matchers::ContainsSubstring("bare field '$year'"));
    CHECK(compileError(parseOk("1 or $year = 1990")).message == "query expression is not a predicate");

    CHECK_THAT(compileError(parseOk("(#rock or $artist) = true")).message,
               Catch::Matchers::ContainsSubstring("bare field '$artist'"));
    CHECK_THAT(compileError(parseOk("(not $artist) = true")).message,
               Catch::Matchers::ContainsSubstring("bare field '$artist'"));
  }

  TEST_CASE("ExecutionPlan - rejects existence on non-variable operands")
  {
    std::ignore = compileError(parseOk("($year = 1990)?"));
    std::ignore = compileError(parseOk("1990?"));
    std::ignore = compileError(parseOk(R"("Bach"?)"));
  }

  TEST_CASE("ExecutionPlan - accepts bare and negated tag predicates")
  {
    std::ignore = compileOk(parseOk("#favorite"));
    std::ignore = compileOk(parseOk("!#favorite"));
  }

  TEST_CASE("ExecutionPlan - compiles relational operators")
  {
    auto expr = parseOk("$year < 2000");
    auto plan = compileOk(expr);

    CHECK(checkComparison(plan, OpCode::Lt, Field::Year, 2000)->operand == 1);

    expr = parseOk("$year <= 2000");
    plan = compileOk(expr);

    CHECK(checkComparison(plan, OpCode::Le, Field::Year, 2000)->operand == 1);
  }

  TEST_CASE("ExecutionPlan - rejects text and numeric comparisons without coercion")
  {
    for (auto const* expression : {
           "$year = '2020'",
           "'2020' <= $year",
           "$title = 2020",
           "$year = $title",
           "$title < $year",
           "$artist = 1",
           "1 != $artist",
           "%label != 1",
         })
    {
      CAPTURE(expression);
      std::ignore = compileError(parseOk(expression));
    }
  }

  TEST_CASE("ExecutionPlan - rejects comparisons that mix booleans with text or integers")
  {
    for (auto const* expression : {
           "$album = ($artist = 'Bach')",
           "($artist = 'Bach') = $album",
           "$year = true",
           "#rock = 1",
           "0 < #rock",
           "true = 1",
         })
    {
      CAPTURE(expression);
      std::ignore = compileError(parseOk(expression));
    }
  }

  TEST_CASE("ExecutionPlan - type errors identify the field or its accepted literals")
  {
    CHECK_THAT(
      compileError(parseOk("@codec = true")).message, Catch::Matchers::ContainsSubstring("codec name or an integer"));
    CHECK_THAT(compileError(parseOk("#rock = 'x'")).message, Catch::Matchers::ContainsSubstring("#rock"));
    CHECK_THAT(compileError(parseOk("2020 <= $title")).message, Catch::Matchers::ContainsSubstring("$title"));
  }

  TEST_CASE("ExecutionPlan - rejects add operators")
  {
    auto const expr = parseOk("$title + $artist");
    std::ignore = compileError(expr);
  }

  TEST_CASE("ExecutionPlan - compiles boolean false to constant zero")
  {
    auto const expr = parseOk("false");
    auto plan = compileOk(expr);
    REQUIRE_FALSE(plan.instructions.empty());
    CHECK(plan.instructions[0].op == OpCode::LoadConstant);
    CHECK(plan.instructions[0].constValue == 0);
    CHECK_FALSE(plan.matchesAll);
  }

  TEST_CASE("ExecutionPlan - a wrapped comparison operand keeps its literal type")
  {
    auto wrapperPtr = std::make_unique<BinaryExpression>();
    wrapperPtr->operand = ConstantExpression{std::int64_t{1990}};
    auto comparisonPtr = std::make_unique<BinaryExpression>();
    comparisonPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "year"};
    comparisonPtr->optOperation = BinaryExpression::Operation{.op = Operator::Equal, .operand = std::move(wrapperPtr)};
    auto const expression = Expression{std::move(comparisonPtr)};
    auto const plan = compileOk(expression);
    CHECK(checkComparison(plan, OpCode::Eq, Field::Year, 1990)->operand == 1);
  }

  TEST_CASE("ExecutionPlan - rejects invalid AST nodes")
  {
    SECTION("Unsupported variable type")
    {
      auto var = VariableExpression{.type = static_cast<VariableType>(99), .name = "invalid"};
      std::ignore = compileError(var);
    }

    SECTION("Unsupported variable type reaches field resolution in a comparison")
    {
      auto binaryPtr = std::make_unique<BinaryExpression>();
      binaryPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "year"};
      binaryPtr->optOperation =
        BinaryExpression::Operation{.op = Operator::Equal, .operand = ConstantExpression{std::int64_t{1990}}};
      auto expression = Expression{std::move(binaryPtr)};

      auto const validPlan = compileOk(expression);
      CHECK(checkComparison(validPlan, OpCode::Eq, Field::Year, 1990)->operand == 1);

      std::get<std::unique_ptr<BinaryExpression>>(expression)->operand =
        VariableExpression{.type = static_cast<VariableType>(99), .name = "year"};
      auto const error = compileError(expression);
      CHECK(error.code == Error::Code::FormatRejected);
      CHECK_THAT(error.message, Catch::Matchers::ContainsSubstring("unsupported variable type for 'year'"));
    }

    SECTION("Unsupported operator in BinaryExpression")
    {
      auto binaryPtr = std::make_unique<BinaryExpression>();
      binaryPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "title"};
      binaryPtr->optOperation =
        BinaryExpression::Operation{.op = Operator::Add, .operand = ConstantExpression{std::int64_t{100}}};

      std::ignore = compileError(std::move(binaryPtr));

      auto binaryInvalidPtr = std::make_unique<BinaryExpression>();
      binaryInvalidPtr->operand = VariableExpression{.type = VariableType::Metadata, .name = "title"};
      binaryInvalidPtr->optOperation =
        BinaryExpression::Operation{.op = static_cast<Operator>(99), .operand = ConstantExpression{std::int64_t{100}}};

      std::ignore = compileError(std::move(binaryInvalidPtr));
    }

    SECTION("Compiler rejects unsupported unary operators")
    {
      auto unaryPtr = std::make_unique<UnaryExpression>();
      unaryPtr->op = Operator::Add; // Unsupported unary operator
      unaryPtr->operand = VariableExpression{.type = VariableType::Tag, .name = "rock"};

      std::ignore = compileError(std::move(unaryPtr));
    }
  }
} // namespace ao::query::test
