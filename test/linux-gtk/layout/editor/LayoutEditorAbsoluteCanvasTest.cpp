// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "app/linux-gtk/layout/component/ComponentRegistrations.h"
#include "app/linux-gtk/layout/document/LayoutDialect.h"
#include "app/linux-gtk/layout/runtime/ActionRegistry.h"
#include "app/linux-gtk/layout/runtime/ComponentRegistry.h"
#include "app/linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "app/linux-gtk/layout/runtime/LayoutComponent.h"
#include "app/linux-gtk/layout/runtime/LayoutRuntime.h"
#include "test/MessageCatalogTestSupport.h"
#include "test/linux-gtk/GtkLayoutTestSupport.h"
#include "test/linux-gtk/layout/LayoutTestSupport.h"
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/layout/document/LayoutValidation.h>

#include <catch2/catch_test_macros.hpp>
#include <gtkmm/application.h>
#include <gtkmm/box.h>
#include <gtkmm/enums.h>
#include <gtkmm/widget.h>
#include <gtkmm/window.h>

#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace ao::gtk::layout::editor::test
{
  using namespace uimodel;

  TEST_CASE("absoluteCanvas - builds positioned child containers")
  {
    auto const appPtr = Gtk::Application::create("io.github.aobus.canvas_test");
    auto registry = ComponentRegistry{};
    registerContainerComponents(registry, ao::test::englishMessageCatalog());

    auto window = Gtk::Window{};
    auto const actionRegistry = ActionRegistry{registry.schema()};
    auto session = uimodel::LayoutSession{};
    auto buildSnapshot = ao::gtk::layout::test::activateBuildSnapshot(session);
    auto ctx = LayoutBuildContext{.registry = registry,
                                  .actionRegistry = actionRegistry,
                                  .parentWindow = window,
                                  .session = session,
                                  .buildSnapshot = std::move(buildSnapshot)};

    SECTION("absoluteCanvas schema entry is registered as container")
    {
      auto const optComponentSchema = registry.schema().component("absoluteCanvas");

      REQUIRE(optComponentSchema);
      CHECK(uimodel::isContainer(*optComponentSchema));
      CHECK(optComponentSchema->minChildren == 0);
      CHECK(!optComponentSchema->optMaxChildren);
      REQUIRE(optComponentSchema->layoutProperties.size() == 5);
      CHECK(optComponentSchema->layoutProperties[0].name == "x");
      CHECK(optComponentSchema->layoutProperties[1].name == "y");
      CHECK(optComponentSchema->layoutProperties[2].name == "width");
      CHECK(optComponentSchema->layoutProperties[3].name == "height");
      CHECK(optComponentSchema->layoutProperties[4].name == "zIndex");

      for (auto const& property : optComponentSchema->layoutProperties)
      {
        CHECK(property.kind == PropertyKind::Int);
      }
    }

    SECTION("absoluteCanvas with no children builds a component")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "absoluteCanvas";

      auto const preparedRes = prepareLayout(doc);
      REQUIRE(preparedRes);
      REQUIRE(requireValidLayout(*preparedRes, registry.schema(), layoutDialect()));

      auto layoutRuntime = LayoutRuntime{registry};
      auto const compPtr = layoutRuntime.build(ctx, *preparedRes);

      CHECK(compPtr != nullptr);
    }

    SECTION("absoluteCanvas with positioned child")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "absoluteCanvas";

      auto child = LayoutNode{};
      child.type = "spacer";
      child.id = "position-spacer";
      child.layout["x"] = LayoutValue{static_cast<std::int64_t>(50)};
      child.layout["y"] = LayoutValue{static_cast<std::int64_t>(100)};
      child.layout["width"] = LayoutValue{static_cast<std::int64_t>(200)};
      child.layout["height"] = LayoutValue{static_cast<std::int64_t>(50)};
      child.layout["zIndex"] = LayoutValue{static_cast<std::int64_t>(2)};
      doc.root.children.push_back(std::move(child));

      auto const preparedRes = prepareLayout(doc);
      REQUIRE(preparedRes);
      REQUIRE(requireValidLayout(*preparedRes, registry.schema(), layoutDialect()));

      auto layoutRuntime = LayoutRuntime{registry};
      auto const compPtr = layoutRuntime.build(ctx, *preparedRes);

      CHECK(compPtr != nullptr);
    }
  }

  TEST_CASE("absoluteCanvas - measures and allocates authored child geometry")
  {
    auto const appPtr = Gtk::Application::create("io.github.aobus.canvas_geometry_test");
    auto registry = ComponentRegistry{};
    registerContainerComponents(registry, ao::test::englishMessageCatalog());

    auto window = Gtk::Window{};
    auto const actionRegistry = ActionRegistry{registry.schema()};
    auto session = uimodel::LayoutSession{};
    auto buildSnapshot = ao::gtk::layout::test::activateBuildSnapshot(session);
    auto ctx = LayoutBuildContext{.registry = registry,
                                  .actionRegistry = actionRegistry,
                                  .parentWindow = window,
                                  .session = session,
                                  .buildSnapshot = std::move(buildSnapshot)};

    auto layoutRuntime = LayoutRuntime{registry};
    auto const buildCanvas = [&](std::vector<LayoutNode> children)
    {
      auto doc = LayoutDocument{};
      doc.root.type = "absoluteCanvas";
      doc.root.children = std::move(children);

      auto const preparedRes = prepareLayout(doc);
      REQUIRE(preparedRes);
      REQUIRE(requireValidLayout(*preparedRes, registry.schema(), layoutDialect()));
      return layoutRuntime.build(ctx, *preparedRes);
    };

    auto const ordinaryChild = LayoutNode{.id = "position-spacer",
                                          .type = "spacer",
                                          .layout = {{"x", LayoutValue{std::int64_t{50}}},
                                                     {"y", LayoutValue{std::int64_t{100}}},
                                                     {"width", LayoutValue{std::int64_t{200}}},
                                                     {"height", LayoutValue{std::int64_t{50}}}}};

    SECTION("child measurement and allocation use the configured bounds")
    {
      auto const compPtr = buildCanvas({ordinaryChild});
      REQUIRE(compPtr != nullptr);

      auto& canvas = compPtr->widget();
      auto const horizontal = ao::gtk::test::measureWidget(canvas, Gtk::Orientation::HORIZONTAL);
      auto const vertical = ao::gtk::test::measureWidget(canvas, Gtk::Orientation::VERTICAL);

      CHECK(horizontal.minimum == 250);
      CHECK(horizontal.natural == 250);
      CHECK(vertical.minimum == 150);
      CHECK(vertical.natural == 150);

      auto allocationHost = ao::gtk::test::AllocationHost{canvas};
      allocationHost.allocateChild(400, 300);

      auto* const allocatedChild = canvas.get_first_child();
      REQUIRE(allocatedChild != nullptr);

      auto const allocation = allocatedChild->get_allocation();
      CHECK(allocation.get_x() == 50);
      CHECK(allocation.get_y() == 100);
      CHECK(allocation.get_width() == 200);
      CHECK(allocation.get_height() == 50);
    }

    SECTION("extreme child geometry composes with box margins and siblings")
    {
      constexpr auto kHuge = std::numeric_limits<std::int64_t>::max();
      auto const extremeChild = LayoutNode{.id = "extent-spacer",
                                           .type = "spacer",
                                           .layout = {{"x", LayoutValue{kHuge}},
                                                      {"y", LayoutValue{std::int64_t{20}}},
                                                      {"width", LayoutValue{std::int64_t{40}}},
                                                      {"height", LayoutValue{kHuge}}}};
      auto const compPtr = buildCanvas({ordinaryChild, extremeChild});
      REQUIRE(compPtr != nullptr);

      auto& canvas = compPtr->widget();
      canvas.set_margin_start(7);
      canvas.set_margin_top(11);
      auto sibling = Gtk::Box{};
      sibling.set_size_request(40, 30);

      auto parent = Gtk::Box{Gtk::Orientation::HORIZONTAL, 9};
      parent.append(canvas);
      parent.append(sibling);

      auto const horizontal = ao::gtk::test::measureWidget(parent, Gtk::Orientation::HORIZONTAL);
      auto const vertical = ao::gtk::test::measureWidget(parent, Gtk::Orientation::VERTICAL);
      // The distant x does not reserve blank width; the in-range y caps the child's contribution.
      CHECK(horizontal.minimum == 250 + 7 + 9 + 40);
      CHECK(horizontal.natural == horizontal.minimum);
      CHECK(vertical.minimum == 8192 + 11);
      CHECK(vertical.natural == vertical.minimum);
      parent.remove(sibling);
      parent.remove(canvas);
    }
  }
} // namespace ao::gtk::layout::editor::test
