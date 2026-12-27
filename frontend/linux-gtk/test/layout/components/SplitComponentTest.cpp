// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/layout/runtime/LayoutRuntime.h"
#include "linux-gtk/test/GtkLayoutTestSupport.h"
#include "linux-gtk/test/layout/LayoutTestSupport.h"
#include "linux-gtk/test/layout/components/ContainerTestHelpers.h"
#include "linux-gtk/test/layout/state/FakeLayoutComponentStateStore.h"
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>

#include <catch2/catch_test_macros.hpp>
#include <gtkmm/enums.h>
#include <gtkmm/paned.h>

#include <cstdint>
#include <string>

namespace ao::gtk::layout::test
{
  using namespace uimodel;
  using ao::gtk::test::AllocationHost;

  TEST_CASE("SplitComponent - applies authored and percentage sizing")
  {
    auto stateStore = FakeLayoutComponentStateStore{};
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.layout_test", {}, "en", nullptr, &stateStore};
    auto& ctx = fixture.context();

    SECTION("split with 2 children builds Gtk::Paned")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(200)};
      doc.root.props["resizeStart"] = LayoutValue{false};
      doc.root.props["shrinkEnd"] = LayoutValue{true};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const paned = splitPaned(*compPtr);

      REQUIRE(paned != nullptr);

      CHECK(paned->get_orientation() == Gtk::Orientation::HORIZONTAL);
      REQUIRE(paned->get_start_child() != nullptr);
      REQUIRE(paned->get_end_child() != nullptr);
      CHECK(paned->get_start_child() != paned->get_end_child());

      int const expectedPosition = 200;
      CHECK(paned->get_position() == expectedPosition);
      CHECK(paned->get_resize_start_child() == false);
      CHECK(paned->get_shrink_end_child() == true);
    }

    SECTION("split uses the allocated percentage unless a fixed position is set")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const checkPosition = [&](std::int32_t expected)
      {
        auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
        auto* const paned = splitPaned(*compPtr);
        REQUIRE(paned != nullptr);
        auto allocationHost = AllocationHost{compPtr->widget()};
        allocationHost.allocateChild(1200, 400);
        CHECK(paned->get_position() == expected);
      };

      auto const baseline = componentBaselineHash(doc.root);
      checkPosition(300);
      doc.root.props["position"] = LayoutValue{std::int64_t{200}};
      checkPosition(200);
      doc.root.props["position"] = LayoutValue{std::int64_t{0}};
      checkPosition(0);
      doc.root.props["position"] = LayoutValue{std::int64_t{-1}};
      CHECK(componentBaselineHash(doc.root) == baseline);
      checkPosition(300);
      doc.root.props["position"] = LayoutValue{std::int64_t{2147483648}};
      checkPosition(300);
      doc.root.props["initialPositionPercent"] = LayoutValue{0.0};
      checkPosition(0);
      doc.root.props.erase("initialPositionPercent");
      checkPosition(600);
    }

    SECTION("vertical split percent position uses container height")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"vertical"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const paned = splitPaned(*compPtr);

      REQUIRE(paned != nullptr);
      CHECK(paned->get_orientation() == Gtk::Orientation::VERTICAL);
      REQUIRE(paned->get_start_child() != nullptr);
      REQUIRE(paned->get_end_child() != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(1200, 400);

      CHECK(paned->get_position() == 100);
    }
  }

  TEST_CASE("SplitComponent - restores guarded persisted positions")
  {
    auto stateStore = FakeLayoutComponentStateStore{};
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.layout_test", {}, "en", nullptr, &stateStore};
    auto& ctx = fixture.context();

    SECTION("split persisted percent overrides layout percent after allocation")
    {
      auto doc = LayoutDocument{};
      doc.root.id = "main-paned";
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto state = LayoutComponentStateDocument{.preset = "classic"};
      state.components["main-paned"] = LayoutComponentStateEntry{
        .type = "split",
        .stateVersion = kStateEntryVersion,
        .baselineHash = componentBaselineHash(doc.root),
        .state = {{"positionPercent", LayoutValue{0.6}}},
      };
      fixture.setComponentState("classic", state);

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const paned = splitPaned(*compPtr);

      REQUIRE(paned != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(1000, 400);

      CHECK(paned->get_position() == 600);
    }

    SECTION("vertical split restores persisted percent from container height")
    {
      auto doc = LayoutDocument{};
      doc.root.id = "main-paned";
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"vertical"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto state = LayoutComponentStateDocument{.preset = "classic"};
      state.components["main-paned"] = LayoutComponentStateEntry{
        .type = "split",
        .stateVersion = kStateEntryVersion,
        .baselineHash = componentBaselineHash(doc.root),
        .state = {{"positionPercent", LayoutValue{0.6}}},
      };
      fixture.setComponentState("classic", state);

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const paned = splitPaned(*compPtr);

      REQUIRE(paned != nullptr);
      CHECK(paned->get_orientation() == Gtk::Orientation::VERTICAL);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(1000, 400);

      CHECK(paned->get_position() == 240);
    }

    SECTION("split persisted percent with stale baseline falls back to layout percent")
    {
      auto doc = LayoutDocument{};
      doc.root.id = "main-paned";
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto state = LayoutComponentStateDocument{.preset = "classic"};
      state.components["main-paned"] = LayoutComponentStateEntry{
        .type = "split",
        .stateVersion = kStateEntryVersion,
        .baselineHash = "stale",
        .state = {{"positionPercent", LayoutValue{0.6}}},
      };
      fixture.setComponentState("classic", state);

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const paned = splitPaned(*compPtr);

      REQUIRE(paned != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(1000, 400);

      CHECK(paned->get_position() == 250);
    }

    SECTION("split clamps persisted percent to [0, 1]")
    {
      auto doc = LayoutDocument{};
      doc.root.id = "main-paned";
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto state = LayoutComponentStateDocument{.preset = "classic"};
      state.components["main-paned"] = LayoutComponentStateEntry{
        .type = "split",
        .stateVersion = kStateEntryVersion,
        .baselineHash = componentBaselineHash(doc.root),
        .state = {{"positionPercent", LayoutValue{1.5}}},
      };
      fixture.setComponentState("classic", state);

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const paned = splitPaned(*compPtr);
      REQUIRE(paned != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(800, 400);

      // GTK may clamp the paned handle one pixel inside the total allocation.
      CHECK(paned->get_position() >= 799);
      CHECK(paned->get_position() <= 800);

      state.components["main-paned"].state["positionPercent"] = LayoutValue{-0.5};
      fixture.setComponentState("classic", state);

      auto const lowPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const lowPaned = splitPaned(*lowPtr);
      REQUIRE(lowPaned != nullptr);

      auto lowAllocationHost = AllocationHost{lowPtr->widget()};
      lowAllocationHost.allocateChild(800, 400);

      CHECK(lowPaned->get_position() == 0);
    }
  }

  TEST_CASE("SplitComponent - persists positions and fences retired generations")
  {
    auto stateStore = FakeLayoutComponentStateStore{};
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.layout_test", {}, "en", nullptr, &stateStore};
    auto& ctx = fixture.context();

    SECTION("split saves user percent and rebuild restores it")
    {
      fixture.setComponentState("classic", LayoutComponentStateDocument{.preset = "classic"});

      auto doc = LayoutDocument{};
      doc.root.id = "main-paned";
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      {
        auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
        auto* const paned = splitPaned(*compPtr);

        REQUIRE(paned != nullptr);

        auto allocationHost = AllocationHost{compPtr->widget()};
        allocationHost.allocateChild(1000, 400);
        paned->set_position(400);
      }

      CHECK(stateStore.saveCount() == 1);
      REQUIRE(stateStore.document().components.contains("main-paned"));
      CHECK(stateStore.document().components.at("main-paned").state.at("positionPercent").asDouble() == 0.4);

      fixture.setComponentState("classic", stateStore.document());

      auto const rebuiltPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const rebuiltPaned = splitPaned(*rebuiltPtr);

      REQUIRE(rebuiltPaned != nullptr);

      auto allocationHost = AllocationHost{rebuiltPtr->widget()};
      allocationHost.allocateChild(800, 400);

      CHECK(rebuiltPaned->get_position() == 320);
    }

    SECTION("anonymous split does not persist user percent")
    {
      fixture.setComponentState("classic", LayoutComponentStateDocument{.preset = "classic"});

      auto doc = LayoutDocument{};
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const paned = splitPaned(*compPtr);

      REQUIRE(paned != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(1000, 400);
      paned->set_position(500);

      CHECK(stateStore.saveCount() == 0);
      CHECK(stateStore.document().components.empty());
    }

    SECTION("split defers pending save when context generation advances")
    {
      fixture.setComponentState("classic", LayoutComponentStateDocument{.preset = "classic"});

      auto doc = LayoutDocument{};
      doc.root.id = "main-paned";
      doc.root.type = "split";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      {
        auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
        auto* const paned = splitPaned(*compPtr);
        REQUIRE(paned != nullptr);

        auto allocationHost = AllocationHost{compPtr->widget()};
        allocationHost.allocateChild(1000, 400);
        paned->set_position(400);

        // Simulate a reset/load/save-defaults operation that invalidates old writes.
        fixture.advanceGeneration();
      }

      CHECK(stateStore.saveCount() == 0);
      CHECK(stateStore.document().components.empty());
    }
  }
} // namespace ao::gtk::layout::test
