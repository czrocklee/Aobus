// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/Error.h>
#include <ao/utility/StrongType.h>
#include <ao/utility/Uuid.h>
#include <ao/yaml/RymlAdapter.h>
#include <ao/yaml/Serialization.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ryml.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::test
{
  namespace
  {
    template<typename T>
    concept WritableScalar = requires(ryml::NodeRef node, T const& value) { yaml::writeScalar(node, value); };

    static_assert(!WritableScalar<char const*>);

    struct YamlStringIdTag final
    {};

    using YamlStringId = utility::StrongType<std::string, YamlStringIdTag>;

    ryml::Tree parseYaml(std::string_view text)
    {
      auto state = yaml::ErrorCallbackState{};
      auto tree = ryml::Tree{yaml::callbacks()};
      REQUIRE(yaml::parseInArena(tree, text, state));
      return tree;
    }
  } // namespace

  TEST_CASE("YamlSerialization - node-shape and map-key validation is explicit")
  {
    constexpr auto kAllowed = std::to_array<std::string_view>({"known"});

    SECTION("required node kinds are checked")
    {
      auto scalar = parseYaml("value");
      auto sequence = parseYaml("[one, two]");

      CHECK_FALSE(yaml::requireMap(scalar.rootref(), "root"));
      CHECK_FALSE(yaml::requireSequence(scalar.rootref(), "root"));
      CHECK(yaml::requireSequence(sequence.rootref(), "root"));
    }

    SECTION("unknown keys follow the caller policy")
    {
      auto tree = parseYaml("known: 1\nfuture: 2\n");
      auto rejectedRes = yaml::validateMapKeys(tree.rootref(), kAllowed, "root");
      auto allowedRes = yaml::validateMapKeys(tree.rootref(), kAllowed, "root", yaml::UnknownKeyPolicy::Allow);

      REQUIRE_FALSE(rejectedRes);
      CHECK(rejectedRes.error().message.contains("future"));
      CHECK(allowedRes);
    }

    SECTION("duplicate keys are rejected under both unknown-key policies")
    {
      auto tree = parseYaml("known: 1\nknown: 2\n");
      auto rejectedRes = yaml::validateMapKeys(tree.rootref(), kAllowed, "root");
      auto allowedRes = yaml::validateMapKeys(tree.rootref(), kAllowed, "root", yaml::UnknownKeyPolicy::Allow);

      REQUIRE_FALSE(rejectedRes);
      REQUIRE_FALSE(allowedRes);
      CHECK(rejectedRes.error().message.contains("more than once"));
    }
  }

  TEST_CASE("YamlSerialization - MapReader preserves explicit field policy")
  {
    constexpr auto kKeys = std::to_array<std::string_view>({"count", "name"});

    SECTION("required and present optional scalars are assigned")
    {
      auto tree = parseYaml("count: 7\nname: updated\nfuture: retained\n");
      std::int32_t count = 0;
      auto name = std::string{"seed"};
      auto reader = yaml::MapReader{tree.rootref(), kKeys, "state", yaml::UnknownKeyPolicy::Allow};
      reader.requiredScalar("count", count).optionalScalar("name", name);

      auto readCountRes = std::move(reader).finish(count);
      REQUIRE(readCountRes);
      CHECK(*readCountRes == 7);
      CHECK(name == "updated");
    }

    SECTION("missing optional scalars preserve the seed")
    {
      auto tree = parseYaml("count: 7\n");
      std::int32_t count = 0;
      auto name = std::string{"seed"};
      auto reader = yaml::MapReader{tree.rootref(), kKeys, "state"};
      reader.requiredScalar("count", count).optionalScalar("name", name);

      REQUIRE(reader.result());
      CHECK(count == 7);
      CHECK(name == "seed");
    }

    SECTION("present null optional strings are malformed and preserve the seed")
    {
      auto tree = parseYaml("name:\n");
      auto name = std::string{"seed"};
      auto reader = yaml::MapReader{tree.rootref(), kKeys, "state"};
      reader.optionalScalar("name", name);

      REQUIRE_FALSE(reader.result());
      CHECK(reader.result().error().code == Error::Code::FormatRejected);
      CHECK(reader.result().error().message.contains("state.name"));
      CHECK(name == "seed");
    }

    SECTION("the first malformed field is retained with context")
    {
      auto tree = parseYaml("count: invalid\nname: updated\n");
      std::int32_t count = 0;
      auto name = std::string{"seed"};
      auto reader = yaml::MapReader{tree.rootref(), kKeys, "state"};
      reader.requiredScalar("count", count).optionalScalar("name", name);

      REQUIRE_FALSE(reader.result());
      CHECK(reader.result().error().message.contains("state.count"));
      CHECK(name == "seed");
    }

    SECTION("nested values and sequences use the same first-failure policy")
    {
      constexpr auto kNestedKeys = std::to_array<std::string_view>({"nested", "values"});
      auto tree = parseYaml("nested: 9\nvalues: [1, 2, 3]\n");
      std::int32_t nested = 0;
      auto values = std::vector<std::int32_t>{};
      auto reader = yaml::MapReader{tree.rootref(), kNestedKeys, "state"};
      reader
        .requiredValue("nested",
                       nested,
                       [](ryml::ConstNodeRef child, std::string_view context)
                       { return yaml::scalarAs<std::int32_t>(child, context); })
        .requiredScalarSequence("values", values);

      auto readRes = std::move(reader).finish(std::pair<std::int32_t, std::vector<std::int32_t>>{nested, values});
      REQUIRE(readRes);
      CHECK(readRes->first == 9);
      CHECK((readRes->second == std::vector<std::int32_t>{1, 2, 3}));
    }

    SECTION("strong scalar fields reconstruct their semantic type and preserve missing seeds")
    {
      constexpr auto kStrongKeys = std::to_array<std::string_view>({"required", "optional"});
      auto tree = parseYaml("required: decoded\n");
      auto required = YamlStringId{"seed-required"};
      auto optional = YamlStringId{"seed-optional"};
      auto reader = yaml::MapReader{tree.rootref(), kStrongKeys, "state"};
      reader.requiredScalar("required", required).optionalScalar("optional", optional);

      REQUIRE(reader.result());
      CHECK(required == "decoded");
      CHECK(optional == "seed-optional");
    }
  }

  TEST_CASE("YamlSerialization - sequence helpers preserve index context")
  {
    auto tree = parseYaml("[1, invalid, 3]");
    auto readRes = yaml::readScalarSequence<std::int32_t>(tree.rootref(), "values");

    REQUIRE_FALSE(readRes);
    CHECK(readRes.error().code == Error::Code::FormatRejected);
    CHECK(readRes.error().message.contains("values.1"));
  }

  TEST_CASE("YamlSerialization - UUID scalars require hyphenated hexadecimal text")
  {
    auto tree = parseYaml("{id: 123E4567-E89B-12D3-A456-426614174000, short: 123e4567, nested: [1]}");
    auto const root = tree.rootref();

    auto const idRes = yaml::uuidScalar(root["id"], "state.id");
    REQUIRE(idRes);
    CHECK(utility::formatUuid(*idRes) == "123e4567-e89b-12d3-a456-426614174000");

    auto const shortRes = yaml::uuidScalar(root["short"], "state.short");
    REQUIRE_FALSE(shortRes);
    CHECK(shortRes.error().code == Error::Code::FormatRejected);
    CHECK(shortRes.error().message == "state.short must be a UUID");

    auto const nestedRes = yaml::uuidScalar(root["nested"], "state.nested");
    REQUIRE_FALSE(nestedRes);
    CHECK(nestedRes.error().code == Error::Code::FormatRejected);
  }

  TEST_CASE("YamlSerialization - field context is bounded")
  {
    auto const field = yaml::fieldContext(std::string(500, 'x'), std::string(500, 'y'));
    CHECK(field.size() == yaml::kMaximumErrorContextBytes);
    CHECK(field.ends_with("..."));

    // The two bytes of U+00E9 straddle the cut that ASCII text would take.
    auto const kept = yaml::kMaximumErrorContextBytes - std::string_view{"..."}.size() - 1;
    auto const context = std::string(kept - 1, 'x');
    CHECK(yaml::fieldContext(context, "\xC3\xA9" + std::string(500, 'y')) == context + "....");

    auto const exact = std::string(yaml::kMaximumErrorContextBytes - 2, 'x');
    CHECK(yaml::fieldContext(exact, "y") == exact + ".y");
  }

  TEST_CASE("YamlSerialization - scalar writers own and quote text")
  {
    SECTION("writeScalar copies transient text into the tree arena")
    {
      auto tree = ryml::Tree{yaml::callbacks()};

      {
        auto const transient = std::string{"owned after scope"};
        yaml::writeScalar(tree.rootref(), transient);
      }

      CHECK(ryml::emitrs_yaml<std::string>(tree).contains("owned after scope"));
    }

    SECTION("a string literal is text, not a pointer converted to true")
    {
      auto tree = ryml::Tree{yaml::callbacks()};
      yaml::writeScalar(tree.rootref(), "false");
      auto parsed = parseYaml(ryml::emitrs_yaml<std::string>(tree));
      CHECK(parsed.rootref().is_val_quoted());
      CHECK(yaml::scalarView(parsed.rootref()) == "false");
    }

    SECTION("character arrays use their extent rather than scanning for a terminator")
    {
      auto const checkExtent = [](auto& text, std::string_view expected)
      {
        CAPTURE(expected);
        auto tree = ryml::Tree{yaml::callbacks()};
        yaml::writeScalar(tree.rootref(), text);
        CHECK(yaml::scalarView(tree.rootref()) == expected);
      };

      // Keep C arrays to exercise overload resolution without decaying to a pointer or losing qualifiers.
      // NOLINTNEXTLINE(aobus-modernize-local-initialization-style,modernize-avoid-c-arrays)
      char mutableText[]{'a', '\0', 'b'};
      // NOLINTNEXTLINE(aobus-modernize-local-initialization-style,modernize-avoid-c-arrays)
      constexpr char kConstText[]{'c', '\0', 'd'};
      // The first NUL is payload; the second is the terminator.
      // NOLINTNEXTLINE(aobus-modernize-local-initialization-style,modernize-avoid-c-arrays)
      constexpr char kTrailingText[]{'a', '\0', '\0'};
      checkExtent(mutableText, std::string_view{"a\0b", 3});
      checkExtent(kConstText, std::string_view{"c\0d", 3});
      checkExtent(kTrailingText, std::string_view{"a\0", 2});
    }

    SECTION("an empty literal round trips as an empty string rather than null")
    {
      auto tree = ryml::Tree{yaml::callbacks()};
      yaml::writeScalar(tree.rootref(), "");
      auto parsed = parseYaml(ryml::emitrs_yaml<std::string>(tree));
      auto const readRes = yaml::scalarAs<std::string_view>(parsed.rootref(), "empty string");

      REQUIRE(readRes);
      CHECK(readRes->empty());
    }

    SECTION("text replaces a parsed block scalar with a double-quoted string")
    {
      auto tree = parseYaml("|-\n  original\n");
      yaml::writeScalar(tree.rootref(), "null");
      auto const encoded = ryml::emitrs_yaml<std::string>(tree);
      CHECK(encoded.starts_with(R"("null")"));

      auto parsed = parseYaml(encoded);
      auto const readRes = yaml::scalarAs<std::string_view>(parsed.rootref(), "replacement");
      REQUIRE(readRes);
      CHECK(*readRes == "null");
    }

    SECTION("writeScalar preserves strings that resemble YAML scalar types")
    {
      for (auto const value : {std::string_view{"null"}, std::string_view{"true"}, std::string_view{"42"}})
      {
        CAPTURE(value);
        auto tree = ryml::Tree{yaml::callbacks()};
        yaml::writeScalar(tree.rootref(), value);
        REQUIRE(tree.rootref().is_val_quoted());

        auto parsed = parseYaml(ryml::emitrs_yaml<std::string>(tree));
        auto const readRes = yaml::scalarAs<std::string>(parsed.rootref(), "string value");

        REQUIRE(readRes);
        CHECK(*readRes == value);
      }
    }
  }

  TEST_CASE("YamlSerialization - emitted YAML escapes NUL bytes without changing scalar text")
  {
    auto tree = ryml::Tree{yaml::callbacks()};

    SECTION("a standalone scalar consists of one NUL byte")
    {
      constexpr auto kPayload = std::string_view{"\0", 1};
      yaml::writeScalar(tree.rootref(), "\0");
      auto const encoded = ryml::emitrs_yaml<std::string>(tree);
      CHECK_FALSE(encoded.contains('\0'));

      auto parsed = parseYaml(encoded);
      auto const readRes = yaml::scalarAs<std::string_view>(parsed.rootref(), "standalone NUL");
      REQUIRE(readRes);
      CHECK(readRes->size() == kPayload.size());
      CHECK(*readRes == kPayload);
    }

    SECTION("map values distinguish embedded NUL from literal backslash-zero")
    {
      constexpr auto kEmbedded = std::string_view{"a\0b", 3};
      constexpr auto kLiteral = std::string_view{"a\\0b"};
      auto writer = yaml::MapWriter{tree.rootref()};
      writer.scalar("embedded", "a\0b").scalar("literal", "a\\0b");
      auto const writeRes = std::move(writer).finish();
      REQUIRE(writeRes);

      auto const encoded = ryml::emitrs_yaml<std::string>(tree);
      CHECK_FALSE(encoded.contains('\0'));

      auto parsed = parseYaml(encoded);
      auto const embeddedRes = yaml::requireScalar<std::string_view>(parsed.rootref(), "embedded", "map");
      auto const literalRes = yaml::requireScalar<std::string_view>(parsed.rootref(), "literal", "map");
      REQUIRE(embeddedRes);
      REQUIRE(literalRes);
      CHECK(embeddedRes->size() == kEmbedded.size());
      CHECK(*embeddedRes == kEmbedded);
      CHECK(literalRes->size() == kLiteral.size());
      CHECK(*literalRes == kLiteral);
    }
  }

  TEST_CASE("YamlSerialization - emitting NUL in non-double-quoted values preserves aliases and the source tree")
  {
    constexpr auto kPayload = std::string_view{"top\nline\0last", 13};
    auto tree = parseYaml("literal: &text |-\n  original\nsingle: 'original'\nplain: original\nalias: *text\n");

    for (auto const field : std::to_array<std::string_view>({"literal", "single", "plain"}))
    {
      yaml::setValue(yaml::findChild(tree.rootref(), field), kPayload);
    }

    auto const literal = tree.rootref()["literal"];
    REQUIRE((literal.type().m_bits & ryml::VAL_STYLE) == ryml::VAL_LITERAL);
    REQUIRE(yaml::scalarView(literal) == kPayload);

    auto const encoded = ryml::emitrs_yaml<std::string>(tree);
    CHECK_FALSE(encoded.contains('\0'));
    CHECK(encoded.contains("*text"));
    CHECK((literal.type().m_bits & ryml::VAL_STYLE) == ryml::VAL_LITERAL);
    CHECK(yaml::scalarView(literal) == kPayload);

    auto parsed = parseYaml(encoded);
    auto state = yaml::ErrorCallbackState{};
    REQUIRE(yaml::resolve(parsed, state));

    for (auto const field : std::to_array<std::string_view>({"literal", "single", "plain", "alias"}))
    {
      CAPTURE(field);
      auto const readRes = yaml::requireScalar<std::string_view>(parsed.rootref(), field, "map");
      REQUIRE(readRes);
      CHECK(*readRes == kPayload);
    }
  }

  TEST_CASE("YamlSerialization - flow mapping preserves dynamic keys with backslashes and NUL")
  {
    constexpr auto kNulKey = std::string_view{"a\\\0b", 4};
    constexpr auto kLiteralKey = std::string_view{R"(a\0b)"};
    auto tree = parseYaml("{first: nul value, second: literal value}");
    yaml::setKey(tree.rootref()["first"], kNulKey);
    yaml::setKey(tree.rootref()["second"], kLiteralKey);

    auto const encoded = ryml::emitrs_yaml<std::string>(tree);
    CHECK_FALSE(encoded.contains('\0'));

    auto parsed = parseYaml(encoded);
    auto const nulRes = yaml::requireScalar<std::string_view>(parsed.rootref(), kNulKey, "map");
    auto const literalRes = yaml::requireScalar<std::string_view>(parsed.rootref(), kLiteralKey, "map");
    REQUIRE(nulRes);
    REQUIRE(literalRes);
    CHECK(*nulRes == "nul value");
    CHECK(*literalRes == "literal value");
  }

  TEST_CASE("YamlSerialization - block and flow maps emit long escaped keys explicitly")
  {
    // The quotes and 512 two-byte escapes make the emitted key too long for implicit syntax.
    auto const key = std::string(512, '\0');

    for (auto const source : {std::string_view{"first: value\n"}, std::string_view{"{first: value}"}})
    {
      CAPTURE(source);
      auto tree = parseYaml(source);
      yaml::setKey(tree.rootref()["first"], key);

      auto const encoded = ryml::emitrs_yaml<std::string>(tree);
      CHECK_FALSE(encoded.contains('\0'));
      CHECK(encoded.contains('?'));
      CHECK(encoded.contains('{') == source.starts_with('{'));

      auto parsed = parseYaml(encoded);
      auto const entry = parsed.rootref().first_child();
      REQUIRE(entry.readable());
      CHECK(yaml::keyView(entry) == key);
      CHECK(yaml::scalarView(entry) == "value");
    }
  }

  TEST_CASE("YamlSerialization - scalar escaping leaves distinct anchor and alias names alone")
  {
    // RapidYAML accepts raw NUL in these names, but YAML forbids it. This pins the scalar
    // escaping boundary, not support for emitting invalid names as valid YAML.
    constexpr auto kSource = std::to_array("first: &a\0b \"\\0\"\n"
                                           "second: &a\\0b literal\n"
                                           "firstAlias: *a\0b\n"
                                           "secondAlias: *a\\0b\n");
    auto const tree = parseYaml(std::string_view{kSource.data(), kSource.size() - 1});
    auto const encoded = ryml::emitrs_yaml<std::string>(tree);
    CHECK(encoded.contains(std::string_view{"&a\0b", 4}));
    CHECK(encoded.contains(R"(&a\0b)"));
    CHECK(encoded.contains(std::string_view{"*a\0b", 4}));
    CHECK(encoded.contains(R"(*a\0b)"));

    auto parsed = parseYaml(encoded);
    auto state = yaml::ErrorCallbackState{};
    REQUIRE(yaml::resolve(parsed, state));
    CHECK(yaml::scalarView(yaml::findChild(parsed.rootref(), "firstAlias")) == std::string_view{"\0", 1});
    CHECK(yaml::scalarView(yaml::findChild(parsed.rootref(), "secondAlias")) == "literal");
  }

  TEST_CASE("YamlSerialization - overwriting a parsed string with a typed scalar removes quoting")
  {
    auto const checkOverwrite = [](auto value)
    {
      auto tree = parseYaml("'false'");
      yaml::writeScalar(tree.rootref(), value);
      auto parsed = parseYaml(ryml::emitrs_yaml<std::string>(tree));
      CHECK_FALSE(parsed.rootref().is_val_quoted());
      auto const replacementRes = yaml::scalarAs<decltype(value)>(parsed.rootref(), "replacement");
      REQUIRE(replacementRes);
      CHECK(*replacementRes == value);
    };
    checkOverwrite(true);
    checkOverwrite(42);
    checkOverwrite(0.25);
  }

  TEST_CASE("YamlSerialization - map writers compose owned values and preserve failures")
  {
    SECTION("MapWriter creates arena-owned scalar fields")
    {
      auto tree = ryml::Tree{yaml::callbacks()};
      auto writer = yaml::MapWriter{tree.rootref()};

      {
        auto const transient = std::string{"owned field"};
        writer.scalar("name", transient).scalar("count", 7);
      }

      auto parsed = parseYaml(ryml::emitrs_yaml<std::string>(tree));
      auto nameRes = yaml::scalarAs<std::string>(yaml::findChild(parsed.rootref(), "name"), "name");
      auto countRes = yaml::scalarAs<std::int32_t>(yaml::findChild(parsed.rootref(), "count"), "count");

      REQUIRE(nameRes);
      REQUIRE(countRes);
      CHECK(*nameRes == "owned field");
      CHECK(*countRes == 7);
    }

    SECTION("MapWriter emits the underlying value of a strong scalar")
    {
      auto tree = ryml::Tree{yaml::callbacks()};
      auto writer = yaml::MapWriter{tree.rootref()};
      writer.scalar("id", YamlStringId{"strong-value"});
      auto writeRes = std::move(writer).finish();
      REQUIRE(writeRes);

      auto parsed = parseYaml(ryml::emitrs_yaml<std::string>(tree));
      auto idRes = yaml::scalarAs<std::string>(yaml::findChild(parsed.rootref(), "id"), "id");

      REQUIRE(idRes);
      CHECK(*idRes == "strong-value");
    }

    SECTION("MapWriter composes nested values and retains the first writer failure")
    {
      auto tree = ryml::Tree{yaml::callbacks()};
      auto writer = yaml::MapWriter{tree.rootref()};
      writer.scalarSequence("values", std::vector<int>{1, 2})
        .value("nested",
               7,
               [](ryml::NodeRef child, std::int32_t value) -> Result<>
               {
                 auto nested = yaml::MapWriter{child};
                 nested.scalar("value", value);
                 return std::move(nested).finish();
               })
        .value("broken",
               0,
               [](ryml::NodeRef /*child*/, std::int32_t /*value*/) -> Result<>
               { return makeError(Error::Code::InvalidState, "intentional writer failure"); })
        .scalar("skipped", true);

      auto res = std::move(writer).finish();
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidState);
      CHECK(res.error().message == "intentional writer failure");
      CHECK_FALSE(yaml::findChild(tree.rootref(), "skipped").readable());
      CHECK(yaml::findChild(tree.rootref(), "nested").is_map());
    }
  }

  TEST_CASE("YamlSerialization - string-map helpers preserve dynamic keys and reject empty keys")
  {
    SECTION("string-map helpers preserve dynamic keys")
    {
      using StringIntMap = std::map<std::string, std::int32_t, std::less<>>;
      auto const source = StringIntMap{{"first", 1}, {"second", 2}};
      auto tree = ryml::Tree{yaml::callbacks()};
      auto writtenRes = yaml::writeStringMap(tree.rootref(),
                                             source,
                                             "values",
                                             [](ryml::NodeRef child, std::int32_t value) -> Result<>
                                             {
                                               yaml::writeScalar(child, value);
                                               return {};
                                             });
      REQUIRE(writtenRes);

      auto readRes = yaml::readStringMap<StringIntMap>(tree.rootref(),
                                                       "values",
                                                       [](ryml::ConstNodeRef child, std::string_view context)
                                                       { return yaml::scalarAs<std::int32_t>(child, context); });
      REQUIRE(readRes);
      CHECK(*readRes == source);
    }

    SECTION("string-map empty keys identify the failing boundary")
    {
      using StringIntMap = std::map<std::string, std::int32_t, std::less<>>;

      auto writtenTree = ryml::Tree{yaml::callbacks()};
      auto const writtenRes = yaml::writeStringMap(writtenTree.rootref(),
                                                   StringIntMap{{"", 1}},
                                                   "values",
                                                   [](ryml::NodeRef child, std::int32_t value) -> Result<>
                                                   {
                                                     yaml::writeScalar(child, value);
                                                     return {};
                                                   });

      REQUIRE_FALSE(writtenRes);
      CHECK(writtenRes.error().code == Error::Code::InvalidState);

      auto readTree = parseYaml("\"\": 1\n");
      auto const readRes = yaml::readStringMap<StringIntMap>(readTree.rootref(),
                                                             "values",
                                                             [](ryml::ConstNodeRef child, std::string_view context)
                                                             { return yaml::scalarAs<std::int32_t>(child, context); });

      REQUIRE_FALSE(readRes);
      CHECK(readRes.error().code == Error::Code::FormatRejected);
    }
  }

  TEMPLATE_TEST_CASE("YamlSerialization - floating scalars round trip exactly without string quoting",
                     "",
                     float,
                     double)
  {
    auto const values = std::array{TestType{0},
                                   -TestType{0},
                                   TestType{1},
                                   std::nextafter(TestType{1}, TestType{0}),
                                   std::nextafter(TestType{1}, TestType{2}),
                                   std::nextafter(-TestType{1}, TestType{0}),
                                   static_cast<TestType>(0.999),
                                   std::numeric_limits<TestType>::epsilon(),
                                   std::numeric_limits<TestType>::denorm_min(),
                                   std::numeric_limits<TestType>::min(),
                                   std::numeric_limits<TestType>::max(),
                                   std::numeric_limits<TestType>::lowest()};

    for (auto const value : values)
    {
      CAPTURE(value);
      auto tree = ryml::Tree{yaml::callbacks()};
      yaml::writeScalar(tree.rootref(), value);
      auto const encoded = ryml::emitrs_yaml<std::string>(tree);
      CAPTURE(encoded);
      CHECK_FALSE(tree.rootref().is_val_quoted());
      auto parsed = parseYaml(encoded);
      auto const decodedRes = yaml::scalarAs<TestType>(parsed.rootref(), "floating value");

      REQUIRE(decodedRes);
      CHECK(*decodedRes == value);
      CHECK(std::signbit(*decodedRes) == std::signbit(value));
    }
  }

  TEMPLATE_TEST_CASE("YamlSerialization - nonfinite scalars retain native spelling and strict rejection",
                     "",
                     float,
                     double)
  {
    auto const cases = std::array{std::pair{std::numeric_limits<TestType>::infinity(), std::string_view{".inf"}},
                                  std::pair{-std::numeric_limits<TestType>::infinity(), std::string_view{"-.inf"}},
                                  std::pair{std::numeric_limits<TestType>::quiet_NaN(), std::string_view{".nan"}}};

    for (auto const& [value, expected] : cases)
    {
      CAPTURE(expected);
      auto tree = ryml::Tree{yaml::callbacks()};
      yaml::writeScalar(tree.rootref(), value);
      CHECK(yaml::scalarView(tree.rootref()) == expected);
      CHECK_FALSE(tree.rootref().is_val_quoted());
      auto parsed = parseYaml(ryml::emitrs_yaml<std::string>(tree));
      auto const decodedRes = yaml::scalarAs<TestType>(parsed.rootref(), "nonfinite value");

      REQUIRE_FALSE(decodedRes);
      CHECK(decodedRes.error().code == Error::Code::FormatRejected);
    }
  }
} // namespace ao::test
