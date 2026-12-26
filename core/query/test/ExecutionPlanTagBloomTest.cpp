// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "query/test/ExecutionPlanTestSupport.h"
#include <ao/query/detail/Bytecode.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace ao::query::test
{
  TEST_CASE("ExecutionPlan - records exact required tag symbols")
  {
    SECTION("Single tag")
    {
      auto const plan = compileOk(parseOk("#rock"));
      CHECK(plan.dictionarySymbols == std::vector<std::string>{"rock"});
      CHECK(plan.requiredTagSymbols == std::vector<std::uint32_t>{0});
    }

    SECTION("AND requires both tags")
    {
      auto const plan = compileOk(parseOk("#rock and #jazz"));
      CHECK(plan.dictionarySymbols == std::vector<std::string>{"rock", "jazz"});
      CHECK(plan.requiredTagSymbols == std::vector<std::uint32_t>{0, 1});
    }

    SECTION("OR has no tag required by every branch")
    {
      auto const plan = compileOk(parseOk("#rock or #jazz"));
      CHECK(plan.requiredTagSymbols.empty());
    }

    SECTION("OR retains a tag shared by every branch")
    {
      auto const plan = compileOk(parseOk("(#rock and #jazz) or (#rock and #blues)"));
      REQUIRE(plan.requiredTagSymbols.size() == 1);
      auto const symbol = plan.requiredTagSymbols.front();
      REQUIRE(symbol < plan.dictionarySymbols.size());
      CHECK(plan.dictionarySymbols[symbol] == "rock");
    }

    SECTION("Repeated required tags keep their first source order across branches")
    {
      auto const plan = compileOk(parseOk("(#rock and #jazz) or (#jazz and #rock)"));
      CHECK(plan.dictionarySymbols == std::vector<std::string>{"rock", "jazz"});
      CHECK(plan.requiredTagSymbols == std::vector<std::uint32_t>{0, 1});
    }

    SECTION("Required tags precede branch-only tags in first source order")
    {
      auto const plan = compileOk(parseOk("#live and ((#acoustic and #InternationalJazzFestivalRecording and #jazz) "
                                          "or (#jazz and #InternationalJazzFestivalRecording))"));
      CHECK(plan.dictionarySymbols ==
            std::vector<std::string>{"live", "InternationalJazzFestivalRecording", "jazz", "acoustic"});
      CHECK(plan.requiredTagSymbols == std::vector<std::uint32_t>{0, 1, 2});
    }

    SECTION("A required tag with an embedded NUL stays distinct from its prefix")
    {
      auto const plan = compileOk(parseOk(R"(#["a\x00b"] and (#a and #["a\x00b"]))"));
      CHECK(plan.dictionarySymbols == std::vector<std::string>{std::string{"a\0b", 3}, "a"});
      CHECK(plan.requiredTagSymbols == std::vector<std::uint32_t>{0, 1});
    }

    SECTION("Required tags are ordered by first occurrence even when negated")
    {
      auto const plan = compileOk(parseOk("(not #rock or #blues) and #jazz and #rock"));
      CHECK(plan.dictionarySymbols == std::vector<std::string>{"rock", "jazz", "blues"});
      CHECK(plan.requiredTagSymbols == std::vector<std::uint32_t>{0, 1});
    }

    SECTION("NOT has no positive required tag")
    {
      auto const plan = compileOk(parseOk("not #rock"));
      CHECK(plan.requiredTagSymbols.empty());
    }
  }
} // namespace ao::query::test
