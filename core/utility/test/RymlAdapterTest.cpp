// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/yaml/RymlAdapter.h>

#include "testing/TestFixtureSupport.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ryml.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace ao::test
{
  namespace
  {
    ryml::Tree parseYaml(std::string_view text)
    {
      auto state = yaml::ErrorCallbackState{};
      auto tree = ryml::Tree{yaml::callbacks()};
      REQUIRE(yaml::parseInArena(tree, text, state));
      return tree;
    }
  } // namespace

  TEST_CASE("RymlAdapter - scalar parsing is strict and non-throwing")
  {
    SECTION("integers must consume the full scalar")
    {
      auto tree = parseYaml("99px");
      std::int32_t value = 7;

      CHECK_FALSE(yaml::tryReadScalar(tree.rootref(), value));
      CHECK(value == 7);
      CHECK(yaml::asInt<int>(tree.rootref(), 7) == 7);
    }

    SECTION("integer range is checked")
    {
      auto tree = parseYaml("256");
      std::uint8_t value = 42;

      CHECK_FALSE(yaml::tryReadScalar(tree.rootref(), value));
      CHECK(value == 42);
    }

    SECTION("unsigned integers reject negative text")
    {
      auto tree = parseYaml("-1");
      std::uint32_t value = 42;

      CHECK_FALSE(yaml::tryReadScalar(tree.rootref(), value));
      CHECK(value == 42);
    }

    SECTION("booleans use canonical YAML text")
    {
      auto trueTree = parseYaml("true");
      auto falseTree = parseYaml("false");
      auto numericTree = parseYaml("1");
      bool value = false;

      REQUIRE(yaml::tryReadScalar(trueTree.rootref(), value));
      CHECK(value == true);

      REQUIRE(yaml::tryReadScalar(falseTree.rootref(), value));
      CHECK(value == false);

      value = true;
      CHECK_FALSE(yaml::tryReadScalar(numericTree.rootref(), value));
      CHECK(value == true);
    }
  }

  TEST_CASE("RymlAdapter - integer parsing accepts endpoints and preserves destinations on overflow")
  {
    SECTION("signed 32-bit bounds")
    {
      constexpr std::int32_t kSeed = 42;
      auto value = kSeed;
      REQUIRE(yaml::tryParseScalar("-2147483648", value));
      CHECK(value == std::numeric_limits<std::int32_t>::min());
      REQUIRE(yaml::tryParseScalar("2147483647", value));
      CHECK(value == std::numeric_limits<std::int32_t>::max());

      for (auto const* text : {"-2147483649", "2147483648"})
      {
        INFO(text);
        value = kSeed;
        CHECK_FALSE(yaml::tryParseScalar(text, value));
        CHECK(value == kSeed);
      }
    }

    SECTION("signed 64-bit bounds")
    {
      constexpr std::int64_t kSeed = 42;
      auto value = kSeed;
      REQUIRE(yaml::tryParseScalar("-9223372036854775808", value));
      CHECK(value == std::numeric_limits<std::int64_t>::min());
      REQUIRE(yaml::tryParseScalar("9223372036854775807", value));
      CHECK(value == std::numeric_limits<std::int64_t>::max());

      for (auto const* text : {"-9223372036854775809", "9223372036854775808"})
      {
        INFO(text);
        value = kSeed;
        CHECK_FALSE(yaml::tryParseScalar(text, value));
        CHECK(value == kSeed);
      }
    }

    SECTION("unsigned 64-bit bounds")
    {
      constexpr std::uint64_t kSeed = 42;
      auto value = kSeed;
      REQUIRE(yaml::tryParseScalar("0", value));
      CHECK(value == 0);
      REQUIRE(yaml::tryParseScalar("18446744073709551615", value));
      CHECK(value == std::numeric_limits<std::uint64_t>::max());

      value = kSeed;
      CHECK_FALSE(yaml::tryParseScalar("18446744073709551616", value));
      CHECK(value == kSeed);
    }
  }

  TEST_CASE("RymlAdapter - readBoolOr reads exact boolean text or preserves fallback")
  {
    auto trueTree = parseYaml("true");
    auto falseTree = parseYaml("false");
    CHECK(yaml::readBoolOr(trueTree.rootref(), false));
    CHECK_FALSE(yaml::readBoolOr(falseTree.rootref(), true));

    for (auto const* text : {"1", "0", "TRUE", "unknown", "null", "[true]"})
    {
      INFO(text);
      auto tree = parseYaml(text);
      CHECK_FALSE(yaml::readBoolOr(tree.rootref()));
      CHECK(yaml::readBoolOr(tree.rootref(), true));
    }

    auto tree = parseYaml("key: true");
    CHECK_FALSE(yaml::readBoolOr(tree.rootref(), false));
    CHECK(yaml::readBoolOr(tree.rootref(), true));
  }

  TEST_CASE("RymlAdapter - recoverable helpers return Result")
  {
    SECTION("readFileResult reports missing files as IoError")
    {
      auto const tempDir = TempDir{};
      auto const missing = std::filesystem::path{tempDir.path()} / "missing.yaml";

      auto res = yaml::readFileResult(missing);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::IoError);
    }

    SECTION("readFileResult rejects directories before reading")
    {
      auto const tempDir = TempDir{};
      auto const directory = std::filesystem::path{tempDir.path()} / "config.yaml";
      REQUIRE(std::filesystem::create_directory(directory));

      auto const res = yaml::readFileResult(directory);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::IoError);
    }

    SECTION("readFileResult applies its optional byte ceiling before reading")
    {
      auto const tempDir = TempDir{};
      auto const path = std::filesystem::path{tempDir.path()} / "bounded-{test}.yaml";
      std::ofstream{path, std::ios::binary} << "12345";

      auto exactRes = yaml::readFileResult(path, 5);
      REQUIRE(exactRes);
      CHECK(std::string{exactRes->begin(), exactRes->end()} == "12345");

      auto const rejectedRes = yaml::readFileResult(path, 4);
      REQUIRE_FALSE(rejectedRes);
      CHECK(rejectedRes.error().code == Error::Code::ValueTooLarge);
      CHECK(rejectedRes.error().message.ends_with("bounded-{test}.yaml' is 5 bytes; maximum allowed is 4"));

      auto const emptyPath = tempDir.path() / "empty.yaml";
      {
        auto emptyOutput = std::ofstream{emptyPath, std::ios::binary};
        REQUIRE(emptyOutput);
      }

      auto const emptyRes = yaml::readFileResult(emptyPath, 0);
      REQUIRE(emptyRes);
      CHECK(emptyRes->empty());
    }

    SECTION("scalarAs reports malformed scalars as FormatRejected")
    {
      auto tree = parseYaml("3.14px");

      auto res = yaml::scalarAs<double>(tree.rootref(), "duration");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message.contains("duration"));
    }

    SECTION("null is not accepted as a string scalar")
    {
      auto tree = parseYaml("null");
      auto res = yaml::scalarAs<std::string>(tree.rootref(), "identifier");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
    }

    SECTION("diagnostic context is bounded")
    {
      auto const bounded = yaml::boundedErrorContext(std::string(500, 'x'));
      CHECK(bounded.size() == yaml::kMaximumErrorContextBytes);
      CHECK(bounded.ends_with("..."));
    }

    SECTION("bounded diagnostic context ends between characters")
    {
      // The two bytes of U+00E9 straddle the cut that ASCII text would take.
      auto const kept = yaml::kMaximumErrorContextBytes - std::string_view{"..."}.size() - 1;
      auto const context = std::string(kept, 'x') + "\xC3\xA9" + std::string(500, 'x');

      CHECK(yaml::boundedErrorContext(context) == std::string(kept, 'x') + "...");
    }
  }

  TEST_CASE("RymlAdapter - arena parsing retains source bytes after input destruction")
  {
    auto state = yaml::ErrorCallbackState{"arena.yaml"};
    auto tree = ryml::Tree{yaml::callbacks()};
    {
      auto source = std::string{"name: preserved\n"};
      REQUIRE(yaml::parseInArena(tree, source, state));
      CHECK(tree.callbacks() == yaml::callbacks());
      source.assign(source.size(), '#');
    }

    auto const root = tree.rootref();
    CHECK(yaml::scalarView(yaml::findChild(root, "name")) == "preserved");
  }

  TEST_CASE("RymlAdapter - parse errors report the source filename and coordinates")
  {
    auto state = yaml::ErrorCallbackState{"fixture.yaml"};
    auto tree = ryml::Tree{yaml::callbacks()};
    auto const parsedRes = yaml::parseInArena(tree, "title: Tune\nroot: [,]\n", state);

    REQUIRE_FALSE(parsedRes);
    CHECK(parsedRes.error().code == Error::Code::FormatRejected);
    CHECK(parsedRes.error().message.contains("fixture.yaml:2:8: ")); // The leading comma in the sequence.
    CHECK(tree.callbacks() == yaml::callbacks());
  }

  TEST_CASE("RymlAdapter - malformed in-place parsing restores fail-fast callbacks")
  {
    constexpr auto kSource = std::string_view{"root: [unterminated"};
    auto buffer = std::vector<char>{kSource.begin(), kSource.end()};
    auto state = yaml::ErrorCallbackState{"malformed-in-place.yaml"};
    auto tree = ryml::Tree{yaml::callbacks()};
    auto const parsedRes = yaml::parseInPlace(tree, buffer, state);

    REQUIRE_FALSE(parsedRes);
    CHECK(parsedRes.error().code == Error::Code::FormatRejected);
    CHECK(parsedRes.error().message.contains("malformed-in-place.yaml"));
    CHECK(tree.callbacks() == yaml::callbacks());
  }

  TEST_CASE("RymlAdapter - unresolved alias restores fail-fast callbacks")
  {
    auto state = yaml::ErrorCallbackState{"unresolved-alias.yaml"};
    auto tree = ryml::Tree{yaml::callbacks()};
    REQUIRE(yaml::parseInArena(tree, "item: *missing\n", state));

    auto const resolvedRes = yaml::resolve(tree, state);

    REQUIRE_FALSE(resolvedRes);
    CHECK(resolvedRes.error().code == Error::Code::FormatRejected);
    CHECK(resolvedRes.error().message.contains("unresolved-alias.yaml"));
    CHECK(tree.callbacks() == yaml::callbacks());
  }

  TEST_CASE("RymlAdapter - alias resolution accepts exact copy credits and rejects one less")
  {
    auto const checkBoundary = [](std::string_view source, yaml::AliasExpansionBudget exact)
    {
      auto state = yaml::ErrorCallbackState{"alias-budget.yaml"};
      auto tree = parseYaml(source);
      REQUIRE(yaml::resolve(tree, state, exact));
      CHECK(tree.callbacks() == yaml::callbacks());

      for (auto const budget : {
             yaml::AliasExpansionBudget{.nodes = exact.nodes - 1, .scalarBytes = exact.scalarBytes},
             yaml::AliasExpansionBudget{.nodes = exact.nodes, .scalarBytes = exact.scalarBytes - 1},
           })
      {
        CAPTURE(budget.nodes, budget.scalarBytes);
        auto fresh = parseYaml(source);
        auto const res = yaml::resolve(fresh, state, budget);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::FormatRejected);
        INFO(res.error().message);
        CHECK(res.error().message.contains("alias-budget.yaml: YAML alias expansion exceeds the copy budget"));
        CHECK(fresh.callbacks() == yaml::callbacks());
      }

      return tree;
    };

    SECTION("a scalar assignment counts UTF-8 bytes without copying the source key")
    {
      auto const tree =
        checkBoundary("source-title: &title 'Caf\xC3\xA9'\ncopy: *title\n", {.nodes = 1, .scalarBytes = 5});
      auto const copy = yaml::findChild(tree.rootref(), "copy");
      REQUIRE(copy.readable());
      CHECK(yaml::scalarView(copy) == "Caf\xC3\xA9");
    }

    SECTION("references can copy scalar text to or from a key")
    {
      auto const tree =
        checkBoundary("&field artist: &name Ada\nrecord: {*name : *field}\n", {.nodes = 2, .scalarBytes = 9});
      auto const record = yaml::findChild(tree.rootref(), "record");
      REQUIRE(record.readable());
      auto const field = yaml::findChild(record, "Ada");
      REQUIRE(field.readable());
      CHECK(yaml::scalarView(field) == "artist");
    }

    SECTION("a key alias to a key anchor counts only the copied key")
    {
      auto const tree = checkBoundary("&field artist: Ada\nrecord: {*field : Mina}\n", {.nodes = 1, .scalarBytes = 6});
      auto const artist = tree.rootref()["record"]["artist"];
      REQUIRE(artist.readable());
      CHECK(yaml::scalarView(artist) == "Mina");
    }

    SECTION("a quoted merge spelling is an ordinary key with an aliased value")
    {
      auto const tree =
        checkBoundary("label: &label Evening\ncustom: {'<<': *label}\n", {.nodes = 1, .scalarBytes = 7});
      auto const value = tree.rootref()["custom"]["<<"];
      REQUIRE(value.readable());
      CHECK(yaml::scalarView(value) == "Evening");
    }

    SECTION("a sequence alias counts its copied elements")
    {
      auto const tree =
        checkBoundary("source-names: &names [Ada, Mina]\ncopy: *names\n", {.nodes = 3, .scalarBytes = 7});
      auto const copy = yaml::findChild(tree.rootref(), "copy");
      REQUIRE(copy.readable());
      REQUIRE(copy.is_seq());
      REQUIRE(copy.num_children() == 2);
      CHECK(yaml::scalarView(copy.first_child()) == "Ada");
      CHECK(yaml::scalarView(copy.first_child().next_sibling()) == "Mina");
    }

    SECTION("a map alias counts nested child nodes and their copied keys")
    {
      // The destination map, its credits sequence, and both elements are materialized.
      auto const tree = checkBoundary(
        "source-metadata: &metadata {credits: [Ada, Cello]}\ncopy: *metadata\n", {.nodes = 4, .scalarBytes = 15});
      auto const copy = yaml::findChild(tree.rootref(), "copy");
      REQUIRE(copy.readable());
      REQUIRE(copy.is_map());
      auto const credits = yaml::findChild(copy, "credits");
      REQUIRE(credits.readable());
      REQUIRE(credits.is_seq());
      REQUIRE(credits.num_children() == 2);
      CHECK(yaml::scalarView(credits.first_child()) == "Ada");
      CHECK(yaml::scalarView(credits.first_child().next_sibling()) == "Cello");
    }

    SECTION("copying a resolved collection charges its materialized contents again")
    {
      auto const tree = checkBoundary(
        "name: &name Ada\ncredit: &credit {artist: *name}\nrecord: *credit\n", {.nodes = 3, .scalarBytes = 12});
      auto const artist = tree.rootref()["record"]["artist"];
      REQUIRE(artist.readable());
      CHECK(yaml::scalarView(artist) == "Ada");
    }

    SECTION("a merge and a scalar alias spend from the same budget")
    {
      auto const tree = checkBoundary("defaults: &defaults {artist: Ada}\n"
                                      "record: {<<: *defaults}\n"
                                      "title: &title Tune\n"
                                      "copy: *title\n",
                                      {.nodes = 2, .scalarBytes = 13});
      auto const record = yaml::findChild(tree.rootref(), "record");
      REQUIRE(record.readable());
      auto const artist = yaml::findChild(record, "artist");
      REQUIRE(artist.readable());
      CHECK(yaml::scalarView(artist) == "Ada");
      auto const copy = yaml::findChild(tree.rootref(), "copy");
      REQUIRE(copy.readable());
      CHECK(yaml::scalarView(copy) == "Tune");
    }

    SECTION("a copied merge result contains data entries but not the merge directive")
    {
      auto const tree = checkBoundary("a: &a {'<<': Ada}\nb: &b {title: Tune}\n"
                                      "record: &r {<<: [*a, *b]}\ncopy: *r\n",
                                      {.nodes = 5, .scalarBytes = 28});

      for (auto const* name : {"record", "copy"})
      {
        auto const record = tree.rootref()[name];
        REQUIRE(record.num_children() == 2);
        CHECK(yaml::scalarView(record["<<"]) == "Ada");
        CHECK(yaml::scalarView(record["title"]) == "Tune");
      }
    }
  }

  TEST_CASE("RymlAdapter - an overlapping merge preserves an anchor already bound to a later alias")
  {
    auto state = yaml::ErrorCallbackState{};
    auto tree = parseYaml("defaults: &d {artist: Ada}\n"
                          "record: {artist: &name Eve, <<: *d}\nprior: *name\n");

    // The pinned resolver can detach the anchored entry here. This checks its lifetime, not merge precedence.
    REQUIRE(yaml::resolve(tree, state, yaml::AliasExpansionBudget{.nodes = 16, .scalarBytes = 256}));
    auto const prior = tree.rootref()["prior"];
    REQUIRE(prior.readable());
    CHECK(yaml::scalarView(prior) == "Eve");
  }

  TEST_CASE("RymlAdapter - a merge sequence rejects a literal scalar element")
  {
    auto state = yaml::ErrorCallbackState{};
    auto tree = parseYaml("record: {<<: [Ada]}\n");

    auto const res = yaml::resolve(tree, state, yaml::AliasExpansionBudget{.nodes = 4, .scalarBytes = 32});
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::FormatRejected);
  }

  TEST_CASE("RymlAdapter - bounded resolution rejects recursive copies before spending credits")
  {
    // The literal sibling would be copied first by an ordinary merge. With no credits,
    // reaching that copy would report budget exhaustion instead of rejecting the recursion.
    for (auto const* source :
         {"record: &record {child: *record}\n", "record: &record {title: Tune, child: {<<: *record}}\n"})
    {
      CAPTURE(source);
      auto tree = parseYaml(source);
      auto state = yaml::ErrorCallbackState{};
      auto const res = yaml::resolve(tree, state, yaml::AliasExpansionBudget{});

      REQUIRE_FALSE(res);
      INFO(res.error().message);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK_FALSE(res.error().message.contains("exceeds the copy budget"));
      CHECK(tree.callbacks() == yaml::callbacks());
    }
  }

  TEST_CASE("RymlAdapter - merges that copy nothing succeed with zero copy credits")
  {
    auto state = yaml::ErrorCallbackState{};
    constexpr auto kNoCredits = yaml::AliasExpansionBudget{};

    SECTION("an empty merge sequence consumes its directive")
    {
      auto tree = parseYaml("title: Tune\n<<: []\n");

      REQUIRE(yaml::resolve(tree, state, kNoCredits));
      REQUIRE(tree.rootref().num_children() == 1);
      auto const title = tree.rootref()["title"];
      REQUIRE(title.readable());
      CHECK(yaml::scalarView(title) == "Tune");
    }

    SECTION("a merge that skips an existing key consumes its directive")
    {
      // Identical values keep this about copy accounting, not which value wins.
      auto tree = parseYaml("defaults: &d {artist: Ada}\nrecord: {<<: *d, artist: Ada}\n");

      REQUIRE(yaml::resolve(tree, state, kNoCredits));
      auto const record = tree.rootref()["record"];
      REQUIRE(record.readable());
      REQUIRE(record.num_children() == 1);
      auto const artist = record["artist"];
      REQUIRE(artist.readable());
      CHECK(yaml::scalarView(artist) == "Ada");
    }
  }
} // namespace ao::test
