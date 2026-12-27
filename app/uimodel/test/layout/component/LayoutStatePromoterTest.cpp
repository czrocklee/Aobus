// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/layout/component/LayoutStatePromoter.h>

#include <ao/Error.h>
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace ao::uimodel::test
{
  namespace
  {
    void checkValuesEqual(LayoutValueMap const& actual, LayoutValueMap const& expected)
    {
      REQUIRE(actual.size() == expected.size());

      for (auto const& [key, value] : expected)
      {
        REQUIRE(actual.contains(key));
        CHECK(actual.at(key).data == value.data);
      }
    }

    void checkNodeEqual(LayoutNode const& actual, LayoutNode const& expected)
    {
      CHECK(actual.id == expected.id);
      CHECK(actual.type == expected.type);
      checkValuesEqual(actual.props, expected.props);
      checkValuesEqual(actual.layout, expected.layout);
      REQUIRE(actual.children.size() == expected.children.size());

      for (std::size_t index = 0; index < expected.children.size(); ++index)
      {
        checkNodeEqual(actual.children[index], expected.children[index]);
      }

      REQUIRE(actual.optTooltip.has_value() == expected.optTooltip.has_value());

      if (expected.optTooltip)
      {
        REQUIRE(static_cast<bool>(actual.optTooltip->nodePtr) == static_cast<bool>(expected.optTooltip->nodePtr));

        if (expected.optTooltip->nodePtr)
        {
          checkNodeEqual(*actual.optTooltip->nodePtr, *expected.optTooltip->nodePtr);
        }
      }
    }

    void checkDocumentEqual(LayoutDocument const& actual, LayoutDocument const& expected)
    {
      CHECK(actual.version == expected.version);
      checkNodeEqual(actual.root, expected.root);
      REQUIRE(actual.templates.size() == expected.templates.size());

      for (auto const& [id, node] : expected.templates)
      {
        REQUIRE(actual.templates.contains(id));
        checkNodeEqual(actual.templates.at(id), node);
      }
    }

    LayoutComponentStateEntry entryFor(LayoutNode const& node, LayoutValueMap state)
    {
      return LayoutComponentStateEntry{
        .type = node.type,
        .baselineHash = componentBaselineHash(node),
        .state = std::move(state),
      };
    }

    PanelSizePromotion requirePromotion(LayoutDocument const& doc, LayoutComponentStateDocument const& stateDoc)
    {
      auto promotionRes = promotePanelSizeDefaults(doc, stateDoc);
      REQUIRE(promotionRes);
      REQUIRE(*promotionRes);
      return std::move(**promotionRes);
    }

    void checkNoPromotion(LayoutDocument const& doc, LayoutComponentStateDocument const& stateDoc)
    {
      auto const promotionRes = promotePanelSizeDefaults(doc, stateDoc);
      REQUIRE(promotionRes);
      CHECK_FALSE(*promotionRes);
    }

    LayoutNode templateReference(std::string id, std::string templateId)
    {
      return LayoutNode{
        .id = std::move(id),
        .type = "template",
        .props = {{"templateId", LayoutValue{std::move(templateId)}}},
      };
    }

    LayoutNode splitNode(std::string id)
    {
      auto node = LayoutNode{};
      node.id = std::move(id);
      node.type = "split";
      node.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      node.props["position"] = LayoutValue{static_cast<std::int64_t>(200)};
      node.children = {LayoutNode{.type = "spacer"}, LayoutNode{.type = "spacer"}};
      return node;
    }

    LayoutNode collapsibleSplitNode(std::string id)
    {
      auto node = LayoutNode{};
      node.id = std::move(id);
      node.type = "collapsibleSplit";
      node.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      node.props["position"] = LayoutValue{static_cast<std::int64_t>(150)};
      node.props["initialPositionPercent"] = LayoutValue{0.25};
      node.props["revealed"] = LayoutValue{true};
      node.children = {LayoutNode{.type = "spacer"}, LayoutNode{.type = "spacer"}};
      return node;
    }
  } // namespace

  TEST_CASE("LayoutStatePromoter - promotes runtime panel sizes")
  {
    auto doc = LayoutDocument{};
    doc.root.type = "box";
    doc.root.children.push_back(splitNode("main-paned"));
    doc.root.children.push_back(collapsibleSplitNode("detail-split"));

    auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["main-paned"] = LayoutComponentStateEntry{
      .type = "split",
      .stateVersion = kStateEntryVersion,
      .baselineHash = componentBaselineHash(doc.root.children[0]),
      .state = {{"positionPercent", LayoutValue{0.42}}},
    };
    stateDoc.components["detail-split"] = LayoutComponentStateEntry{
      .type = "collapsibleSplit",
      .stateVersion = kStateEntryVersion,
      .baselineHash = componentBaselineHash(doc.root.children[1]),
      .state = {{"size", LayoutValue{static_cast<std::int64_t>(320)}}, {"revealed", LayoutValue{false}}},
    };

    auto const [layout, residual] = requirePromotion(doc, stateDoc);
    REQUIRE(layout.root.children.size() == 2);

    auto const& split = layout.root.children[0];
    CHECK_FALSE(split.props.contains("position"));
    CHECK(split.props.at("initialPositionPercent").asDouble() == 0.42);

    auto const& collapsible = layout.root.children[1];
    CHECK(collapsible.props.at("position").asInt() == 320);
    CHECK_FALSE(collapsible.props.contains("initialPositionPercent"));

    CHECK_FALSE(residual.components.contains("main-paned"));
    REQUIRE(residual.components.contains("detail-split"));
    CHECK(residual.components.at("detail-split").state.size() == 1);
    CHECK(residual.components.at("detail-split").state.at("revealed").asBool(true) == false);
    CHECK(residual.components.at("detail-split").baselineHash == componentBaselineHash(collapsible));
  }

  TEST_CASE("LayoutStatePromoter - promotes the nested Classic detail reference and restores its remaining state")
  {
    auto doc = LayoutDocument{.root = templateReference("content-shell", "app.defaultContentShell")};
    doc.templates["app.defaultLayout"] = collapsibleSplitNode("main-workspace-split");
    auto& definition = doc.templates.at("app.defaultLayout");
    definition.props.erase("position");
    definition.props["revealed"] = LayoutValue{false};
    doc.templates["app.defaultContentShell"] = LayoutNode{
      .type = "box",
      .children = {templateReference("layout", "app.defaultLayout"), templateReference("other", "app.defaultLayout")},
    };
    doc.templates.at("app.defaultContentShell").children.at(0).props["initialPositionPercent"] = LayoutValue{0.4};

    auto const preparedRes = prepareLayout(doc);
    REQUIRE(preparedRes);
    auto const& detail = preparedRes->effectiveRoot().children.at(0);
    REQUIRE(detail.id == "layout");
    REQUIRE(detail.type == "collapsibleSplit");
    auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components[detail.id] =
      entryFor(detail, {{"size", LayoutValue{std::int64_t{437}}}, {"revealed", LayoutValue{true}}});
    auto expected = doc;
    auto& reference = expected.templates.at("app.defaultContentShell").children.at(0);
    reference.props.erase("initialPositionPercent");
    reference.props["position"] = LayoutValue{std::int64_t{437}};

    auto const [layout, residual] = requirePromotion(doc, stateDoc);
    checkDocumentEqual(layout, expected);

    auto const promotedRes = prepareLayout(layout);
    REQUIRE(promotedRes);
    auto const& promoted = promotedRes->effectiveRoot().children.at(0);
    CHECK(promoted.props.at("position").asInt() == 437);
    CHECK(promoted.props.at("initialPositionPercent").asDouble() == 0.25);
    CHECK_FALSE(promoted.props.at("revealed").asBool(true));
    checkNodeEqual(promotedRes->effectiveRoot().children.at(1), preparedRes->effectiveRoot().children.at(1));
    auto const optResidual = resolveComponentState(residual, promoted);
    REQUIRE(optResidual);
    checkValuesEqual(optResidual->state, {{"revealed", LayoutValue{true}}});
    checkNoPromotion(layout, residual);
  }

  TEST_CASE("LayoutStatePromoter - split references override inherited positions independently")
  {
    auto doc = LayoutDocument{.root = LayoutNode{.type = "box"}};
    doc.templates["base"] = splitNode("first");
    doc.templates["panel"] = templateReference("", "base");
    doc.root.children = {templateReference("", "panel"), templateReference("second", "panel")};
    doc.root.children.at(1).props["position"] = LayoutValue{std::int64_t{450}};
    auto const preparedRes = prepareLayout(doc);
    REQUIRE(preparedRes);
    auto const& instances = preparedRes->effectiveRoot().children;
    auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["first"] = entryFor(instances.at(0), {{"positionPercent", LayoutValue{0.35}}});
    stateDoc.components["second"] = entryFor(instances.at(1), {{"positionPercent", LayoutValue{0.8}}});

    auto const [layout, residual] = requirePromotion(doc, stateDoc);
    CHECK(residual.components.empty());
    checkNodeEqual(layout.templates.at("base"), splitNode("first"));
    checkNodeEqual(layout.templates.at("panel"), templateReference("", "base"));
    CHECK(layout.root.children.at(0).type == "template");
    CHECK(layout.root.children.at(1).type == "template");

    auto const promotedRes = prepareLayout(layout);
    REQUIRE(promotedRes);
    auto const& panels = promotedRes->effectiveRoot().children;
    CHECK(panels.at(0).props.at("position").asInt() == -1);
    CHECK(panels.at(0).props.at("initialPositionPercent").asDouble() == 0.35);
    CHECK(panels.at(1).props.at("position").asInt() == -1);
    CHECK(panels.at(1).props.at("initialPositionPercent").asDouble() == 0.8);
  }

  TEST_CASE("LayoutStatePromoter - ignores state matching only a shadowed template definition")
  {
    auto doc = LayoutDocument{.root = templateReference("instance", "panel")};
    doc.templates["panel"] = splitNode("definition");
    auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["definition"] = entryFor(doc.templates.at("panel"), {{"positionPercent", LayoutValue{0.35}}});
    checkNoPromotion(doc, stateDoc);
  }

  TEST_CASE("LayoutStatePromoter - only the matched panel consumes state when another node shares its id")
  {
    auto doc = LayoutDocument{.root = LayoutNode{.type = "box"}};
    doc.root.children = {
      LayoutNode{.id = "detail", .type = "spacer"},
      collapsibleSplitNode("detail"),
      splitNode("detail"),
      splitNode("main"),
      LayoutNode{.id = "main", .type = "spacer"},
    };
    auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["detail"] =
      entryFor(doc.root.children.at(1), {{"size", LayoutValue{std::int64_t{320}}}, {"revealed", LayoutValue{false}}});
    stateDoc.components["main"] = entryFor(doc.root.children.at(3), {{"positionPercent", LayoutValue{0.6}}});

    auto const [layout, residual] = requirePromotion(doc, stateDoc);
    CHECK_FALSE(residual.components.contains("main"));
    auto const optResidual = resolveComponentState(residual, layout.root.children.at(1));
    REQUIRE(optResidual);
    checkValuesEqual(optResidual->state, {{"revealed", LayoutValue{false}}});
  }

  TEST_CASE("LayoutStatePromoter - clamps promoted panel sizes")
  {
    SECTION("split percentages clamp to zero")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "box";
      doc.root.children.push_back(splitNode("main-paned"));

      auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
      stateDoc.components["main-paned"] = LayoutComponentStateEntry{
        .type = "split",
        .stateVersion = kStateEntryVersion,
        .baselineHash = componentBaselineHash(doc.root.children[0]),
        .state = {{"positionPercent", LayoutValue{-0.25}}},
      };

      auto const [layout, residual] = requirePromotion(doc, stateDoc);
      REQUIRE(layout.root.children.size() == 1);
      CHECK(layout.root.children[0].props.at("initialPositionPercent").asDouble() == 0.0);
      CHECK_FALSE(residual.components.contains("main-paned"));
    }

    SECTION("split percentages clamp to one")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "box";
      doc.root.children.push_back(splitNode("main-paned"));

      auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
      stateDoc.components["main-paned"] = LayoutComponentStateEntry{
        .type = "split",
        .stateVersion = kStateEntryVersion,
        .baselineHash = componentBaselineHash(doc.root.children[0]),
        .state = {{"positionPercent", LayoutValue{1.25}}},
      };

      auto const [layout, residual] = requirePromotion(doc, stateDoc);
      REQUIRE(layout.root.children.size() == 1);
      CHECK(layout.root.children[0].props.at("initialPositionPercent").asDouble() == 1.0);
      CHECK_FALSE(residual.components.contains("main-paned"));
    }

    SECTION("collapsible sizes clamp to fifty")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "box";
      doc.root.children.push_back(collapsibleSplitNode("detail-split"));

      auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
      stateDoc.components["detail-split"] = LayoutComponentStateEntry{
        .type = "collapsibleSplit",
        .stateVersion = kStateEntryVersion,
        .baselineHash = componentBaselineHash(doc.root.children[0]),
        .state = {{"size", LayoutValue{static_cast<std::int64_t>(20)}}},
      };

      auto const [layout, residual] = requirePromotion(doc, stateDoc);
      REQUIRE(layout.root.children.size() == 1);
      CHECK(layout.root.children[0].props.at("position").asInt() == 50);
      CHECK_FALSE(residual.components.contains("detail-split"));
    }
  }

  TEST_CASE("LayoutStatePromoter - ignores documents with no matching state")
  {
    auto doc = LayoutDocument{};
    doc.root.type = "box";
    doc.root.children.push_back(splitNode("main-paned"));

    auto const stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    checkNoPromotion(doc, stateDoc);
  }

  TEST_CASE("LayoutStatePromoter - reports a preparation error before matching panel state")
  {
    auto const doc = LayoutDocument{.version = kLayoutDocumentVersion + 1, .root = splitNode("main-paned")};
    auto state = LayoutComponentStateDocument{.preset = "classic"};
    state.components[doc.root.id] = entryFor(doc.root, {{"positionPercent", LayoutValue{0.42}}});
    auto const promotionRes = promotePanelSizeDefaults(doc, state);
    REQUIRE_FALSE(promotionRes);
    CHECK(promotionRes.error().code == Error::Code::NotSupported);
  }

  TEST_CASE("LayoutStatePromoter - promotes deep layout trees")
  {
    auto doc = LayoutDocument{};
    auto deepNode = collapsibleSplitNode("deep-split");

    auto wrapper1 = LayoutNode{};
    wrapper1.type = "box";
    wrapper1.children.push_back(std::move(deepNode));

    auto wrapper2 = LayoutNode{};
    wrapper2.type = "box";
    wrapper2.children.push_back(std::move(wrapper1));

    doc.root.type = "box";
    doc.root.children.push_back(std::move(wrapper2));

    auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["deep-split"] = LayoutComponentStateEntry{
      .type = "collapsibleSplit",
      .stateVersion = kStateEntryVersion,
      .baselineHash = componentBaselineHash(doc.root.children[0].children[0].children[0]),
      .state = {{"size", LayoutValue{static_cast<std::int64_t>(320)}}},
    };

    auto const [layout, residual] = requirePromotion(doc, stateDoc);
    REQUIRE(layout.root.children.size() == 1);
    REQUIRE(layout.root.children[0].children.size() == 1);
    REQUIRE(layout.root.children[0].children[0].children.size() == 1);

    auto const& promoted = layout.root.children[0].children[0].children[0];
    CHECK(promoted.props.at("position").asInt() == 320);
    CHECK_FALSE(promoted.props.contains("initialPositionPercent"));
    CHECK_FALSE(residual.components.contains("deep-split"));
  }

  TEST_CASE("LayoutStatePromoter - rejects mismatched baseline hash")
  {
    auto doc = LayoutDocument{};
    doc.root.type = "box";
    doc.root.children.push_back(splitNode("main-paned"));

    auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["main-paned"] = LayoutComponentStateEntry{
      .type = "split",
      .stateVersion = kStateEntryVersion,
      .baselineHash = "bad_hash",
      .state = {{"positionPercent", LayoutValue{0.42}}},
    };

    checkNoPromotion(doc, stateDoc);
  }

  TEST_CASE("LayoutStatePromoter - ignores invalid saved panel sizes")
  {
    auto const malformedSize = GENERATE(LayoutValue{true},
                                        LayoutValue{320.75},
                                        LayoutValue{std::int64_t{0}},
                                        LayoutValue{std::int64_t{-1}},
                                        LayoutValue{std::int64_t{2147483648}},
                                        LayoutValue{0x1p63});
    CAPTURE(malformedSize.asString());

    auto doc = LayoutDocument{};
    doc.root.type = "box";
    doc.root.children.push_back(collapsibleSplitNode("detail-split"));
    auto stateDoc = LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["detail-split"] = entryFor(doc.root.children.at(0), {{"size", malformedSize}});
    checkNoPromotion(doc, stateDoc);
  }
} // namespace ao::uimodel::test
