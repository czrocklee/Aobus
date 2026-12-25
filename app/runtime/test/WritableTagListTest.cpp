// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/WritableTagList.h>

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>

namespace ao::rt::test
{
  TEST_CASE("WritableTagList - recognizes only a positive tag AST root")
  {
    CHECK(writableTagForListExpression(R"(#"road-trip")") == std::optional<std::string>{"road-trip"});
    CHECK(writableTagForListExpression(R"(#"Road Trip")") == std::optional<std::string>{"Road Trip"});
    CHECK(writableTagForListExpression(R"(  #"quote\"and\\slash"  )") ==
          std::optional<std::string>{R"(quote"and\slash)"});

    CHECK_FALSE(writableTagForListExpression("").has_value());
    CHECK_FALSE(writableTagForListExpression("#road-trip").has_value());
    CHECK_FALSE(writableTagForListExpression("$genre").has_value());
    CHECK(writableTagForListExpression("#rock") == "rock");
    CHECK_FALSE(writableTagForListExpression("#rock?").has_value());
    CHECK_FALSE(writableTagForListExpression("not #blocked").has_value());
    CHECK_FALSE(writableTagForListExpression("#rock and $year >= 2020").has_value());
    CHECK_FALSE(writableTagForListExpression("#rock or #jazz").has_value());
    CHECK_FALSE(writableTagForListExpression("(").has_value());
  }

  TEST_CASE("WritableTagList - returns exact empty and hex-escaped tag names")
  {
    auto const empty = std::string{};
    auto const embeddedNull = std::string{"a\0b", 3};
    CHECK(writableTagForListExpression(R"(#"")") == empty);
    CHECK(writableTagForListExpression(R"(#[""])") == empty);
    CHECK(writableTagForListExpression(R"(#"a\x00b")") == embeddedNull);
    CHECK_FALSE(writableTagForListExpression("#"));
    CHECK_FALSE(writableTagForListExpression(R"(not #"")"));
  }

  TEST_CASE("WritableTagList - serializes tag names without interpreting query syntax")
  {
    auto const tag = std::string{R"(旅程 "A"\B or #other)"};
    CHECK(serializeTagExpression("rock") == "#rock");
    auto const expression = serializeTagExpression(tag);
    CHECK(writableTagForListExpression(expression) == tag);
    CHECK_FALSE(hasListExpressionTagReference(expression, "other"));
  }

  TEST_CASE("WritableTagList - finds tag references anywhere in a valid expression")
  {
    CHECK(hasListExpressionTagReference(R"(#"road-trip")", "road-trip"));
    CHECK(hasListExpressionTagReference(R"(#"café")", "cafe\u0301"));
    CHECK(hasListExpressionTagReference(R"((#rock or #jazz) and not #blocked)", "rock"));
    CHECK(hasListExpressionTagReference(R"((#rock or #jazz) and not #blocked)", "jazz"));
    CHECK(hasListExpressionTagReference(R"((#rock or #jazz) and not #blocked)", "blocked"));
    CHECK_FALSE(hasListExpressionTagReference(R"((#rock or #jazz) and not #blocked)", "ambient"));
    CHECK_FALSE(hasListExpressionTagReference("(", "rock"));
  }

  TEST_CASE("WritableTagList - mutation reference checks compare NFC tags case-sensitively")
  {
    auto const expression = serializeTagExpression("cafe\u0301");
    auto const matchRes = checkNormalizedListTagReference(expression, "café");
    REQUIRE(matchRes);
    CHECK(*matchRes);
    auto const caseRes = checkNormalizedListTagReference(expression, "Café");
    REQUIRE(caseRes);
    CHECK_FALSE(*caseRes);

    // An unparseable stored expression is not a reference or a normalization failure.
    auto const invalidRes = checkNormalizedListTagReference("(", "café");
    REQUIRE(invalidRes);
    CHECK_FALSE(*invalidRes);
  }
} // namespace ao::rt::test
