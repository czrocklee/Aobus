// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "test/TestFixtureSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include "test/query/ExecutionPlanTestSupport.h"
#include "test/query/PlanEvaluatorTestSupport.h"
#include <ao/AudioCodec.h>
#include <ao/CoreIds.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/TrackView.h>
#include <ao/library/WriteTransaction.h>
#include <ao/query/FieldIds.h>
#include <ao/query/PlanEvaluator.h>
#include <ao/query/detail/Bytecode.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string_view>
#include <type_traits>

namespace ao::query::test
{
  // A binding keeps the context's address, so it accepts only a context that
  // outlives the constructor call.
  static_assert(std::is_constructible_v<PlanBinding, ExecutionPlan const&, library::DictionaryReadContext const&>);
  static_assert(!std::is_constructible_v<PlanBinding, ExecutionPlan const&, library::DictionaryReadContext>);

  TEST_CASE("PlanEvaluator - matches work metadata equality and LIKE expressions")
  {
    auto trackWithWork = TrackFixture{TrackSpec{.work = "Symphony No. 5"}};
    // Intern the query literal even on the row whose Work value differs.
    auto trackWithOtherWork = TrackFixture{TrackSpec{.artist = "Symphony No. 5", .work = "Piano Concerto"}};
    auto const evaluator = PlanEvaluator{};

    SECTION("$work Equality")
    {
      auto const expr = parseOk("$work = 'Symphony No. 5'");
      auto const plan = compileOk(expr);
      REQUIRE(trackWithOtherWork.dictionary().findId("Symphony No. 5"));
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, trackWithWork.view(), trackWithWork.dictionary()));
      CHECK_FALSE(
        matchesFullPlanWithDictionary(evaluator, plan, trackWithOtherWork.view(), trackWithOtherWork.dictionary()));
    }

    SECTION("$w Equality (shorthand)")
    {
      auto const expr = parseOk("$w = 'Symphony No. 5'");
      auto const plan = compileOk(expr);
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, trackWithWork.view(), trackWithWork.dictionary()) == true);
    }

    SECTION("$work LIKE")
    {
      auto const expr = parseOk("$work ~ Symphony");
      auto const plan = compileOk(expr);
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, trackWithWork.view(), trackWithWork.dictionary()));
      CHECK_FALSE(
        matchesFullPlanWithDictionary(evaluator, plan, trackWithOtherWork.view(), trackWithOtherWork.dictionary()));
    }
  }

  TEST_CASE("PlanEvaluator - matches movement metadata equality existence and LIKE expressions")
  {
    auto trackWithMovement = TrackFixture{TrackSpec{.movement = "Finale", .movementNumber = 4, .movementTotal = 4}};
    // The name resolves in this dictionary but is not the stored Movement.
    auto trackWithOtherMovement = TrackFixture{TrackSpec{.artist = "Finale", .movement = "Adagio"}};

    auto const evaluator = PlanEvaluator{};

    SECTION("$movement Equality")
    {
      auto const expr = parseOk("$movement = Finale");
      auto const plan = compileOk(expr);
      REQUIRE(trackWithOtherMovement.dictionary().findId("Finale"));
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, trackWithMovement.view(), trackWithMovement.dictionary()));
      CHECK_FALSE(matchesFullPlanWithDictionary(
        evaluator, plan, trackWithOtherMovement.view(), trackWithOtherMovement.dictionary()));
    }

    SECTION("$m LIKE")
    {
      auto const expr = parseOk("$m ~ Fin");
      auto const plan = compileOk(expr);
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, trackWithMovement.view(), trackWithMovement.dictionary()) ==
            true);
    }

    SECTION("Movement number existence")
    {
      auto const expr = parseOk("$movementNumber? and $movementTotal?");
      auto const plan = compileOk(expr);
      CHECK(evaluator.matchesFullPlan(plan, trackWithMovement.view()) == true);
      CHECK(evaluator.matchesFullPlan(plan, trackWithOtherMovement.view()) == false);
    }
  }

  TEST_CASE("PlanEvaluator - matches composer metadata equality and LIKE expressions")
  {
    auto trackWithComposer = TrackFixture{TrackSpec{.composer = "Beethoven"}};
    auto const evaluator = PlanEvaluator{};

    SECTION("$composer Equality")
    {
      auto const expr = parseOk("$composer = Beethoven");
      auto const plan = compileOk(expr);
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, trackWithComposer.view(), trackWithComposer.dictionary()) ==
            true);
    }

    SECTION("$composer LIKE")
    {
      auto const expr = parseOk("$composer ~ Beet");
      auto const plan = compileOk(expr);
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, trackWithComposer.view(), trackWithComposer.dictionary()) ==
            true);
    }
  }

  TEST_CASE("PlanEvaluator - matches dictionary text with Unicode caseless substring keys")
  {
    auto spec = TrackSpec{};
    spec.artist = "Die Ärzte";
    auto track = TestTrack{spec};
    auto const evaluator = PlanEvaluator{};

    auto const matchingPlan = compileOk(parseOk(R"($artist ~ "DIE ÄRZTE")"));
    auto const accentDistinctPlan = compileOk(parseOk(R"($artist ~ "ARZTE")"));

    CHECK(matchesFullPlanWithDictionary(evaluator, matchingPlan, track.view(), track.dictionary()));
    CHECK_FALSE(matchesFullPlanWithDictionary(evaluator, accentDistinctPlan, track.view(), track.dictionary()));
  }

  TEST_CASE("PlanEvaluator - matches custom text with Unicode caseless substring keys")
  {
    auto spec = TrackSpec{};
    spec.customPairs.emplace_back("Location", "Große Straße");
    auto track = TestTrack{spec};
    auto const plan = compileOk(parseOk(R"(%Location ~ "GROSSE STRASSE")"));

    CHECK(matchesFullPlanWithDictionary(PlanEvaluator{}, plan, track.view(), track.dictionary()));
  }

  TEST_CASE("PlanEvaluator - a reused binding evaluates each track's dictionary string predicates")
  {
    auto dictionaryFixture = DictionaryFixture{};
    auto transaction = dictionaryFixture.writeTransaction();
    auto const bachId = ao::test::requireValue(physicalDictionary(transaction).intern("Johann Sebastian Bach"));
    auto const mozartId = ao::test::requireValue(physicalDictionary(transaction).intern("Wolfgang Amadeus Mozart"));
    REQUIRE(transaction.commit());
    auto const& dictionary = dictionaryFixture.dictionary();

    auto const evaluator = PlanEvaluator{};

    auto matchingHotData = makeHotOnlyTrack(bachId);
    auto const matchingTrack = library::TrackView{matchingHotData, std::span<std::byte const>{}};
    auto nonMatchingHotData = makeHotOnlyTrack(mozartId);
    auto const nonMatchingTrack = library::TrackView{nonMatchingHotData, std::span<std::byte const>{}};
    auto missingArtistHotData = makeHotOnlyTrack();
    auto const missingArtistTrack = library::TrackView{missingArtistHotData, std::span<std::byte const>{}};

    auto const dictionaryContext = library::DictionaryReadContext{dictionary};

    struct PredicateCase final
    {
      std::string_view expression;
      bool missingArtistMatches;
    };

    auto const cases = std::array{
      PredicateCase{.expression = R"($artist ~ "Bach")", .missingArtistMatches = false},
      PredicateCase{.expression = R"($artist < "K")", .missingArtistMatches = true},
      PredicateCase{.expression = R"($artist in ["Johann Sebastian Bach", "George Frideric Handel"])",
                    .missingArtistMatches = false},
    };

    SECTION("An absent artist matches the empty substring")
    {
      auto const plan = compileOk(parseOk("$artist ~ ''"));
      auto const binding = PlanBinding{plan, dictionaryContext};
      CHECK(evaluator.matchesFullPlan(binding, missingArtistTrack));
      CHECK_FALSE(evaluator.matchesFullPlan(compileOk(parseOk("$artist?")), missingArtistTrack));
    }

    for (auto const& testCase : cases)
    {
      DYNAMIC_SECTION(testCase.expression)
      {
        auto const plan = compileOk(parseOk(testCase.expression));
        auto const binding = PlanBinding{plan, dictionaryContext};

        CHECK(evaluator.matchesFullPlan(binding, matchingTrack) == true);
        CHECK(evaluator.matchesFullPlan(binding, nonMatchingTrack) == false);
        CHECK(evaluator.matchesFullPlan(binding, missingArtistTrack) == testCase.missingArtistMatches);
      }
    }
  }

  TEST_CASE("PlanEvaluator - matches dictionary-backed metadata and property fields")
  {
    auto spec = TrackSpec{};
    spec.codec = AudioCodec::Flac;
    spec.trackNumber = 3;
    spec.trackTotal = 12;
    spec.discNumber = 1;
    spec.discTotal = 2;
    spec.coverArtId = ResourceId{99};
    spec.album = "Test Album";
    spec.genre = "Test Genre";
    spec.albumArtist = "Test Album Artist";
    spec.credits = {{.name = "Test Conductor", .kind = CreditKind::Conductor},
                    {.name = "Test Ensemble", .kind = CreditKind::Ensemble},
                    {.name = "Test Soloist", .kind = CreditKind::Soloist}};
    auto track = TestTrack{spec};

    auto const& dictionary = track.dictionary();
    auto const evaluator = PlanEvaluator{};

    SECTION("Album")
    {
      auto const plan = compileOk(parseOk("$album = 'Test Album'"));
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, track.view(), dictionary) == true);

      auto const planLike = compileOk(parseOk("$album ~ 'Test'"));
      CHECK(matchesFullPlanWithDictionary(evaluator, planLike, track.view(), dictionary) == true);
    }

    SECTION("Genre")
    {
      auto const plan = compileOk(parseOk("$genre = 'Test Genre'"));
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, track.view(), dictionary) == true);

      auto const planLike = compileOk(parseOk("$genre ~ 'Genre'"));
      CHECK(matchesFullPlanWithDictionary(evaluator, planLike, track.view(), dictionary) == true);
    }

    SECTION("AlbumArtist")
    {
      auto const plan = compileOk(parseOk("$albumArtist = 'Test Album Artist'"));
      CHECK(matchesFullPlanWithDictionary(evaluator, plan, track.view(), dictionary) == true);

      auto const planLike = compileOk(parseOk("$albumArtist ~ 'Album Artist'"));
      CHECK(matchesFullPlanWithDictionary(evaluator, planLike, track.view(), dictionary) == true);
    }

    SECTION("Classical role fields")
    {
      CHECK(matchesFullPlanWithDictionary(
        evaluator, compileOk(parseOk("$conductor = 'Test Conductor'")), track.view(), dictionary));
      CHECK(matchesFullPlanWithDictionary(
        evaluator, compileOk(parseOk("$ensemble ~ 'Ensemble'")), track.view(), dictionary));
      CHECK(matchesFullPlanWithDictionary(
        evaluator, compileOk(parseOk("$soloist = 'Test Soloist'")), track.view(), dictionary));
    }

    SECTION("Uri")
    {
      auto plan = ExecutionPlan{};
      plan.stringConstants.emplace_back("path/to/track.flac");
      plan.instructions.push_back(
        {.op = OpCode::LoadField, .field = static_cast<std::uint8_t>(Field::Uri), .operand = 0});
      plan.instructions.push_back({.op = OpCode::LoadConstant, .operand = 1, .constValue = 0});
      plan.instructions.push_back({.op = OpCode::Eq, .field = static_cast<std::uint8_t>(Field::Uri), .operand = 1});
      CHECK(evaluator.matchesFullPlan(plan, track.view()) == true);
    }

    SECTION("Channels")
    {
      auto const plan = compileOk(parseOk("@channels = 2"));
      CHECK(evaluator.matchesFullPlan(plan, track.view()) == true);
    }

    SECTION("BitDepth")
    {
      auto const plan = compileOk(parseOk("@bitDepth = 16"));
      CHECK(evaluator.matchesFullPlan(plan, track.view()) == true);
    }

    SECTION("Codec")
    {
      auto const plan = compileOk(parseOk("@codec = FLAC"));
      CHECK(evaluator.matchesFullPlan(plan, track.view()) == true);
      CHECK(evaluator.matchesFullPlan(compileOk(parseOk("@codec = 1")), track.view()));
      CHECK(evaluator.matchesFullPlan(compileOk(parseOk("@codec in [MP3, 1]")), track.view()));
    }

    SECTION("Numeric Metadata Fields")
    {
      CHECK(evaluator.matchesFullPlan(compileOk(parseOk("$trackNumber = 3")), track.view()) == true);
      CHECK(evaluator.matchesFullPlan(compileOk(parseOk("$trackTotal = 12")), track.view()) == true);
      CHECK(evaluator.matchesFullPlan(compileOk(parseOk("$discNumber = 1")), track.view()) == true);
      CHECK(evaluator.matchesFullPlan(compileOk(parseOk("$discTotal = 2")), track.view()) == true);
    }

    SECTION("CoverArtId")
    {
      auto plan = ExecutionPlan{};
      plan.instructions.push_back(
        {.op = OpCode::LoadField, .field = static_cast<std::uint8_t>(Field::CoverArtId), .operand = 0});
      plan.instructions.push_back({.op = OpCode::LoadConstant, .operand = 1, .constValue = 99});
      plan.instructions.push_back(
        {.op = OpCode::Eq, .field = static_cast<std::uint8_t>(Field::CoverArtId), .operand = 1});
      CHECK(evaluator.matchesFullPlan(plan, track.view()) == true);
    }

    SECTION("TagCount")
    {
      auto plan = ExecutionPlan{};
      plan.instructions.push_back(
        {.op = OpCode::LoadField, .field = static_cast<std::uint8_t>(Field::TagCount), .operand = 0});
      plan.instructions.push_back({.op = OpCode::LoadConstant, .operand = 1, .constValue = 0});
      plan.instructions.push_back(
        {.op = OpCode::Eq, .field = static_cast<std::uint8_t>(Field::TagCount), .operand = 1});
      CHECK(evaluator.matchesFullPlan(plan, track.view()) == true);
    }

    SECTION("Custom Metadata")
    {
      auto spec2 = TrackSpec{};
      spec2.customPairs.emplace_back("customName", "customValue");
      auto track2 = TestTrack{spec2};

      auto const plan = compileOk(parseOk("%customName = 'customValue'"));
      CHECK(matchesFullPlanWithDictionary(PlanEvaluator{}, plan, track2.view(), track2.dictionary()) == true);

      auto planManual = ExecutionPlan{};
      planManual.instructions.push_back(
        {.op = OpCode::LoadField, .field = static_cast<std::uint8_t>(Field::Custom), .operand = 0, .constValue = 0});
      planManual.stringConstants.emplace_back("");
      planManual.instructions.push_back({.op = OpCode::LoadConstant, .operand = 1, .constValue = 0});
      planManual.instructions.push_back(
        {.op = OpCode::Eq, .field = static_cast<std::uint8_t>(Field::Custom), .operand = 1, .constValue = 0});
      // Bytecode without a bound custom-key symbol represents an unresolved key.
      CHECK_FALSE(PlanEvaluator{}.matchesFullPlan(planManual, track2.view()));
    }
  }

  TEST_CASE("PlanEvaluator - compares dictionary fields lexicographically by text")
  {
    auto dictionaryFixture = DictionaryFixture{};
    auto transaction = dictionaryFixture.writeTransaction();
    auto const zappaId = ao::test::requireValue(physicalDictionary(transaction).intern("Zappa"));
    auto const adeleId = ao::test::requireValue(physicalDictionary(transaction).intern("Adele"));
    auto const mozartId = ao::test::requireValue(physicalDictionary(transaction).intern("Mozart"));
    auto const kinksId = ao::test::requireValue(physicalDictionary(transaction).intern("Kinks"));
    REQUIRE(transaction.commit());
    auto const& dictionary = dictionaryFixture.dictionary();

    auto evaluator = PlanEvaluator{};
    auto const evaluate = [&](ExecutionPlan const& plan, library::TrackView const& track)
    { return matchesFullPlanWithDictionary(evaluator, plan, track, dictionary); };

    auto adeleData = makeHotOnlyTrack(adeleId);
    auto const adele = library::TrackView{adeleData, std::span<std::byte const>{}};
    auto mozartData = makeHotOnlyTrack(mozartId);
    auto const mozart = library::TrackView{mozartData, std::span<std::byte const>{}};
    auto zappaData = makeHotOnlyTrack(zappaId);
    auto const zappa = library::TrackView{zappaData, std::span<std::byte const>{}};
    auto kinksData = makeHotOnlyTrack(kinksId);
    auto const kinks = library::TrackView{kinksData, std::span<std::byte const>{}};

    SECTION("RangeMatchesByText")
    {
      auto const plan = compileOk(parseOk("$artist in Adele..Mozart"));
      CHECK(evaluate(plan, adele));
      CHECK(evaluate(plan, kinks));
      CHECK(evaluate(plan, mozart));
      CHECK_FALSE(evaluate(plan, zappa));
    }

    SECTION("GreaterThanComparesByText")
    {
      auto const plan = compileOk(parseOk("$artist > Mozart"));
      CHECK(evaluate(plan, zappa));
      CHECK_FALSE(evaluate(plan, adele));
      CHECK_FALSE(evaluate(plan, mozart));
    }

    SECTION("LessThanComparesByText")
    {
      auto const plan = compileOk(parseOk("$artist < Mozart"));
      CHECK(evaluate(plan, adele));
      CHECK(evaluate(plan, kinks));
      CHECK_FALSE(evaluate(plan, mozart));
      CHECK_FALSE(evaluate(plan, zappa));
    }

    SECTION("LessOrEqualComparesByText")
    {
      auto const plan = compileOk(parseOk("$artist <= Mozart"));
      CHECK(evaluate(plan, adele));
      CHECK(evaluate(plan, mozart));
      CHECK_FALSE(evaluate(plan, zappa));
    }

    SECTION("GreaterOrEqualComparesByText")
    {
      auto const plan = compileOk(parseOk("$artist >= Mozart"));
      CHECK(evaluate(plan, mozart));
      CHECK(evaluate(plan, zappa));
      CHECK_FALSE(evaluate(plan, adele));
    }

    SECTION("Orders two fields by text rather than dictionary id")
    {
      REQUIRE(zappaId.raw() < adeleId.raw());
      auto data = makeHotOnlyTrack(zappaId, adeleId);
      auto const track = library::TrackView{data, std::span<std::byte const>{}};

      CHECK(evaluate(compileOk(parseOk("$artist > $album")), track));
      CHECK_FALSE(evaluate(compileOk(parseOk("$artist < $album")), track));
      CHECK_FALSE(evaluate(compileOk(parseOk("$artist <= $album")), track));
      CHECK(evaluate(compileOk(parseOk("$artist >= $album")), track));
    }

    SECTION("NotEqualStillComparesById")
    {
      auto const plan = compileOk(parseOk("$artist != Mozart"));
      CHECK(evaluate(plan, adele));
      CHECK(evaluate(plan, zappa));
      CHECK_FALSE(evaluate(plan, mozart));
    }

    SECTION("ResolvesPerFieldNotJustArtist")
    {
      auto rockData = makeHotOnlyTrack(kInvalidDictionaryId, kInvalidDictionaryId, zappaId);
      auto const rock = library::TrackView{rockData, std::span<std::byte const>{}};
      auto jazzData = makeHotOnlyTrack(kInvalidDictionaryId, kInvalidDictionaryId, adeleId);
      auto const jazz = library::TrackView{jazzData, std::span<std::byte const>{}};

      auto const plan = compileOk(parseOk("$genre > Mozart"));
      CHECK(evaluate(plan, rock));
      CHECK_FALSE(evaluate(plan, jazz));
    }
  }

  TEST_CASE("PlanEvaluator - dictionary field equality retains missing id semantics")
  {
    auto bothMissing = TrackFixture{TrackSpec{.artist = "", .album = ""}};
    auto oneMissing = TrackFixture{TrackSpec{.artist = "Bach", .album = ""}};
    auto const evaluator = PlanEvaluator{};
    auto const equal = compileOk(parseOk("$artist = $album"));
    auto const notEqual = compileOk(parseOk("$artist != $album"));

    CHECK(matchesFullPlanWithDictionary(evaluator, equal, bothMissing.view(), bothMissing.dictionary()));
    CHECK_FALSE(matchesFullPlanWithDictionary(evaluator, notEqual, bothMissing.view(), bothMissing.dictionary()));
    CHECK_FALSE(matchesFullPlanWithDictionary(evaluator, equal, oneMissing.view(), oneMissing.dictionary()));
    CHECK(matchesFullPlanWithDictionary(evaluator, notEqual, oneMissing.view(), oneMissing.dictionary()));
  }

  TEST_CASE("PlanEvaluator - matches partial LIKE patterns on dictionary-backed fields")
  {
    auto const spec = TrackSpec{.artist = "Johann Sebastian Bach"};
    auto track = TrackFixture{spec};
    auto const evaluator = PlanEvaluator{};

    auto const plan = compileOk(parseOk("$artist ~ 'Bach'"));

    CHECK(matchesFullPlanWithDictionary(evaluator, plan, track.view(), track.dictionary()) == true);
  }

  TEST_CASE("PlanEvaluator - unresolved dictionary literals have explicit missing semantics")
  {
    auto track = TrackFixture{};
    auto const evaluator = PlanEvaluator{};

    auto const equalPlan = compileOk(parseOk("$artist = 'never interned'"));
    auto const notEqualPlan = compileOk(parseOk("$artist != 'never interned'"));
    CHECK_FALSE(matchesFullPlanWithDictionary(evaluator, equalPlan, track.view(), track.dictionary()));
    CHECK(matchesFullPlanWithDictionary(evaluator, notEqualPlan, track.view(), track.dictionary()));
  }

  TEST_CASE("PlanEvaluator - distinguishes missing custom values from empty text in literal predicates")
  {
    // The artist interns the key without giving this track a custom value for it.
    auto track = TrackFixture{TrackSpec{.artist = "future", .customPairs = {{"empty", ""}}}};
    auto const& dictionary = track.dictionary();
    REQUIRE_FALSE(dictionary.findId("missing"));
    REQUIRE(dictionary.findId("future"));

    auto const evaluator = PlanEvaluator{};
    auto const matches = [&](std::string_view expression)
    {
      auto const plan = compileOk(parseOk(expression));
      return matchesFullPlanWithDictionary(evaluator, plan, track.view(), dictionary);
    };

    struct Case final
    {
      std::string_view key;
      bool present;
    };
    auto const cases = std::array{
      Case{.key = "missing", .present = false},
      Case{.key = "future", .present = false},
      Case{.key = "empty", .present = true},
    };

    for (auto const& [key, present] : cases)
    {
      CAPTURE(key);
      CHECK(matches(std::format("%{} = ''", key)) == present);
      CHECK(matches(std::format("'' = %{}", key)) == present);
      CHECK(matches(std::format("%{} != ''", key)) == !present);
      CHECK(matches(std::format("%{} <= ''", key)) == present);
      CHECK(matches(std::format("'' >= %{}", key)) == present);
      CHECK(matches(std::format("%{} in ['', 'other']", key)) == present);
      CHECK(matches(std::format("%{} ~ ''", key)) == present);
    }
  }

  TEST_CASE("PlanEvaluator - dictionary literal binding does not leak into later field comparisons")
  {
    auto dictionaryFixture = DictionaryFixture{};
    auto transaction = dictionaryFixture.writeTransaction();
    auto const firstId = ao::test::requireValue(physicalDictionary(transaction).intern("first"));
    auto const secondId = ao::test::requireValue(physicalDictionary(transaction).intern("second"));
    REQUIRE(transaction.commit());

    auto data = makeHotOnlyTrack(firstId, secondId, secondId);
    auto const track = library::TrackView{data, std::span<std::byte const>{}};
    auto const plan = compileOk(parseOk("$artist = 'first' and $album = $genre"));

    CHECK(matchesFullPlanWithDictionary(PlanEvaluator{}, plan, track, dictionaryFixture.dictionary()));
  }
} // namespace ao::query::test
