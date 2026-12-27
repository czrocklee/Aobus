// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/document/LayoutDialect.h"
#include "linux-gtk/layout/runtime/ActionRegistry.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/layout/runtime/LayoutRuntime.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkLayoutTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "linux-gtk/test/layout/LayoutTestSupport.h"
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/layout/document/LayoutValidation.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gsk/gsk.h>
#include <gtk/gtk.h>
#include <gtkmm/application.h>
#include <gtkmm/box.h>
#include <gtkmm/enums.h>
#include <gtkmm/gesturedrag.h>
#include <gtkmm/label.h>
#include <gtkmm/snapshot.h>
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
    auto ctx = LayoutBuildContext{
      .registry = registry,
      .actionRegistry = actionRegistry,
      .parentWindow = window,
      .session = session,
      .buildSnapshot = std::move(buildSnapshot),
    };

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

      auto const compPtr = buildLayoutTree(ctx, *preparedRes);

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

      auto const compPtr = buildLayoutTree(ctx, *preparedRes);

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
    auto ctx = LayoutBuildContext{
      .registry = registry,
      .actionRegistry = actionRegistry,
      .parentWindow = window,
      .session = session,
      .buildSnapshot = std::move(buildSnapshot),
    };

    auto const buildCanvas = [&](std::vector<LayoutNode> children)
    {
      auto doc = LayoutDocument{};
      doc.root.type = "absoluteCanvas";
      doc.root.children = std::move(children);

      auto const preparedRes = prepareLayout(doc);
      REQUIRE(preparedRes);
      REQUIRE(requireValidLayout(*preparedRes, registry.schema(), layoutDialect()));
      return buildLayoutTree(ctx, *preparedRes);
    };

    auto const ordinaryChild = LayoutNode{
      .id = "position-spacer",
      .type = "spacer",
      .layout =
        {
          {"x", LayoutValue{std::int64_t{50}}},
          {"y", LayoutValue{std::int64_t{100}}},
          {"width", LayoutValue{std::int64_t{200}}},
          {"height", LayoutValue{std::int64_t{50}}},
        },
    };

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

    SECTION("drag hits and the selection outline follow the top child's height for width")
    {
      registerLabelComponent(registry);
      ctx.buildSnapshot = ao::gtk::layout::test::activateBuildSnapshot(session, {}, {}, true);
      auto const requestedWidth = GENERATE(-1, 96);
      auto const top = LayoutNode{
        .id = "top",
        .type = "label",
        .layout = {{"width", LayoutValue{std::int64_t{requestedWidth}}}, {"zIndex", LayoutValue{std::int64_t{1}}}},
      };
      auto const behind = LayoutNode{
        .id = "behind",
        .type = "spacer",
        .layout = {{"width", LayoutValue{std::int64_t{512}}}, {"height", LayoutValue{std::int64_t{320}}}},
      };
      auto const compPtr = buildCanvas({top, behind});
      REQUIRE(compPtr);
      auto& canvas = compPtr->widget();
      auto* const label = ao::gtk::test::findWidget<Gtk::Label>(canvas);
      REQUIRE(label != nullptr);
      label->set_text("One two three four five six seven eight nine ten eleven twelve");
      label->set_wrap(true);
      label->set_max_width_chars(28);
      // Keep the label in layout but isolate the selection outline in the snapshot.
      label->set_opacity(0.0);
      auto const dragPtr = ao::gtk::test::findController<Gtk::GestureDrag>(canvas);
      REQUIRE(dragPtr);
      auto host = ao::gtk::test::GtkWindowFixture{};
      host.mount(canvas);
      host.present();

      auto const checkBottomEdge = [&](std::int32_t width)
      {
        auto const height = ao::gtk::test::measureWidget(*label, Gtk::Orientation::VERTICAL, width).natural;
        REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil(
          [&] { return label->get_width() == width && label->get_height() == height; }));
        ::g_signal_emit_by_name(dragPtr->gobj(), "drag-begin", width / 2.0, static_cast<double>(height));
        auto const snapshotPtr = Gtk::Snapshot::create();
        host.window().snapshot_child(canvas, snapshotPtr);
        auto* const node = ::gtk_snapshot_to_node(snapshotPtr->gobj());
        REQUIRE(node != nullptr);
        auto bounds = ::graphene_rect_t{};
        ::gsk_render_node_get_bounds(node, &bounds);
        ::gsk_render_node_unref(node);
        CHECK(bounds.size.width == static_cast<float>(width));
        CHECK(bounds.size.height == static_cast<float>(height));
        ::g_signal_emit_by_name(dragPtr->gobj(), "drag-end", 0.0, 0.0);
      };

      if (requestedWidth > 0)
      {
        checkBottomEdge(requestedWidth);
      }
      else
      {
        checkBottomEdge(ao::gtk::test::measureWidget(*label, Gtk::Orientation::HORIZONTAL).natural);
        auto const wideHeight = label->get_height();
        label->set_max_width_chars(12);
        checkBottomEdge(ao::gtk::test::measureWidget(*label, Gtk::Orientation::HORIZONTAL).natural);
        REQUIRE(label->get_height() > wideHeight);
      }

      auto const width = label->get_width();
      auto const height = label->get_height();
      ::g_signal_emit_by_name(dragPtr->gobj(), "drag-begin", static_cast<double>(width), static_cast<double>(height));
      ::g_signal_emit_by_name(dragPtr->gobj(), "drag-update", 16.0, 16.0);
      ::g_signal_emit_by_name(dragPtr->gobj(), "drag-end", 16.0, 16.0);
      REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil(
        [&] { return label->get_width() > width && label->get_height() > height; }));
    }

    SECTION("extreme child geometry composes with box margins and siblings")
    {
      constexpr auto kHuge = std::numeric_limits<std::int64_t>::max();
      auto const extremeChild = LayoutNode{
        .id = "extent-spacer",
        .type = "spacer",
        .layout =
          {
            {"x", LayoutValue{kHuge}},
            {"y", LayoutValue{std::int64_t{20}}},
            {"width", LayoutValue{std::int64_t{40}}},
            {"height", LayoutValue{kHuge}},
          },
      };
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
