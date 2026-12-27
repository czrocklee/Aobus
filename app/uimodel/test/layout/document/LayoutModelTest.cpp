// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "testing/TestFixtureSupport.h"
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutNodeId.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/layout/document/LayoutYaml.h>
#include <ao/yaml/RymlAdapter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::uimodel::test
{
  namespace
  {
    PreparedLayout preparedLayout(LayoutDocument const& document)
    {
      return ao::test::requireValue(prepareLayout(document));
    }

    LayoutSchema persistentLayoutSchema()
    {
      auto schema = LayoutSchema{};
      REQUIRE(schema.tryAddSharedComponent("split"));
      REQUIRE(schema.tryAddComponent(
        {.id = "collapsibleSplit", .displayName = "Collapsible Split", .persistentState = true}));
      return schema;
    }
  } // namespace

  namespace yaml = ao::yaml;

  TEST_CASE("LayoutValue - serializes scalar variants without type loss")
  {
    SECTION("string value")
    {
      auto const v1 = LayoutValue{std::string{"hello"}};
      auto tree1 = ryml::Tree{};
      REQUIRE(writeLayoutValue(tree1.rootref(), v1));
      CHECK(yaml::scalarView(tree1.rootref()) == "hello");
    }

    SECTION("quoted string values retain their variant")
    {
      for (auto const value : {std::string_view{"true"}, std::string_view{"42"}, std::string_view{"null"}})
      {
        CAPTURE(value);
        auto tree = ryml::Tree{};
        REQUIRE(writeLayoutValue(tree.rootref(), LayoutValue{std::string{value}}));
        auto const emitted = ryml::emitrs_yaml<std::string>(tree);
        auto parsed = ryml::Tree{};
        ryml::parse_in_arena(ryml::to_csubstr(emitted), &parsed);

        auto decodedRes = readLayoutValue(parsed.rootref(), "test string");
        REQUIRE(decodedRes);
        REQUIRE(decodedRes->getIf<std::string>() != nullptr);
        CHECK(decodedRes->asString() == value);
      }
    }

    SECTION("int value")
    {
      auto const v2 = LayoutValue{static_cast<std::int64_t>(42)};
      auto tree2 = ryml::Tree{};
      REQUIRE(writeLayoutValue(tree2.rootref(), v2));
      CHECK(yaml::asInt<std::int64_t>(tree2.rootref()) == 42);
    }

    SECTION("bool value")
    {
      auto const v3 = LayoutValue{true};
      auto tree3 = ryml::Tree{};
      REQUIRE(writeLayoutValue(tree3.rootref(), v3));
      CHECK(yaml::scalarView(tree3.rootref()) == "true");
      CHECK(yaml::readBoolOr(tree3.rootref()) == true);

      auto decodedRes = readLayoutValue(tree3.rootref(), "test value");
      REQUIRE(decodedRes);
      REQUIRE(decodedRes->getIf<bool>() != nullptr);
      CHECK(decodedRes->asBool() == true);

      auto const falseValue = LayoutValue{false};
      auto falseTree = ryml::Tree{};
      REQUIRE(writeLayoutValue(falseTree.rootref(), falseValue));
      CHECK(yaml::scalarView(falseTree.rootref()) == "false");
    }

    SECTION("string list value")
    {
      auto const v4 = LayoutValue{std::vector<std::string>{"a", "b"}};
      auto tree4 = ryml::Tree{};
      REQUIRE(writeLayoutValue(tree4.rootref(), v4));
      auto const n4 = tree4.rootref();
      REQUIRE(n4.is_seq());
      REQUIRE(n4.num_children() == 2);
      CHECK(yaml::scalarView(n4[0]) == "a");
      CHECK(yaml::scalarView(n4[1]) == "b");

      auto const emitted = ryml::emitrs_yaml<std::string>(tree4);
      auto parsed = ryml::Tree{};
      ryml::parse_in_arena(ryml::to_csubstr(emitted), &parsed);
      auto decodedRes = readLayoutValue(parsed.rootref(), "test string list");
      REQUIRE(decodedRes);
      auto const* values = decodedRes->getIf<std::vector<std::string>>();
      REQUIRE(values != nullptr);
      CHECK(*values == std::vector<std::string>{"a", "b"});
    }
  }

  TEST_CASE("LayoutNode - round-trips identity and properties")
  {
    auto node = LayoutNode{};
    node.type = "box";
    node.id = "main";
    node.props["spacing"] = LayoutValue{static_cast<std::int64_t>(10)};

    auto child = LayoutNode{};
    child.type = "spacer";
    node.children.push_back(child);

    auto tree = ryml::Tree{};
    REQUIRE(writeLayoutNode(tree.rootref(), node));

    auto decodedRes = readLayoutNode(tree.rootref(), "test node");
    REQUIRE(decodedRes);

    CHECK(decodedRes->type == "box");
    CHECK(decodedRes->id == "main");
    CHECK(decodedRes->props.at("spacing").asInt() == 10);
    REQUIRE(decodedRes->children.size() == 1);
    CHECK(decodedRes->children[0].type == "spacer");
  }

  TEST_CASE("LayoutDocument - round-trip preserves layout props and child order")
  {
    auto doc = LayoutDocument{};
    doc.root.type = "box";
    doc.root.id = "root";

    auto c1 = LayoutNode{};
    c1.type = "spacer";
    c1.layout["hexpand"] = LayoutValue{true};
    c1.layout["vexpand"] = LayoutValue{true};
    doc.root.children.push_back(c1);

    auto c2 = LayoutNode{};
    c2.type = "scroll";
    c2.id = "scroller";
    c2.layout["vexpand"] = LayoutValue{true};
    c2.props["hscrollPolicy"] = LayoutValue{std::string{"never"}};
    doc.root.children.push_back(c2);

    auto tree = ryml::Tree{};
    REQUIRE(LayoutDocumentYamlSchema{}.serialize(tree.rootref(), doc));

    auto decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});
    REQUIRE(decodedRes);

    REQUIRE(decodedRes->root.children.size() == 2);
    CHECK(decodedRes->root.children[0].type == "spacer");
    CHECK(decodedRes->root.children[0].layout.at("hexpand").asBool() == true);
    CHECK(decodedRes->root.children[0].layout.at("vexpand").asBool() == true);
    CHECK(decodedRes->root.children[1].type == "scroll");
    CHECK(decodedRes->root.children[1].id == "scroller");
    CHECK(decodedRes->root.children[1].layout.at("vexpand").asBool() == true);
    CHECK(decodedRes->root.children[1].props.at("hscrollPolicy").asString() == "never");
  }

  TEST_CASE("LayoutDocument - round-trip preserves action-id props")
  {
    auto doc = LayoutDocument{};
    doc.root.type = "playback.qualityIndicator";
    doc.root.props["primaryAction"] = LayoutValue{std::string{"playback.playPause"}};
    doc.root.props["secondaryAction"] = LayoutValue{std::string{"shell.showSystemMenu"}};

    auto tree = ryml::Tree{};
    REQUIRE(LayoutDocumentYamlSchema{}.serialize(tree.rootref(), doc));

    auto decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});
    REQUIRE(decodedRes);

    CHECK(decodedRes->root.type == "playback.qualityIndicator");
    CHECK(decodedRes->root.props.at("primaryAction").asString() == "playback.playPause");
    CHECK(decodedRes->root.props.at("secondaryAction").asString() == "shell.showSystemMenu");
  }

  TEST_CASE("LayoutDocument - round-trip preserves tooltip")
  {
    auto doc = LayoutDocument{};
    doc.root.type = "playback.qualityIndicator";

    auto tooltipNode = LayoutNode{};
    tooltipNode.type = "playback.audioPipelinePanel";
    tooltipNode.props["variant"] = LayoutValue{std::string{"tooltip"}};

    doc.root.optTooltip = BoxedLayoutNode{std::move(tooltipNode)};

    auto tree = ryml::Tree{};
    REQUIRE(LayoutDocumentYamlSchema{}.serialize(tree.rootref(), doc));

    auto decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});
    REQUIRE(decodedRes);

    CHECK(decodedRes->root.type == "playback.qualityIndicator");
    REQUIRE(decodedRes->root.optTooltip);
    REQUIRE(decodedRes->root.optTooltip->nodePtr != nullptr);
    CHECK(decodedRes->root.optTooltip->nodePtr->type == "playback.audioPipelinePanel");
    CHECK(decodedRes->root.optTooltip->nodePtr->props.at("variant").asString() == "tooltip");
  }

  TEST_CASE("LayoutModel - YAML deserialization tolerates missing optional fields")
  {
    auto const* source = R"(
      version: 1
      root:
        type: box
    )";
    auto tree = ryml::Tree{yaml::callbacks()};
    ryml::parse_in_arena(ryml::to_csubstr(source), &tree);

    auto decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});
    REQUIRE(decodedRes);
    CHECK(decodedRes->version == 1);
    CHECK(decodedRes->root.type == "box");
    CHECK(decodedRes->root.id.empty());
    CHECK(decodedRes->root.children.empty());
    CHECK(decodedRes->root.props.empty());
  }

  TEST_CASE("LayoutModel - YAML deserialization tolerates fields set to empty string")
  {
    auto const* source = R"(
      version: 1
      root:
        id: ""
        type: spacer
    )";
    auto tree = ryml::Tree{yaml::callbacks()};
    ryml::parse_in_arena(ryml::to_csubstr(source), &tree);

    auto decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});
    REQUIRE(decodedRes);
    CHECK(decodedRes->root.type == "spacer");
    CHECK(decodedRes->root.id.empty());
  }

  TEST_CASE("LayoutDocumentYamlSchema - accepts authored depth at the limit and rejects the next level")
  {
    auto const checkBoundary = [](std::string_view root, std::string_view open, std::string_view close)
    {
      CAPTURE(root, open);
      auto const decode = [&](std::size_t depth)
      {
        auto node = std::string{"{type: box}"};

        for (std::size_t level = 1; level < depth; ++level)
        {
          node = std::format("{}{}{}", open, node, close);
        }

        auto const source = std::format("version: 1\n{}{}", root, node);
        auto tree = ryml::Tree{yaml::callbacks()};
        ryml::parse_in_arena(ryml::to_csubstr(source), &tree);
        return LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});
      };
      constexpr auto kMaxDepth = LayoutDocumentLimits::kMaxDepth;
      auto atLimitRes = decode(kMaxDepth);
      REQUIRE(atLimitRes);
      auto encoded = ryml::Tree{yaml::callbacks()};
      REQUIRE(LayoutDocumentYamlSchema{}.serialize(encoded.rootref(), *atLimitRes));
      auto& subtree = atLimitRes->templates.empty() ? atLimitRes->root : atLimitRes->templates.at("unused");
      auto parent = LayoutNode{.type = "box"};
      parent.children.push_back(std::move(subtree));
      subtree = std::move(parent);
      auto oversized = ryml::Tree{yaml::callbacks()};
      auto const writeRes = LayoutDocumentYamlSchema{}.serialize(oversized.rootref(), *atLimitRes);
      REQUIRE_FALSE(writeRes);
      CHECK(writeRes.error().code == Error::Code::ValueTooLarge);

      auto const rejectedRes = decode(kMaxDepth + 1);
      REQUIRE_FALSE(rejectedRes);
      CHECK(rejectedRes.error().code == Error::Code::ValueTooLarge);
    };
    checkBoundary("root: ", "{type: box, children: [", "]}");
    checkBoundary("root: ", "{type: box, tooltip: ", "}");
    checkBoundary("root: {type: box}\ntemplates:\n  unused: ", "{type: box, children: [", "]}");
  }

  TEST_CASE("LayoutDocumentYamlSchema - rejects malformed and unsupported documents")
  {
    SECTION("Unsupported version is reported before interpreting its payload")
    {
      auto const* source = R"(
        version: 99
        root: not-a-node
        futureRootField: true
      )";
      auto tree = ryml::Tree{yaml::callbacks()};
      ryml::parse_in_arena(ryml::to_csubstr(source), &tree);
      auto const decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});

      REQUIRE_FALSE(decodedRes);
      CHECK(decodedRes.error().code == Error::Code::NotSupported);
    }

    SECTION("Unknown structural fields are rejected")
    {
      auto const* source = R"(
        version: 1
        root:
          type: box
        unexpected: true
      )";
      auto tree = ryml::Tree{yaml::callbacks()};
      ryml::parse_in_arena(ryml::to_csubstr(source), &tree);
      auto const decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});

      REQUIRE_FALSE(decodedRes);
      CHECK(decodedRes.error().code == Error::Code::FormatRejected);
      CHECK(decodedRes.error().message.contains("unexpected"));
    }

    SECTION("Missing required node type is rejected")
    {
      auto const* source = R"(
        version: 1
        root:
          id: root
      )";
      auto tree = ryml::Tree{yaml::callbacks()};
      ryml::parse_in_arena(ryml::to_csubstr(source), &tree);
      auto const decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});

      REQUIRE_FALSE(decodedRes);
      CHECK(decodedRes.error().code == Error::Code::FormatRejected);
      CHECK(decodedRes.error().message.contains("type"));
    }

    SECTION("Every scalar-list item must be a scalar")
    {
      auto const* source = R"(
        version: 1
        root:
          type: box
          layout:
            cssClasses:
              - valid
              - nested: invalid
      )";
      auto tree = ryml::Tree{yaml::callbacks()};
      ryml::parse_in_arena(ryml::to_csubstr(source), &tree);
      auto const decodedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});

      REQUIRE_FALSE(decodedRes);
      CHECK(decodedRes.error().code == Error::Code::FormatRejected);
      CHECK(decodedRes.error().message.contains("cssClasses"));
    }
  }

  TEST_CASE("LayoutValue - serializes and deserializes double")
  {
    auto const v = LayoutValue{3.14};
    auto tree = ryml::Tree{};
    REQUIRE(writeLayoutValue(tree.rootref(), v));

    auto decodedRes = readLayoutValue(tree.rootref(), "test double");
    REQUIRE(decodedRes);
    CHECK(decodedRes->asDouble() == 3.14);
  }

  TEST_CASE("LayoutValue - formats scalar alternatives as strings")
  {
    SECTION("asString coerces bool")
    {
      auto const v = LayoutValue{true};
      CHECK(v.asString() == "true");

      auto const vf = LayoutValue{false};
      CHECK(vf.asString() == "false");
    }

    SECTION("asString coerces int")
    {
      auto const v = LayoutValue{static_cast<std::int64_t>(42)};
      CHECK(v.asString() == "42");
    }

    SECTION("asString coerces double")
    {
      auto const v = LayoutValue{3.14};
      CHECK(v.asString() == "3.14");
    }
  }

  TEST_CASE("LayoutValue - integer coercion requires complete numeric strings")
  {
    SECTION("asInt coerces string")
    {
      auto const v = LayoutValue{std::string{"99"}};
      CHECK(v.asInt() == 99);
    }

    SECTION("asInt returns default for non-numeric string")
    {
      auto const v = LayoutValue{std::string{"hello"}};
      int const defaultValue = 7;
      CHECK(v.asInt(defaultValue) == defaultValue);
    }

    SECTION("asInt rejects partially numeric string")
    {
      auto const v = LayoutValue{std::string{"99px"}};
      CHECK(v.asInt(7) == 7);
    }
  }

  TEST_CASE("LayoutValue - integer coercion truncates finite doubles and falls back outside int64 range")
  {
    constexpr double kLimit = 0x1p63;
    constexpr std::int64_t kFallback = 73;
    constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
    constexpr auto kInfinity = std::numeric_limits<double>::infinity();

    CHECK(LayoutValue{4.75}.asInt(kFallback) == 4);
    CHECK(LayoutValue{-4.75}.asInt(kFallback) == -4);
    CHECK(LayoutValue{kMax}.asInt(kFallback) == kMax);
    CHECK(LayoutValue{-kLimit}.asInt(kFallback) == kMin);
    CHECK(LayoutValue{std::nextafter(-kLimit, 0.0)}.asInt(kFallback) == kMin + 1024);
    CHECK(LayoutValue{std::nextafter(kLimit, 0.0)}.asInt(kFallback) == kMax - 1023);
    CHECK(LayoutValue{kLimit}.asInt(kFallback) == kFallback);
    CHECK(LayoutValue{std::nextafter(kLimit, kInfinity)}.asInt(kFallback) == kFallback);
    CHECK(LayoutValue{std::nextafter(-kLimit, -kInfinity)}.asInt(kFallback) == kFallback);
    CHECK(LayoutValue{kInfinity}.asInt(kFallback) == kFallback);
    CHECK(LayoutValue{-kInfinity}.asInt(kFallback) == kFallback);
    CHECK(LayoutValue{std::numeric_limits<double>::quiet_NaN()}.asInt(kFallback) == kFallback);
  }

  TEST_CASE("LayoutValue - boolean coercion handles text and integer alternatives")
  {
    SECTION("asBool coerces string true/false")
    {
      auto const vt = LayoutValue{std::string{"true"}};
      CHECK(vt.asBool() == true);

      auto const vf = LayoutValue{std::string{"false"}};
      CHECK(vf.asBool() == false);

      auto const vu = LayoutValue{std::string{"unknown"}};
      CHECK(vu.asBool() == false);
      CHECK(vu.asBool(true));
      CHECK_FALSE(vf.asBool(true));
    }

    SECTION("asBool coerces int")
    {
      auto const v1 = LayoutValue{static_cast<std::int64_t>(1)};
      CHECK(v1.asBool() == true);

      auto const v0 = LayoutValue{static_cast<std::int64_t>(0)};
      CHECK(v0.asBool() == false);
    }
  }

  TEST_CASE("LayoutValue - typed boolean access does not coerce other alternatives")
  {
    auto const storedFalse = LayoutValue{false};
    auto const storedTrue = LayoutValue{true};
    auto const numeric = LayoutValue{std::int64_t{1}};
    auto const text = LayoutValue{std::string{"false"}};
    CHECK_FALSE(storedFalse.as<bool>(true));
    CHECK(storedTrue.as<bool>(false));
    CHECK_FALSE(numeric.as<bool>(false));
    CHECK(numeric.asBool(false));
    CHECK(text.as<bool>(true));
    CHECK_FALSE(text.asBool(true));
  }

  TEST_CASE("LayoutValue - double coercion handles numbers and complete numeric strings")
  {
    SECTION("asDouble coerces string")
    {
      auto const v = LayoutValue{std::string{"3.14"}};
      CHECK(v.asDouble() == 3.14);
    }

    SECTION("asDouble returns default for non-numeric string")
    {
      auto const v = LayoutValue{std::string{"abc"}};
      double const defaultValue = 1.0;
      CHECK(v.asDouble(defaultValue) == defaultValue);
    }

    SECTION("asDouble rejects partially numeric string")
    {
      auto const v = LayoutValue{std::string{"3.14px"}};
      CHECK(v.asDouble(1.0) == 1.0);
    }

    SECTION("asDouble coerces int")
    {
      auto const v = LayoutValue{static_cast<std::int64_t>(7)};
      CHECK(v.asDouble() == 7.0);
    }
  }

  TEST_CASE("LayoutValue - monostate returns defaults")
  {
    auto const v = LayoutValue{};
    CHECK(v.asString("fallback") == "fallback");
    CHECK(v.asInt(42) == 42);
    CHECK(v.asBool(true) == true);
    CHECK(v.asDouble(1.5) == 1.5);
  }

  TEST_CASE("LayoutValue - getIf exposes only the stored vector alternative")
  {
    auto const v = LayoutValue{std::vector<std::string>{"a", "b", "c"}};
    auto const* const vec = v.getIf<std::vector<std::string>>();
    REQUIRE(vec != nullptr);
    CHECK(*vec == std::vector<std::string>{"a", "b", "c"});

    CHECK(v.getIf<bool>() == nullptr);
    CHECK(v.getIf<std::string>() == nullptr);
  }

  TEST_CASE("LayoutNode - property lookups distinguish props from layout props")
  {
    auto node = LayoutNode{};
    node.props["label"] = LayoutValue{std::string{"hello"}};
    node.props["count"] = LayoutValue{static_cast<std::int64_t>(5)};
    node.props["enabled"] = LayoutValue{true};
    node.layout["hexpand"] = LayoutValue{true};
    node.layout["vexpand"] = LayoutValue{true};

    SECTION("propertyOr returns value when key exists")
    {
      CHECK(node.propertyOr<std::string>("label", "") == "hello");
      CHECK(node.propertyOr<std::int64_t>("count", 0) == 5);
      CHECK(node.propertyOr<bool>("enabled", false) == true);
    }

    SECTION("propertyOr returns default when key missing")
    {
      CHECK(node.propertyOr<std::string>("missing", "fallback") == "fallback");
      CHECK(node.propertyOr<std::int64_t>("missing", 99) == 99);
      CHECK(node.propertyOr<bool>("missing", true) == true);
      CHECK_FALSE(node.propertyOr<bool>("missing", false));
    }

    SECTION("layoutOr returns value when key exists")
    {
      CHECK(node.layoutOr<bool>("hexpand", false) == true);
      CHECK(node.layoutOr<bool>("vexpand", false) == true);
    }

    SECTION("double lookups accept both numeric alternatives without parsing strings or booleans")
    {
      node.props["label"] = LayoutValue{std::string{"5"}};
      node.layout["widthRequest"] = LayoutValue{std::int64_t{32}};
      node.layout["heightRequest"] = LayoutValue{16.5};

      CHECK(node.propertyOr<double>("count", 0.0) == 5.0);
      CHECK(node.propertyOr<double>("label", 9.0) == 9.0);
      CHECK(node.propertyOr<double>("enabled", 9.0) == 9.0);
      CHECK(node.layoutOr<double>("widthRequest", 0.0) == 32.0);
      CHECK(node.layoutOr<double>("heightRequest", 0.0) == 16.5);
      CHECK(node.layoutOr<std::int64_t>("heightRequest", -1) == -1);
    }

    SECTION("boolean lookups preserve exact alternatives and fallback values")
    {
      CHECK_FALSE(node.propertyOr<bool>("count", false));
      CHECK(node.propertyOr<bool>("label", true));

      node.props["enabled"] = LayoutValue{false};
      CHECK_FALSE(node.propertyOr<bool>("enabled", true));

      node.layout["hexpand"] = LayoutValue{std::string{"false"}};
      node.layout["vexpand"] = LayoutValue{std::int64_t{1}};
      CHECK(node.layoutOr<bool>("hexpand", true));
      CHECK_FALSE(node.layoutOr<bool>("vexpand", false));
    }

    SECTION("layoutOr returns default when key missing")
    {
      CHECK(node.layoutOr<bool>("missing", true));
      CHECK_FALSE(node.layoutOr<bool>("missing", false));
      CHECK(node.layoutOr<std::int64_t>("spacing", 10) == 10);
    }
  }

  TEST_CASE("LayoutModel - layout stateful node ids reject ambiguous runtime keys")
  {
    SECTION("duplicate stateful ids are errors")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "box";
      doc.root.children = {
        LayoutNode{.id = "shared-split", .type = "split"},
        LayoutNode{.id = "shared-split", .type = "collapsibleSplit"},
      };

      auto const diagnostics = validateStatefulLayoutNodeIds(preparedLayout(doc), persistentLayoutSchema());

      REQUIRE(diagnostics.size() == 1);
      CHECK(diagnostics[0].severity == LayoutNodeIdDiagnosticSeverity::Error);
      CHECK(diagnostics[0].componentId == "shared-split");
      CHECK(hasLayoutNodeIdErrors(diagnostics));
    }

    SECTION("anonymous stateful nodes warn but remain valid")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "split";

      auto const diagnostics = validateStatefulLayoutNodeIds(preparedLayout(doc), persistentLayoutSchema());

      REQUIRE(diagnostics.size() == 1);
      CHECK(diagnostics[0].severity == LayoutNodeIdDiagnosticSeverity::Warning);
      CHECK(diagnostics[0].componentType == "split");
      CHECK_FALSE(hasLayoutNodeIdErrors(diagnostics));
    }

    SECTION("non-stateful duplicate ids do not create ambiguous runtime state keys")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "box";
      doc.root.children = {
        LayoutNode{.id = "same", .type = "spacer"},
        LayoutNode{.id = "same", .type = "separator"},
      };

      CHECK(validateStatefulLayoutNodeIds(preparedLayout(doc), persistentLayoutSchema()).empty());
    }

    SECTION("template expansion participates in duplicate detection")
    {
      auto doc = LayoutDocument{};
      doc.templates["pane"] = LayoutNode{.id = "templated-split", .type = "split"};
      doc.root.type = "box";
      doc.root.children = {
        LayoutNode{.type = "template", .props = {{"templateId", LayoutValue{std::string{"pane"}}}}},
        LayoutNode{.type = "template", .props = {{"templateId", LayoutValue{std::string{"pane"}}}}},
      };

      auto const diagnostics = validateStatefulLayoutNodeIds(preparedLayout(doc), persistentLayoutSchema());

      REQUIRE(diagnostics.size() == 1);
      CHECK(diagnostics[0].componentId == "templated-split");
      CHECK(diagnostics[0].severity == LayoutNodeIdDiagnosticSeverity::Error);
    }

    SECTION("duplicate stateful ids are errors even when the type matches")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "box";
      doc.root.children = {
        LayoutNode{.id = "shared", .type = "split"},
        LayoutNode{.id = "shared", .type = "split"},
      };

      auto const diagnostics = validateStatefulLayoutNodeIds(preparedLayout(doc), persistentLayoutSchema());
      REQUIRE(diagnostics.size() == 1);
      CHECK(diagnostics[0].severity == LayoutNodeIdDiagnosticSeverity::Error);
      CHECK(diagnostics[0].componentId == "shared");
      CHECK(hasLayoutNodeIdErrors(diagnostics));
    }

    SECTION("anonymous non-stateful duplicates do not warn")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "box";
      doc.root.children = {
        LayoutNode{.type = "spacer"},
        LayoutNode{.type = "spacer"},
      };

      CHECK(validateStatefulLayoutNodeIds(preparedLayout(doc), persistentLayoutSchema()).empty());
    }
  }

  TEST_CASE("LayoutModel - layout stateful node id generation avoids existing document ids")
  {
    SECTION("new stateful ids are stable and unique across root and templates")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "box";
      doc.root.children = {LayoutNode{.id = "split-new", .type = "split"}};
      doc.templates["copy"] = LayoutNode{.id = "split-new-2", .type = "split"};

      CHECK(makeUniqueLayoutNodeId(doc, "split", "new") == "split-new-3");
    }
  }
} // namespace ao::uimodel::test
