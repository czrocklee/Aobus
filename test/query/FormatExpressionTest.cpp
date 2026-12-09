// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/query/FormatExpression.h>

#include "test/query/ExecutionPlanTestSupport.h"
#include "test/query/PlanEvaluatorTestSupport.h"
#include <ao/AudioCodec.h>
#include <ao/Error.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/TrackView.h>
#include <ao/query/Expression.h>
#include <ao/query/FieldIds.h>
#include <ao/query/FormatPlan.h>
#include <ao/query/Parser.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::query::test
{
  namespace
  {
    FormatPlan compileFormatOk(Expression const& expr)
    {
      auto res = compileFormat(expr);
      REQUIRE(res.has_value());
      return std::move(*res);
    }

    Error compileFormatError(Expression const& expr)
    {
      auto res = compileFormat(expr);
      REQUIRE_FALSE(res.has_value());
      CHECK(res.error().code == Error::Code::FormatRejected);
      return res.error();
    }

    TrackSpec formatTrackSpec()
    {
      return TrackSpec{.title = "Cello Suite",
                       .artist = "Johann Sebastian Bach",
                       .album = "Solo Works",
                       .albumArtist = "Bach",
                       .composer = "Bach",
                       .work = "BWV 1007",
                       .movement = "Prelude",
                       .genre = "Classical",
                       .year = 1720,
                       .trackNumber = 3,
                       .trackTotal = 6,
                       .discNumber = 1,
                       .discTotal = 2,
                       .movementNumber = 1,
                       .movementTotal = 6,
                       .duration = std::chrono::seconds{143},
                       .bitrate = 912000,
                       .sampleRate = 96000,
                       .channels = 2,
                       .bitDepth = 24,
                       .codec = AudioCodec::Flac,
                       .customPairs = {{"catalog", "Archiv 123"}},
                       .credits = {{.name = "Carlos Kleiber", .kind = CreditKind::Conductor},
                                   {.name = "Vienna Philharmonic", .kind = CreditKind::Ensemble},
                                   {.name = "Yo-Yo Ma", .kind = CreditKind::Soloist}}};
    }

    std::string evaluate(std::string_view expression, TrackFixture& fixture)
    {
      auto const ast = parseOk(expression);
      auto const plan = compileFormatOk(ast);
      auto const context = library::DictionaryReadContext{fixture.dictionary()};
      auto const binding = FormatBinding{plan, context};
      auto const evaluator = FormatEvaluator{};
      auto output = std::string{};
      evaluator.evaluate(binding, fixture.view(), output);
      return output;
    }
  } // namespace

  // A binding keeps the context's address, so it accepts only a context that
  // outlives the constructor call.
  static_assert(std::is_constructible_v<FormatBinding, FormatPlan const&, library::DictionaryReadContext const&>);
  static_assert(!std::is_constructible_v<FormatBinding, FormatPlan const&, library::DictionaryReadContext>);

  TEST_CASE("FormatExpression - text compilation preserves parser and scalar diagnostics")
  {
    SECTION("Malformed text reports the parser error")
    {
      constexpr char const* kMalformedText = "$artist =";
      auto const parseRes = ::ao::query::parse(kMalformedText);
      REQUIRE_FALSE(parseRes);
      auto const planRes = compileFormatText(kMalformedText);
      REQUIRE_FALSE(planRes);
      CHECK(planRes.error().code == parseRes.error().code);
      CHECK(planRes.error().message == parseRes.error().message);
    }

    SECTION("A valid predicate reports the scalar compiler error")
    {
      constexpr char const* kPredicateText = "$year > 2000";
      auto const error = compileFormatError(parseOk(kPredicateText));
      auto const planRes = compileFormatText(kPredicateText);
      REQUIRE_FALSE(planRes);
      CHECK(planRes.error().code == error.code);
      CHECK(planRes.error().message == error.message);
    }
  }

  TEST_CASE("FormatExpression - concatenates fields and literals")
  {
    auto fixture = TrackFixture{formatTrackSpec()};

    CHECK(evaluate(R"($artist + " - " + $title)", fixture) == "Johann Sebastian Bach - Cello Suite");
    CHECK(evaluate(R"($albumArtist + "/" + $year + " - " + $album)", fixture) == "Bach/1720 - Solo Works");
    CHECK(evaluate(R"($artist " - " $title)", fixture) == "Johann Sebastian Bach - Cello Suite");
  }

  TEST_CASE("FormatExpression - preserves valid Unicode output literals")
  {
    auto const plan = compileFormatOk(parseOk("'Cafe\u0301'"));
    auto const binding = FormatBinding{plan};
    auto output = std::string{};
    FormatEvaluator{}.evaluate(binding, TrackView{{}, {}}, output);

    CHECK(output == "Cafe\u0301");
  }

  TEST_CASE("FormatExpression - formats cold fields custom metadata and properties")
  {
    auto fixture = TrackFixture{formatTrackSpec()};

    CHECK(evaluate(R"($trackNumber + "/" + $trackTotal + " " + $work)", fixture) == "3/6 BWV 1007");
    CHECK(evaluate(R"($movementNumber + "/" + $movementTotal + " " + $movement)", fixture) == "1/6 Prelude");
    CHECK(evaluate(R"($conductor + " / " + $ensemble + " / " + $soloist)", fixture) ==
          "Carlos Kleiber / Vienna Philharmonic / Yo-Yo Ma");
    CHECK(evaluate(R"(@codec + " " + @sampleRate + "Hz " + @bitDepth + "bit")", fixture) == "FLAC 96000Hz 24bit");
    CHECK(evaluate(R"(%catalog + " " + @duration)", fixture) == "Archiv 123 143000");
  }

  TEST_CASE("FormatExpression - joins selected credit names preserving duplicates and kind order")
  {
    auto fixture = TrackFixture{TrackSpec{.credits = {
                                            {.name = "Player; literal", .kind = CreditKind::Performer, .role = "Piano"},
                                            {.name = "Second", .kind = CreditKind::Conductor},
                                            {.name = "Orchestra", .kind = CreditKind::Ensemble},
                                            {.name = "First", .kind = CreditKind::Conductor},
                                            {.name = "First", .kind = CreditKind::Conductor, .role = "Other role"},
                                            {.name = "Solo", .kind = CreditKind::Soloist},
                                          }}};

    CHECK(evaluate("$conductor", fixture) == "Second; First; First");
    CHECK(evaluate("$ensemble", fixture) == "Orchestra");
    CHECK(evaluate("$soloist", fixture) == "Solo");
    CHECK(evaluate("$performer", fixture) == "Player; literal");
    CHECK(evaluate("$credit", fixture) == "Second; First; First; Orchestra; Solo; Player; literal");
    CHECK(evaluate("'[' + $conductor + ']'", fixture) == "[Second; First; First]");
  }

  TEST_CASE("FormatExpression - credit formatting declares cold and dictionary dependencies even for empty lists")
  {
    auto fixture = TrackFixture{};
    auto const context = library::DictionaryReadContext{fixture.dictionary()};
    auto const evaluator = FormatEvaluator{};

    for (auto const* expression : {"$conductor", "$ensemble", "$soloist", "$performer", "$credit"})
    {
      auto const plan = compileFormatOk(parseOk(expression));
      CHECK(plan.accessProfile == AccessProfile::ColdOnly);
      CHECK(plan.requiresDictionary);
      CHECK(plan.dictionarySymbols.empty());
      auto const binding = FormatBinding{plan, context};
      auto output = std::string{"stale"};
      evaluator.evaluate(binding, fixture.coldOnlyView(), output);
      CHECK(output.empty());
    }

    CHECK(compileFormatOk(parseOk("$title + $credit")).accessProfile == AccessProfile::HotAndCold);
  }

  TEST_CASE("FormatExpression - rejects track ids as format fields")
  {
    auto const ast = parseOk(R"($id + ": " + $title)");
    auto const error = compileFormatError(ast);
    CHECK(error.message.contains("unknown metadata field '$id'"));
  }

  TEST_CASE("FormatExpression - formats unknown codecs as empty")
  {
    auto spec = formatTrackSpec();
    spec.codec = AudioCodec::Unknown;
    auto fixture = TrackFixture{spec};

    CHECK(evaluate(R"("[" + @codec + "]")", fixture) == "[]");
  }

  TEST_CASE("FormatExpression - keeps unit constants as literal text")
  {
    auto fixture = TrackFixture{formatTrackSpec()};

    CHECK(evaluate(R"($title + " " + 3m)", fixture) == "Cello Suite 3m");
  }

  TEST_CASE("FormatExpression - shares query literal keyword tokenization")
  {
    auto fixture = TrackFixture{formatTrackSpec()};

    CHECK(evaluate(R"(TRUE + " " + False)", fixture) == "true false");
    CHECK(evaluate("TRUE_9", fixture) == "TRUE_9");
    CHECK(evaluate("FALSE0", fixture) == "FALSE0");
    CHECK(evaluate(R"("TRUE_9")", fixture) == "TRUE_9");
    CHECK(evaluate(R"("FALSE0")", fixture) == "FALSE0");
    CHECK_FALSE(::ao::query::parse("TRUE0.5m").has_value());
    CHECK(evaluate("TRUE + 0.5m", fixture) == "true0.5m");
    CHECK(evaluate(R"('AND' + " " + "Or")", fixture) == "AND Or");
    CHECK_FALSE(::ao::query::parse("AND").has_value());
  }

  TEST_CASE("FormatExpression - formats missing values as empty strings")
  {
    auto spec = formatTrackSpec();
    spec.albumArtist = {};
    spec.work = {};
    spec.movement = {};
    spec.trackNumber = 0;
    spec.movementNumber = 0;
    spec.customPairs = {};
    auto fixture = TrackFixture{spec};

    CHECK(evaluate(R"($albumArtist + "-" + $work + "-" + $movement + "-" + )"
                   R"($trackNumber + "-" + $movementNumber + "-" + %catalog)",
                   fixture) == "-----");
  }

  TEST_CASE("FormatExpression - reports access profile")
  {
    SECTION("HotOnly")
    {
      auto const ast = parseOk(R"($artist + " - " + $title)");
      auto const plan = compileFormatOk(ast);
      CHECK(plan.accessProfile == AccessProfile::HotOnly);
    }

    SECTION("ColdOnly")
    {
      auto const ast = parseOk(R"($trackNumber + %catalog)");
      auto const plan = compileFormatOk(ast);
      CHECK(plan.accessProfile == AccessProfile::ColdOnly);
    }

    SECTION("HotAndCold")
    {
      auto const ast = parseOk(R"($artist + " - " + $trackNumber)");
      auto const plan = compileFormatOk(ast);
      CHECK(plan.accessProfile == AccessProfile::HotAndCold);
    }

    SECTION("NoTrackData")
    {
      auto const ast = parseOk(R"("literal")");
      auto const plan = compileFormatOk(ast);
      CHECK(plan.accessProfile == AccessProfile::NoTrackData);
    }
  }

  TEST_CASE("FormatExpression - evaluates literal-only plans without track data")
  {
    auto const ast = parseOk(R"("literal")");
    auto const plan = compileFormatOk(ast);
    auto const evaluator = FormatEvaluator{};
    auto const emptyTrack = TrackView{std::span<std::byte const>{}, std::span<std::byte const>{}};

    auto const binding = FormatBinding{plan};
    auto output = std::string{"stale data"};
    evaluator.evaluate(binding, emptyTrack, output);
    CHECK(output == "literal");
  }

  TEST_CASE("FormatEvaluator - clears and reuses caller-owned output")
  {
    auto fixture = TrackFixture{formatTrackSpec()};
    auto const ast = parseOk(R"($artist + "|" + $title + "|" + %catalog + "|" + $year + "|" + @codec)");
    auto const plan = compileFormatOk(ast);
    auto const evaluator = FormatEvaluator{};
    auto output = std::string{"stale data"};
    auto const context = library::DictionaryReadContext{fixture.dictionary()};
    auto const binding = FormatBinding{plan, context};

    evaluator.evaluate(binding, fixture.view(), output);

    CHECK(output == "Johann Sebastian Bach|Cello Suite|Archiv 123|1720|FLAC");

    output += " appended garbage";
    evaluator.evaluate(binding, fixture.view(), output);
    CHECK(output == "Johann Sebastian Bach|Cello Suite|Archiv 123|1720|FLAC");
  }

  TEST_CASE("FormatExpression - rejects query-only expressions")
  {
    std::ignore = compileFormatError(parseOk("$artist = Bach"));
    std::ignore = compileFormatError(parseOk("$year?"));
    std::ignore = compileFormatError(parseOk("not $title"));
    std::ignore = compileFormatError(parseOk("$year in 1720..1730"));
  }

  TEST_CASE("FormatExpression - rejects non-scalar fields")
  {
    std::ignore = compileFormatError(parseOk("#favorite"));
    std::ignore = compileFormatError(parseOk("$coverArt"));
  }

  TEST_CASE("FormatExpression - rejects a missing binary node in a supplied AST")
  {
    auto const expression = Expression{std::unique_ptr<BinaryExpression>{}};

    std::ignore = compileFormatError(expression);
  }

  TEST_CASE("FormatExpression - rejects malformed UTF-8 in supplied AST text")
  {
    auto const malformed = std::string{"\xC0\xAF", 2};

    std::ignore = compileFormatError(ConstantExpression{malformed});
    std::ignore = compileFormatError(VariableExpression{.type = VariableType::Custom, .name = malformed});
  }

  TEST_CASE("FormatExpression - binds canonically equivalent custom keys")
  {
    auto fixture = TrackFixture{TrackSpec{.customPairs = {{"Café", "stored value"}}}};

    CHECK(evaluate("%\"Cafe\u0301\"", fixture) == "stored value");
  }

  TEST_CASE("FormatExpression - renders empty and hex-escaped custom keys with decoded literal bytes")
  {
    auto present =
      TrackFixture{TrackSpec{.customPairs = {{"", "empty-key-value"}, {"Side\u008DB", "control-key-value"}}}};
    auto absent = TrackFixture{TrackSpec{.customPairs = {{"SideB", "other-value"}}}};
    constexpr auto kExpression = std::string_view{R"(%[""] + "\x00\x8D" + %"Side\x8dB")"};
    auto const literal = std::string{"\0\u008D", 3};

    CHECK(evaluate(kExpression, present) == "empty-key-value" + literal + "control-key-value");
    CHECK(evaluate(kExpression, absent) == literal);
  }

  TEST_CASE("FormatExpression - marks dictionary-backed plans for binding")
  {
    auto const artist = compileFormatOk(parseOk("$artist"));
    CHECK(artist.requiresDictionary);

    auto custom = compileFormatOk(parseOk("%catalog"));
    CHECK(custom.requiresDictionary);
    CHECK(custom.dictionarySymbols == std::vector<std::string>{"catalog"});

    auto const plain = compileFormatOk(parseOk(R"($title + " " + $year)"));
    CHECK_FALSE(plain.requiresDictionary);
  }

  TEST_CASE("compileFormat returns Result without throwing")
  {
    SECTION("Valid format expression yields a plan")
    {
      auto const planRes = compileFormat(parseOk(R"($title + " " + $year)"));
      CHECK(planRes.has_value());
    }

    SECTION("Non-formattable expression yields an Error")
    {
      auto const planRes = compileFormat(parseOk("#favorite"));
      REQUIRE_FALSE(planRes.has_value());
      CHECK(planRes.error().code == Error::Code::FormatRejected);
      CHECK_FALSE(planRes.error().message.empty());
    }
  }
} // namespace ao::query::test
