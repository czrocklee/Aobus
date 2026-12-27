// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/GtkStyleRuntime.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/layout/runtime/LayoutRuntime.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkLayoutTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "linux-gtk/test/layout/LayoutTestSupport.h"
#include "linux-gtk/test/layout/components/ContainerTestHelpers.h"
#include "linux-gtk/test/layout/state/FakeLayoutComponentStateStore.h"
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/component/LayoutStatePromoter.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gtk/gtk.h>
#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/cssprovider.h>
#include <gtkmm/enums.h>
#include <gtkmm/gesturedrag.h>
#include <gtkmm/revealer.h>
#include <gtkmm/window.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ao::gtk::layout::test
{
  using namespace uimodel;
  using ao::gtk::test::AllocationHost;
  using ao::gtk::test::emitClicked;
  using ao::gtk::test::hasAccessibleLabel;
  using ao::gtk::test::measureWidget;

  namespace
  {
    void dragGutter(Gtk::Box& box, Gtk::Box& gutter, double offsetX, double offsetY)
    {
      double dragStartX = 0.0;
      double dragStartY = 0.0;
      REQUIRE(gutter.translate_coordinates(box,
                                           static_cast<double>(gutter.get_width()) / 2.0,
                                           static_cast<double>(gutter.get_height()) / 2.0,
                                           dragStartX,
                                           dragStartY));
      auto const dragPtr = ao::gtk::test::findController<Gtk::GestureDrag>(box);
      REQUIRE(dragPtr);
      ::g_signal_emit_by_name(dragPtr->gobj(), "drag-begin", dragStartX, dragStartY);
      ::g_signal_emit_by_name(dragPtr->gobj(), "drag-update", offsetX, offsetY);
      ::g_signal_emit_by_name(dragPtr->gobj(), "drag-end", offsetX, offsetY);
    }
  } // namespace

  TEST_CASE("CollapsibleSplitComponent - applies reveal sizing and drag adaptation")
  {
    auto stateStore = FakeLayoutComponentStateStore{};
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.layout_test", {}, "en", nullptr, &stateStore};
    auto& ctx = fixture.context();

    SECTION("collapsibleSplit wraps the collapsible child in a revealer sizing pane")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(420)};
      doc.root.props["revealed"] = LayoutValue{false};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const box = collapsibleSplitBox(*compPtr);

      REQUIRE(box != nullptr);
      CHECK(box->get_orientation() == Gtk::Orientation::HORIZONTAL);

      auto* const workspace = box->get_first_child();
      REQUIRE(workspace != nullptr);
      CHECK(workspace->get_hexpand() == true);

      auto* const gutterBox = dynamic_cast<Gtk::Box*>(workspace->get_next_sibling());
      REQUIRE(gutterBox != nullptr);
      CHECK(gutterBox->has_css_class("ao-detail-resize-grip"));

      auto* const handleWidget = gutterBox->get_first_child();
      REQUIRE(handleWidget != nullptr);
      auto* const handleButton = dynamic_cast<Gtk::Button*>(handleWidget);
      REQUIRE(handleButton != nullptr);
      auto windowFixture = ao::gtk::test::GtkWindowFixture{};
      windowFixture.window().set_default_size(640, 300);
      windowFixture.mount(compPtr->widget());
      windowFixture.present();
      REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil([&] { return box->get_width() >= 640; }));
      CHECK(handleButton->get_valign() == Gtk::Align::CENTER);
      CHECK_FALSE(handleButton->get_vexpand());
      CHECK(hasAccessibleLabel(*handleButton, "Expand panel"));

      auto* const revealer = dynamic_cast<Gtk::Revealer*>(gutterBox->get_next_sibling());
      REQUIRE(revealer != nullptr);
      CHECK(revealer->get_reveal_child() == false);
      CHECK(revealer->get_transition_type() == Gtk::RevealerTransitionType::SLIDE_LEFT);

      emitClicked(*handleButton);
      CHECK(revealer->get_reveal_child() == true);
      CHECK(hasAccessibleLabel(*handleButton, "Collapse panel"));

      auto* const paneSizer = revealer->get_child();
      REQUIRE(paneSizer != nullptr);

      int const expectedWidth = 420;
      auto const horizontalMeasure = measureWidget(*paneSizer, Gtk::Orientation::HORIZONTAL);
      CHECK(horizontalMeasure.minimum == expectedWidth);
      CHECK(horizontalMeasure.natural == expectedWidth);
    }

    SECTION("collapsibleSplit pane size is not expanded by child minimum width")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(120)};

      auto const workspaceNode = LayoutNode{.type = "spacer"};
      auto detailNode = LayoutNode{.type = "spacer"};
      detailNode.layout["widthRequest"] = LayoutValue{static_cast<std::int64_t>(900)};
      doc.root.children.push_back(workspaceNode);
      doc.root.children.push_back(detailNode);

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const box = collapsibleSplitBox(*compPtr);

      REQUIRE(box != nullptr);

      auto* const workspace = box->get_first_child();
      REQUIRE(workspace != nullptr);

      auto* const gutterBox = workspace->get_next_sibling();
      REQUIRE(gutterBox != nullptr);

      auto* const revealer = dynamic_cast<Gtk::Revealer*>(gutterBox->get_next_sibling());
      REQUIRE(revealer != nullptr);

      auto* const paneSizer = revealer->get_child();
      REQUIRE(paneSizer != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(640, 300);
      int const expectedWidth = 120;
      CHECK(paneSizer->get_width() == expectedWidth);
      REQUIRE(paneSizer->get_first_child() != nullptr);
      CHECK(paneSizer->get_first_child()->get_width() >= 900);
      auto const horizontalMeasure = measureWidget(*paneSizer, Gtk::Orientation::HORIZONTAL);
      CHECK(horizontalMeasure.minimum == expectedWidth);
      CHECK(horizontalMeasure.natural == expectedWidth);
      CHECK(paneSizer->get_overflow() == Gtk::Overflow::HIDDEN);
    }

    SECTION("collapsibleSplit start side places the revealer before the handle")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"vertical"}};
      doc.root.props["collapseSide"] = LayoutValue{std::string{"start"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(180)};
      doc.root.props["revealed"] = LayoutValue{true};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const box = collapsibleSplitBox(*compPtr);

      REQUIRE(box != nullptr);
      CHECK(box->get_orientation() == Gtk::Orientation::VERTICAL);

      auto* const revealer = dynamic_cast<Gtk::Revealer*>(box->get_first_child());
      REQUIRE(revealer != nullptr);
      CHECK(revealer->get_reveal_child() == true);
      CHECK(revealer->get_transition_type() == Gtk::RevealerTransitionType::SLIDE_DOWN);

      auto* const gutterBox = dynamic_cast<Gtk::Box*>(revealer->get_next_sibling());
      REQUIRE(gutterBox != nullptr);
      CHECK(gutterBox->has_css_class("ao-detail-resize-grip"));

      auto* const handleWidget = gutterBox->get_first_child();
      REQUIRE(handleWidget != nullptr);
      auto* const handleButton = dynamic_cast<Gtk::Button*>(handleWidget);
      REQUIRE(handleButton != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(300, 400);
      emitClicked(*handleButton);
      CHECK(revealer->get_reveal_child() == false);

      auto* const paneSizer = revealer->get_child();
      REQUIRE(paneSizer != nullptr);

      int const expectedHeight = 180;
      auto const verticalMeasure = measureWidget(*paneSizer, Gtk::Orientation::VERTICAL);
      CHECK(verticalMeasure.minimum == expectedHeight);
      CHECK(verticalMeasure.natural == expectedHeight);
    }

    SECTION("collapsibleSplit invalid position falls back to default detail size")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(-1)};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const box = collapsibleSplitBox(*compPtr);

      REQUIRE(box != nullptr);

      auto* const workspace = box->get_first_child();
      REQUIRE(workspace != nullptr);

      auto* const gutterBox = workspace->get_next_sibling();
      REQUIRE(gutterBox != nullptr);

      auto* const revealer = dynamic_cast<Gtk::Revealer*>(gutterBox->get_next_sibling());
      REQUIRE(revealer != nullptr);

      auto* const paneSizer = revealer->get_child();
      REQUIRE(paneSizer != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};
      allocationHost.allocateChild(640, 300);
      int const expectedDefaultWidth = 50;
      auto const horizontalMeasure = measureWidget(*paneSizer, Gtk::Orientation::HORIZONTAL);
      CHECK(horizontalMeasure.minimum == expectedDefaultWidth);
      CHECK(horizontalMeasure.natural == expectedDefaultWidth);
    }

    SECTION("collapsibleSplit percent size follows later container allocations before manual resize")
    {
      auto doc = LayoutDocument{};
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.3};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const box = collapsibleSplitBox(*compPtr);

      REQUIRE(box != nullptr);

      auto* const workspace = box->get_first_child();
      REQUIRE(workspace != nullptr);

      auto* const gutterBox = workspace->get_next_sibling();
      REQUIRE(gutterBox != nullptr);

      auto* const revealer = dynamic_cast<Gtk::Revealer*>(gutterBox->get_next_sibling());
      REQUIRE(revealer != nullptr);

      auto* const paneSizer = revealer->get_child();
      REQUIRE(paneSizer != nullptr);

      auto allocationHost = AllocationHost{compPtr->widget()};

      allocationHost.allocateChild(834, 300);
      auto const firstMeasure = measureWidget(*paneSizer, Gtk::Orientation::HORIZONTAL);
      CHECK(firstMeasure.minimum == 250);
      CHECK(firstMeasure.natural == 250);

      allocationHost.allocateChild(836, 300);
      CHECK(measureWidget(*paneSizer, Gtk::Orientation::HORIZONTAL).minimum == 251);

      allocationHost.allocateChild(2000, 300);
      auto const secondMeasure = measureWidget(*paneSizer, Gtk::Orientation::HORIZONTAL);
      CHECK(secondMeasure.minimum == 600);
      CHECK(secondMeasure.natural == 600);
    }

    SECTION("collapsibleSplit drag callbacks apply threshold side axis floor and persistence")
    {
      struct DragVariant final
      {
        std::string_view id;
        std::string_view orientation;
        std::string_view collapseSide;
        double offsetX;
        double offsetY;
        std::int32_t expectedSize;
        bool persists;
      };

      auto constexpr kVariants = std::to_array<DragVariant>({
        {
          .id = "below-threshold",
          .orientation = "horizontal",
          .collapseSide = "end",
          .offsetX = 2.0,
          .offsetY = 200.0,
          .expectedSize = 180,
          .persists = false,
        },
        {
          .id = "horizontal-end",
          .orientation = "horizontal",
          .collapseSide = "end",
          .offsetX = 40.0,
          .offsetY = 200.0,
          .expectedSize = 140,
          .persists = true,
        },
        {
          .id = "horizontal-start",
          .orientation = "horizontal",
          .collapseSide = "start",
          .offsetX = 40.0,
          .offsetY = 200.0,
          .expectedSize = 220,
          .persists = true,
        },
        {
          .id = "vertical-end",
          .orientation = "vertical",
          .collapseSide = "end",
          .offsetX = 200.0,
          .offsetY = 40.0,
          .expectedSize = 140,
          .persists = true,
        },
        {
          .id = "vertical-start",
          .orientation = "vertical",
          .collapseSide = "start",
          .offsetX = 200.0,
          .offsetY = 40.0,
          .expectedSize = 220,
          .persists = true,
        },
        {
          .id = "minimum-floor",
          .orientation = "horizontal",
          .collapseSide = "end",
          .offsetX = 500.0,
          .offsetY = 200.0,
          .expectedSize = 50,
          .persists = true,
        },
        {
          .id = "maximum-size",
          .orientation = "horizontal",
          .collapseSide = "start",
          .offsetX = std::numeric_limits<std::int32_t>::max(),
          .offsetY = 0.0,
          .expectedSize = std::numeric_limits<std::int32_t>::max(),
          .persists = true,
        },
      });

      fixture.setComponentState("classic", LayoutComponentStateDocument{.preset = "classic"});

      for (auto const& variant : kVariants)
      {
        INFO(variant.id);
        auto doc = LayoutDocument{};
        doc.root.id = std::string{variant.id};
        doc.root.type = "collapsibleSplit";
        doc.root.props["orientation"] = LayoutValue{std::string{variant.orientation}};
        doc.root.props["collapseSide"] = LayoutValue{std::string{variant.collapseSide}};
        doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(180)};
        doc.root.props["revealed"] = LayoutValue{true};
        doc.root.children.push_back(LayoutNode{.type = "spacer"});
        doc.root.children.push_back(LayoutNode{.type = "spacer"});

        auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
        auto* const box = collapsibleSplitBox(*compPtr);
        REQUIRE(box != nullptr);
        auto* const gutterBox = ao::gtk::test::findWidgetByClass<Gtk::Box>(*box, "ao-detail-resize-grip");
        REQUIRE(gutterBox != nullptr);
        auto* const revealer = ao::gtk::test::findWidget<Gtk::Revealer>(*box);
        REQUIRE(revealer != nullptr);
        auto* const paneSizer = revealer->get_child();
        REQUIRE(paneSizer != nullptr);

        revealer->set_transition_duration(0);
        auto allocationHost = AllocationHost{compPtr->widget()};
        allocationHost.allocateChild(800, 600);
        auto windowFixture = ao::gtk::test::GtkWindowFixture{};
        windowFixture.mount(allocationHost);
        windowFixture.present();
        REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil([&] { return gutterBox->get_mapped(); }));
        REQUIRE(gutterBox->get_width() > 0);
        REQUIRE(gutterBox->get_height() > 0);
        REQUIRE(gutterBox->contains(
          static_cast<double>(gutterBox->get_width()) / 2.0, static_cast<double>(gutterBox->get_height()) / 2.0));
        REQUIRE((variant.orientation == "horizontal" ? paneSizer->get_width() : paneSizer->get_height()) == 180);

        auto const saveCountBeforeDrag = stateStore.saveCount();
        dragGutter(*box, *gutterBox, variant.offsetX, variant.offsetY);

        auto const axis =
          variant.orientation == "horizontal" ? Gtk::Orientation::HORIZONTAL : Gtk::Orientation::VERTICAL;
        auto const measure = measureWidget(*paneSizer, axis);
        CHECK(measure.minimum == variant.expectedSize);
        CHECK(measure.natural == variant.expectedSize);
        CHECK(stateStore.saveCount() == saveCountBeforeDrag + (variant.persists ? 1 : 0));

        if (variant.persists)
        {
          REQUIRE(stateStore.document().components.contains(variant.id));
          auto const& entry = stateStore.document().components.at(doc.root.id);
          CHECK(entry.state.at("size").as<std::int64_t>(-1) == variant.expectedSize);
          CHECK(entry.state.at("revealed").as<bool>(false));
        }
      }
    }
  }

  TEST_CASE("CollapsibleSplitComponent - allocated revealed pane enforces the minimum on both axes")
  {
    auto fixture = LayoutRuntimeFixture{};

    for (auto const& orientation : {std::string{"horizontal"}, std::string{"vertical"}})
    {
      for (auto const optPosition : std::array<std::optional<std::int64_t>, 5>{std::nullopt, -1, 0, 20, 180})
      {
        INFO("axis=" << orientation << " position=" << optPosition.value_or(-999));
        auto doc = LayoutDocument{};
        doc.root.type = "collapsibleSplit";
        doc.root.props["orientation"] = LayoutValue{orientation};
        doc.root.props["revealed"] = LayoutValue{true};

        if (optPosition)
        {
          doc.root.props["position"] = LayoutValue{*optPosition};
        }

        doc.root.children.push_back(LayoutNode{.type = "spacer"});
        doc.root.children.push_back(LayoutNode{.type = "spacer"});

        auto const compPtr = buildLayoutTree(fixture.context(), preparedLayout(doc));
        auto* const box = collapsibleSplitBox(*compPtr);
        REQUIRE(box != nullptr);
        auto* const revealer = ao::gtk::test::findWidget<Gtk::Revealer>(*box);
        REQUIRE(revealer != nullptr);
        revealer->set_transition_duration(0);
        auto* const paneSizer = revealer->get_child();
        REQUIRE(paneSizer != nullptr);

        auto windowFixture = ao::gtk::test::GtkWindowFixture{};
        windowFixture.window().set_default_size(800, 600);
        windowFixture.mount(compPtr->widget());
        windowFixture.present();
        REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil(
          [&] { return box->get_mapped() && box->get_width() >= 800 && box->get_height() >= 600; }));
        REQUIRE(revealer->get_reveal_child());
        REQUIRE(revealer->get_child_revealed());

        auto const extent = orientation == "horizontal" ? paneSizer->get_width() : paneSizer->get_height();
        auto const expectedExtent = static_cast<std::int32_t>(std::max<std::int64_t>(50, optPosition.value_or(0)));
        CHECK(extent == expectedExtent);
      }
    }
  }

  TEST_CASE("CollapsibleSplitComponent - restores guarded panel state")
  {
    auto stateStore = FakeLayoutComponentStateStore{};
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.layout_test", {}, "en", nullptr, &stateStore};
    auto& ctx = fixture.context();

    SECTION("a fixed pane fits a narrow window before and after promotion and recovers its preferred size")
    {
      auto const promoted = GENERATE(false, true);
      auto const request = GENERATE(std::string{}, std::string{"widthRequest"}, std::string{"heightRequest"});
      auto const spaced = request == "widthRequest" && GENERATE(false, true);
      CAPTURE(promoted, request, spaced);
      auto const vertical = request == "heightRequest";
      auto const axis = vertical ? Gtk::Orientation::VERTICAL : Gtk::Orientation::HORIZONTAL;
      auto const extent = [vertical](Gtk::Widget const& widget)
      { return vertical ? widget.get_height() : widget.get_width(); };
      auto doc = LayoutDocument{.root = LayoutNode{.id = "detail-split", .type = "collapsibleSplit"}};
      doc.root.props["orientation"] = LayoutValue{vertical ? "vertical" : "horizontal"};
      doc.root.props["collapseSide"] = LayoutValue{vertical ? "start" : "end"};
      doc.root.props["position"] = LayoutValue{std::int64_t{420}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.3};
      doc.root.props["revealed"] = LayoutValue{false};
      doc.root.children = {LayoutNode{.type = "spacer"}, LayoutNode{.type = "spacer"}};

      if (!request.empty())
      {
        auto& workspace = vertical ? doc.root.children.back() : doc.root.children.front();
        workspace.layout[request] = LayoutValue{std::int64_t{120}};
      }

      auto providerRegistration = utility::ScopedRegistration{};

      if (spaced)
      {
        doc.root.layout["cssClasses"] = LayoutValue{"ao-test-spaced-split"};
        auto& styles = GtkStyleRuntime::instance();
        auto const providerPtr = Gtk::CssProvider::create();
        providerPtr->load_from_data(R"(
          .ao-test-spaced-split > box { border-spacing: 8px; min-width: 300px; }
          .ao-test-spaced-split .ao-detail-handle { min-width: 12px; margin: 0; padding: 0; border: 0; }
          .ao-test-spaced-split .ao-detail-handle image { -gtk-icon-size: 12px; margin: 0; padding: 0; }
        )");
        providerRegistration = utility::ScopedRegistration{
          [&fixture, &styles, providerPtr] { styles.removeProviderForDisplayOf(fixture.window(), providerPtr); }};
        styles.addProviderForDisplayOf(fixture.window(), providerPtr, GTK_STYLE_PROVIDER_PRIORITY_USER);
      }

      auto state = LayoutComponentStateDocument{.preset = "classic"};
      state.components["detail-split"] = LayoutComponentStateEntry{
        .type = "collapsibleSplit",
        .stateVersion = kStateEntryVersion,
        .baselineHash = componentBaselineHash(doc.root),
        .state = {{"size", LayoutValue{std::int64_t{900}}}, {"revealed", LayoutValue{true}}},
      };

      if (promoted)
      {
        auto promotionRes = promotePanelSizeDefaults(doc, state);
        REQUIRE(promotionRes);
        REQUIRE(*promotionRes);
        doc = std::move((*promotionRes)->layout);
        state = std::move((*promotionRes)->componentState);
        REQUIRE(doc.root.propertyOr<std::int64_t>("position", -1) == 900);
        REQUIRE_FALSE(state.components.at(doc.root.id).state.contains("size"));
      }

      fixture.setComponentState("classic", state);

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const box = collapsibleSplitBox(*compPtr);

      REQUIRE(box != nullptr);

      auto* const revealer = ao::gtk::test::findWidget<Gtk::Revealer>(*box);
      REQUIRE(revealer != nullptr);
      auto* const paneSizer = revealer->get_child();
      REQUIRE(paneSizer != nullptr);
      auto* const gutter = ao::gtk::test::findWidgetByClass<Gtk::Box>(*box, "ao-detail-resize-grip");
      REQUIRE(gutter != nullptr);

      revealer->set_transition_duration(0);
      REQUIRE(revealer->get_reveal_child());
      auto windowFixture = ao::gtk::test::GtkWindowFixture{};
      auto& window = windowFixture.window();
      auto const grow = [&](std::int32_t size)
      {
        window.set_size_request(vertical ? -1 : size, vertical ? size : -1);
        REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil([&] { return extent(*box) >= size; }));
      };
      window.set_decorated(false);
      window.set_default_size(300, 300);
      windowFixture.mount(compPtr->widget());
      auto const initial = measureWidget(*paneSizer, axis);
      CHECK(initial.minimum == 50);
      CHECK(initial.natural == 50);
      CHECK(measureWidget(compPtr->widget(), axis).minimum <= 300);

      windowFixture.present();
      REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil([&] { return paneSizer->get_mapped() && extent(*paneSizer) > 0; }));
      CHECK(extent(*box) == 300);

      if (request.empty())
      {
        CHECK(extent(*paneSizer) == 238);
      }
      else if (spaced)
      {
        REQUIRE(extent(*gutter) == 12);
        CHECK(extent(*paneSizer) == 152);
        grow(400);
        CHECK(extent(*paneSizer) == 252);
        CHECK(measureWidget(*box, axis).minimum == 400);
      }
      else
      {
        CHECK(extent(*paneSizer) + extent(*gutter) == 180);
        grow(400);
        CHECK(measureWidget(*box, axis).minimum == 400);
        CHECK(extent(*paneSizer) + extent(*gutter) == 280);
      }

      auto* const toggle = ao::gtk::test::findWidget<Gtk::Button>(*gutter);
      REQUIRE(toggle != nullptr);
      emitClicked(*toggle);
      auto const& saved = stateStore.document().components.at(doc.root.id).state;
      CHECK_FALSE(saved.at("revealed").as<bool>(true));
      CHECK(saved.at("size").as<std::int64_t>(-1) == 900);

      grow(1100);
      emitClicked(*toggle);
      REQUIRE(
        ao::gtk::test::tryPumpGtkEventsUntil([&] { return paneSizer->get_mapped() && extent(*paneSizer) == 900; }));

      dragGutter(*box, *gutter, vertical ? 0.0 : 3.0, vertical ? -3.0 : 0.0);
      grow(1200);
      CHECK(extent(*paneSizer) == 897);
      CHECK(stateStore.document().components.at(doc.root.id).state.at("size").as<std::int64_t>(-1) == 897);
    }

    SECTION("a malformed size preserves the reveal flag and cannot freeze a percentage pane")
    {
      auto doc = LayoutDocument{};
      doc.root.id = "detail-split";
      doc.root.type = "collapsibleSplit";
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};
      doc.root.children = {LayoutNode{.type = "spacer"}, LayoutNode{.type = "spacer"}};

      for (auto const& size : {
             LayoutValue{true},
             LayoutValue{std::string{"320"}},
             LayoutValue{310.0},
             LayoutValue{320.75},
             LayoutValue{std::int64_t{0}},
             LayoutValue{std::int64_t{-1}},
             LayoutValue{(std::int64_t{1} << 32) + 320},
           })
      {
        CAPTURE(size.asString());
        auto state = LayoutComponentStateDocument{.preset = "classic"};
        state.components[doc.root.id] = LayoutComponentStateEntry{
          .type = doc.root.type,
          .baselineHash = componentBaselineHash(doc.root),
          .state = {{"size", size}, {"revealed", LayoutValue{false}}},
        };
        fixture.setComponentState("classic", state);
        auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
        auto* const box = collapsibleSplitBox(*compPtr);
        REQUIRE(box != nullptr);
        auto* const revealer = endSideCollapsibleRevealer(*box);
        REQUIRE(revealer != nullptr);
        REQUIRE_FALSE(revealer->get_reveal_child());
        auto* const toggle = endSideCollapsibleToggle(*box);
        REQUIRE(toggle != nullptr);
        auto const saves = stateStore.saveCount();
        emitClicked(*toggle);
        REQUIRE(stateStore.saveCount() == saves + 1);
        auto allocationHost = AllocationHost{compPtr->widget()};
        allocationHost.allocateChild(1000, 400);
        REQUIRE(revealer->get_child() != nullptr);
        CHECK(measureWidget(*revealer->get_child(), Gtk::Orientation::HORIZONTAL).minimum == 250);
        allocationHost.allocateChild(1200, 400);
        CHECK(measureWidget(*revealer->get_child(), Gtk::Orientation::HORIZONTAL).minimum == 300);
        auto const& saved = stateStore.document().components.at(doc.root.id).state;
        CHECK(saved.at("revealed").as<bool>(false));
        CHECK_FALSE(saved.contains("size"));
      }
    }

    SECTION("collapsibleSplit persisted revealed restores only with matching baseline")
    {
      auto doc = LayoutDocument{};
      doc.root.id = "detail-split";
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(180)};
      doc.root.props["revealed"] = LayoutValue{true};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto state = LayoutComponentStateDocument{.preset = "classic"};
      state.components["detail-split"] = LayoutComponentStateEntry{
        .type = "collapsibleSplit",
        .stateVersion = kStateEntryVersion,
        .baselineHash = componentBaselineHash(doc.root),
        .state = {{"size", LayoutValue{std::int64_t{320}}}, {"revealed", LayoutValue{false}}},
      };
      fixture.setComponentState("classic", state);

      auto const restoredPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const restoredBox = collapsibleSplitBox(*restoredPtr);
      REQUIRE(restoredBox != nullptr);

      auto* const restoredRevealer = endSideCollapsibleRevealer(*restoredBox);
      REQUIRE(restoredRevealer != nullptr);
      CHECK(restoredRevealer->get_reveal_child() == false);

      std::int32_t expectedWidth = 180;

      SECTION("a stale baseline discards the entry")
      {
        state.components["detail-split"].baselineHash = "stale";
      }

      SECTION("a malformed reveal flag preserves the matching size")
      {
        state.components["detail-split"].state["revealed"] = LayoutValue{std::string{"false"}};
        expectedWidth = 320;
      }

      fixture.setComponentState("classic", state);

      auto const fallbackPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const fallbackBox = collapsibleSplitBox(*fallbackPtr);
      REQUIRE(fallbackBox != nullptr);

      auto* const fallbackRevealer = endSideCollapsibleRevealer(*fallbackBox);
      REQUIRE(fallbackRevealer != nullptr);
      CHECK(fallbackRevealer->get_reveal_child());
      auto allocationHost = AllocationHost{fallbackPtr->widget()};
      allocationHost.allocateChild(1000, 400);
      REQUIRE(fallbackRevealer->get_child() != nullptr);
      CHECK(measureWidget(*fallbackRevealer->get_child(), Gtk::Orientation::HORIZONTAL).minimum == expectedWidth);
    }
  }

  TEST_CASE("CollapsibleSplitComponent - persists current state and fences retired generations")
  {
    auto stateStore = FakeLayoutComponentStateStore{};
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.layout_test", {}, "en", nullptr, &stateStore};
    auto& ctx = fixture.context();

    SECTION("toggling a percentage pane preserves its sizing mode across a rebuild")
    {
      fixture.setComponentState("classic", LayoutComponentStateDocument{.preset = "classic"});
      auto doc = LayoutDocument{};
      doc.root.id = "detail-split";
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["initialPositionPercent"] = LayoutValue{0.25};
      doc.root.children = {LayoutNode{.type = "spacer"}, LayoutNode{.type = "spacer"}};

      auto const dragged = GENERATE(false, true);
      CAPTURE(dragged);
      auto const expectedWidth = dragged ? 210 : 400;
      {
        auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
        auto* const box = collapsibleSplitBox(*compPtr);
        REQUIRE(box != nullptr);
        auto* const toggle = endSideCollapsibleToggle(*box);
        REQUIRE(toggle != nullptr);
        auto* const revealer = endSideCollapsibleRevealer(*box);
        REQUIRE(revealer != nullptr);
        revealer->set_transition_duration(0);
        auto allocationHost = AllocationHost{compPtr->widget()};
        allocationHost.allocateChild(1000, 400);
        REQUIRE(revealer->get_child() != nullptr);
        REQUIRE(measureWidget(*revealer->get_child(), Gtk::Orientation::HORIZONTAL).minimum == 250);

        if (dragged)
        {
          auto windowFixture = ao::gtk::test::GtkWindowFixture{};
          windowFixture.mount(allocationHost);
          windowFixture.present();
          auto* const gutter = ao::gtk::test::findWidgetByClass<Gtk::Box>(*box, "ao-detail-resize-grip");
          REQUIRE(gutter != nullptr);
          REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil([&] { return gutter->get_mapped(); }));
          REQUIRE(revealer->get_child()->get_width() == 250);
          dragGutter(*box, *gutter, 40.0, 0.0);
          windowFixture.unmount();
          allocationHost.allocateChild(1200, 400);
          CHECK(measureWidget(*revealer->get_child(), Gtk::Orientation::HORIZONTAL).minimum == expectedWidth);
        }

        emitClicked(*toggle);
        auto const& saved = stateStore.document().components.at(doc.root.id).state;
        CHECK_FALSE(saved.at("revealed").as<bool>(true));
        REQUIRE(saved.contains("size") == dragged);

        if (dragged)
        {
          CHECK(saved.at("size").as<std::int64_t>(-1) == expectedWidth);
        }

        emitClicked(*toggle);
        CHECK(stateStore.document().components.at(doc.root.id).state.at("revealed").as<bool>(false));
      }

      fixture.setComponentState("classic", stateStore.document());
      auto const rebuiltPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const rebuilt = ao::gtk::test::findWidget<Gtk::Revealer>(rebuiltPtr->widget());
      REQUIRE(rebuilt != nullptr);
      REQUIRE(rebuilt->get_child() != nullptr);
      auto allocationHost = AllocationHost{rebuiltPtr->widget()};
      allocationHost.allocateChild(1600, 400);
      CHECK(measureWidget(*rebuilt->get_child(), Gtk::Orientation::HORIZONTAL).minimum == expectedWidth);
    }

    SECTION("collapsibleSplit toggle persists revealed state and current size")
    {
      fixture.setComponentState("classic", LayoutComponentStateDocument{.preset = "classic"});

      auto doc = LayoutDocument{};
      doc.root.id = "detail-split";
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(180)};
      doc.root.props["revealed"] = LayoutValue{true};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const box = collapsibleSplitBox(*compPtr);
      REQUIRE(box != nullptr);

      auto* const handleButton = endSideCollapsibleToggle(*box);
      REQUIRE(handleButton != nullptr);

      emitClicked(*handleButton);

      CHECK(stateStore.saveCount() == 1);
      REQUIRE(stateStore.document().components.contains("detail-split"));
      auto const& entry = stateStore.document().components.at("detail-split");
      CHECK(entry.type == "collapsibleSplit");
      CHECK(entry.baselineHash == componentBaselineHash(doc.root));
      CHECK_FALSE(entry.state.at("revealed").as<bool>(true));
      CHECK(entry.state.at("size").as<std::int64_t>(-1) == 180);
    }

    SECTION("collapsibleSplit edit mode toggle does not persist runtime state")
    {
      fixture.setComponentState("classic", LayoutComponentStateDocument{.preset = "classic"}, true);

      auto doc = LayoutDocument{};
      doc.root.id = "detail-split";
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(180)};
      doc.root.props["revealed"] = LayoutValue{true};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
      auto* const box = collapsibleSplitBox(*compPtr);
      REQUIRE(box != nullptr);

      auto* const handleButton = endSideCollapsibleToggle(*box);
      REQUIRE(handleButton != nullptr);

      emitClicked(*handleButton);

      CHECK(stateStore.saveCount() == 0);
      CHECK(stateStore.document().components.empty());
    }

    SECTION("collapsibleSplit ignores state writes after context generation advances")
    {
      fixture.setComponentState("classic", LayoutComponentStateDocument{.preset = "classic"});

      auto doc = LayoutDocument{};
      doc.root.id = "detail-split";
      doc.root.type = "collapsibleSplit";
      doc.root.props["orientation"] = LayoutValue{std::string{"horizontal"}};
      doc.root.props["position"] = LayoutValue{static_cast<std::int64_t>(180)};
      doc.root.props["revealed"] = LayoutValue{true};

      doc.root.children.push_back(LayoutNode{.type = "spacer"});
      doc.root.children.push_back(LayoutNode{.type = "spacer"});

      {
        auto const compPtr = buildLayoutTree(ctx, preparedLayout(doc));
        auto* const box = collapsibleSplitBox(*compPtr);
        REQUIRE(box != nullptr);

        auto* const handleButton = endSideCollapsibleToggle(*box);
        REQUIRE(handleButton != nullptr);

        fixture.advanceGeneration();
        emitClicked(*handleButton);
      }

      CHECK(stateStore.saveCount() == 0);
      CHECK(stateStore.document().components.empty());
    }
  }

  TEST_CASE("CollapsibleSplitComponent - toggle accessibility copy follows the selected locale")
  {
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.collapsible_localization_test", {}, "de-DE"};
    auto& ctx = fixture.context();
    auto doc = LayoutDocument{};
    doc.root.type = "collapsibleSplit";
    doc.root.props["revealed"] = LayoutValue{false};
    doc.root.children.push_back(LayoutNode{.type = "spacer"});
    doc.root.children.push_back(LayoutNode{.type = "spacer"});

    auto const componentPtr = buildLayoutTree(ctx, preparedLayout(doc));
    auto* const box = collapsibleSplitBox(*componentPtr);
    REQUIRE(box != nullptr);
    auto* const toggle = endSideCollapsibleToggle(*box);
    REQUIRE(toggle != nullptr);
    CHECK(hasAccessibleLabel(*toggle, "Bereich ausklappen"));

    emitClicked(*toggle);
    CHECK(hasAccessibleLabel(*toggle, "Bereich einklappen"));
  }
} // namespace ao::gtk::layout::test
