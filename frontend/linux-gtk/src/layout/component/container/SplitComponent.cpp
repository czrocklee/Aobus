// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/component/container/AllocationObserver.h"
#include "linux-gtk/layout/component/container/SplitSizing.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/shell/LayoutSession.h>

#include <glibmm/main.h>
#include <gtkmm/enums.h>
#include <gtkmm/label.h>
#include <gtkmm/paned.h>
#include <gtkmm/widget.h>
#include <sigc++/connection.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace ao::gtk::layout
{
  using namespace uimodel;
  namespace
  {
    constexpr auto kSplitPositionSaveDelay = std::chrono::milliseconds{150};

    class SplitComponent final : public LayoutComponent
    {
    public:
      SplitComponent(LayoutBuildContext& ctx, LayoutNode const& node)
        : _state{ctx.session.stateFor(ctx.buildSnapshot, ctx.surface, node)}
      {
        if (node.children.size() != 2)
        {
          _errorPtr = std::make_unique<Gtk::Label>();
          _errorPtr->set_markup(
            "<span foreground='red'><b>[Layout Error]</b> split requires exactly 2 children</span>");
          _errorPtr->add_css_class("ao-layout-error");
          return;
        }

        auto orientation = Gtk::Orientation::VERTICAL;

        if (node.propertyOr<std::string>(kOrientationProp, "") == "horizontal")
        {
          orientation = Gtk::Orientation::HORIZONTAL;
        }

        _paned.set_orientation(orientation);
        _allocationRoot.setChild(_paned);

        _startChildPtr = ctx.registry.create(ctx, node.children[0]);
        _paned.set_start_child(_startChildPtr->widget());

        _endChildPtr = ctx.registry.create(ctx, node.children[1]);
        _paned.set_end_child(_endChildPtr->widget());

        _paned.set_resize_start_child(node.propertyOr<bool>("resizeStart", true));
        _paned.set_shrink_start_child(node.propertyOr<bool>("shrinkStart", false));
        _paned.set_resize_end_child(node.propertyOr<bool>("resizeEnd", true));
        _paned.set_shrink_end_child(node.propertyOr<bool>("shrinkEnd", false));

        if (auto const& optState = _state.restored(); optState)
        {
          _optInitialPercent = restoredSplitPercent(*optState);
        }

        if (!_optInitialPercent)
        {
          if (auto const position = node.propertyOr<std::int64_t>("position", -1);
              position >= 0 && std::in_range<std::int32_t>(position))
          {
            _paned.set_position(static_cast<std::int32_t>(position));
          }
          else if (auto const it = node.props.find("initialPositionPercent"); it != node.props.end())
          {
            _optInitialPercent = it->second.as<double>(0.0);
          }
        }

        _allocationRoot.setAllocatedCallback(
          [this, orientation](std::int32_t width, std::int32_t height)
          { onAllocate(orientation == Gtk::Orientation::HORIZONTAL ? width : height); });
        _positionChangedConn = _paned.property_position().signal_changed().connect([this] { schedulePositionSave(); });
      }

      ~SplitComponent() override
      {
        if (_saveDebounceConn.connected())
        {
          _saveDebounceConn.disconnect();
          _state.flush();
        }

        _positionChangedConn.disconnect();
        _allocationRoot.setAllocatedCallback({});
        _allocationRoot.clearChild();
      }

      SplitComponent(SplitComponent const&) = delete;
      SplitComponent& operator=(SplitComponent const&) = delete;
      SplitComponent(SplitComponent&&) = delete;
      SplitComponent& operator=(SplitComponent&&) = delete;

      Gtk::Widget& widget() override
      {
        return (_errorPtr != nullptr) ? static_cast<Gtk::Widget&>(*_errorPtr)
                                      : static_cast<Gtk::Widget&>(_allocationRoot);
      }

    private:
      void onAllocate(std::int32_t total)
      {
        auto const previousAxis = std::exchange(_allocatedAxis, total);

        if (total <= 0)
        {
          return;
        }

        if (_optInitialPercent)
        {
          _paned.set_position(splitPosition(total, *_optInitialPercent));
          _optInitialPercent.reset();
        }
        else if (_saveDebounceConn.connected() && total != previousAxis)
        {
          // GTK can resize the end pane without notifying a change to the handle's pixel position.
          stagePosition();
        }
      }

      void stagePosition()
      {
        auto const percent = std::clamp(static_cast<double>(_paned.get_position()) / _allocatedAxis, 0.0, 1.0);
        _state.stage({{"positionPercent", LayoutValue{percent}}});
      }

      void schedulePositionSave()
      {
        if (_optInitialPercent || _allocatedAxis <= 0 || !_state.canWrite())
        {
          return;
        }

        stagePosition();
        _saveDebounceConn.disconnect();
        _saveDebounceConn = Glib::signal_timeout().connect(
          [this]
          {
            _state.flush();
            return false;
          },
          kSplitPositionSaveDelay.count());
      }

      uimodel::ComponentStateBinding _state;
      AllocationObserver _allocationRoot;
      Gtk::Paned _paned;
      sigc::connection _positionChangedConn;
      sigc::connection _saveDebounceConn;
      std::int32_t _allocatedAxis = 0;
      std::optional<double> _optInitialPercent;
      std::unique_ptr<Gtk::Label> _errorPtr;
      std::unique_ptr<LayoutComponent> _startChildPtr;
      std::unique_ptr<LayoutComponent> _endChildPtr;
    };

    std::unique_ptr<LayoutComponent> createSplit(LayoutBuildContext& ctx, LayoutNode const& node)
    {
      return std::make_unique<SplitComponent>(ctx, node);
    }
  } // namespace

  void registerSplitComponent(ComponentRegistry& registry)
  {
    // Everything past the axis is a Gtk::Paned setting: where the handle rests
    // and how each pane answers a resize.
    registry.registerSharedComponent(
      kSplitComponentType,
      {
        .properties =
          {
            {
              .name = "position",
              .kind = PropertyKind::Int,
              .label = "Position",
              .defaultValue = LayoutValue{static_cast<std::int64_t>(-1)},
            },
            {
              .name = "initialPositionPercent",
              .kind = PropertyKind::Double,
              .label = "Initial Position (%)",
              .defaultValue = LayoutValue{0.0},
            },
            {
              .name = "resizeStart",
              .kind = PropertyKind::Bool,
              .label = "Resize Start",
              .defaultValue = LayoutValue{true},
            },
            {
              .name = "shrinkStart",
              .kind = PropertyKind::Bool,
              .label = "Shrink Start",
              .defaultValue = LayoutValue{false},
            },
            {.name = "resizeEnd", .kind = PropertyKind::Bool, .label = "Resize End", .defaultValue = LayoutValue{true}},
            {
              .name = "shrinkEnd",
              .kind = PropertyKind::Bool,
              .label = "Shrink End",
              .defaultValue = LayoutValue{false},
            },
          },
      },
      createSplit);
  }
} // namespace ao::gtk::layout
