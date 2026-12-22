// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/layout/runtime/ComponentInteractionController.h"

#include "linux-gtk/layout/runtime/ActionBinder.h"
#include "linux-gtk/layout/runtime/ActionRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>

#include <gdk/gdk.h>
#include <gtkmm/button.h>
#include <gtkmm/gestureclick.h>
#include <gtkmm/gesturelongpress.h>

#include <cstdint>

namespace ao::gtk::layout
{
  namespace
  {
    constexpr double kLongPressDelayFactor = 2.0;
  }

  ComponentInteractionController::ComponentInteractionController() = default;

  ComponentInteractionController::~ComponentInteractionController()
  {
    detach();
  }

  void ComponentInteractionController::attach(LayoutBuildContext& ctx,
                                              uimodel::LayoutNode const& node,
                                              Gtk::Widget& target,
                                              uimodel::ComponentSchema const& schema)
  {
    detach();
    _target = &target;
    auto const binder = ActionBinder{ctx.actionRegistry, ctx.parentWindow};

    attachPrimaryClick(node, target, schema, binder);
    attachSecondaryClick(node, target, schema, binder);
    attachPrimaryLongPress(node, target, schema, binder);
    attachSecondaryLongPress(node, target, schema, binder);
  }

  void ComponentInteractionController::detach()
  {
    _primaryClickConn.disconnect();
    _secondaryClickConn.disconnect();
    _primaryLongPressConn.disconnect();
    _secondaryLongPressConn.disconnect();

    if (_target != nullptr)
    {
      if (_secondaryClickGesturePtr)
      {
        _target->remove_controller(_secondaryClickGesturePtr);
      }

      if (_primaryLongPressGesturePtr)
      {
        _target->remove_controller(_primaryLongPressGesturePtr);
      }

      if (_secondaryLongPressGesturePtr)
      {
        _target->remove_controller(_secondaryLongPressGesturePtr);
      }
    }

    _target = nullptr;
    _secondaryClickGesturePtr = nullptr;
    _primaryLongPressGesturePtr = nullptr;
    _secondaryLongPressGesturePtr = nullptr;
    _primaryClick = {};
    _secondaryClick = {};
    _primaryLongPress = {};
    _secondaryLongPress = {};
    _primaryLongPressHandled = false;
    _secondaryLongPressHandled = false;
  }

  void ComponentInteractionController::attachPrimaryClick(uimodel::LayoutNode const& node,
                                                          Gtk::Widget& target,
                                                          uimodel::ComponentSchema const& schema,
                                                          ActionBinder const& binder)
  {
    if (!schema.accepts(uimodel::ActionSlot::PrimaryClick))
    {
      return;
    }

    _primaryClick = binder.bind(node, schema, uimodel::ActionSlot::PrimaryClick, target);

    if (!_primaryClick)
    {
      return;
    }

    if (auto* const button = dynamic_cast<Gtk::Button*>(&target); button != nullptr)
    {
      _primaryClickConn = button->signal_clicked().connect(
        [this]
        {
          if (_primaryLongPressHandled)
          {
            _primaryLongPressHandled = false;
            return;
          }

          if (_primaryClick)
          {
            auto const action = _primaryClick;
            action();
          }
        });
    }
  }

  void ComponentInteractionController::attachSecondaryClick(uimodel::LayoutNode const& node,
                                                            Gtk::Widget& target,
                                                            uimodel::ComponentSchema const& schema,
                                                            ActionBinder const& binder)
  {
    if (!schema.accepts(uimodel::ActionSlot::SecondaryClick))
    {
      return;
    }

    _secondaryClick = binder.bind(node, schema, uimodel::ActionSlot::SecondaryClick, target);

    if (!_secondaryClick)
    {
      return;
    }

    _secondaryClickGesturePtr = Gtk::GestureClick::create();
    _secondaryClickGesturePtr->set_button(GDK_BUTTON_SECONDARY);
    _secondaryClickConn = _secondaryClickGesturePtr->signal_released().connect(
      [this](std::int32_t /*n_press*/, double /*x*/, double /*y*/)
      {
        if (_secondaryLongPressHandled)
        {
          _secondaryLongPressHandled = false;
          return;
        }

        if (_secondaryClick)
        {
          auto const action = _secondaryClick;
          action();
        }
      });
    target.add_controller(_secondaryClickGesturePtr);
  }

  void ComponentInteractionController::attachPrimaryLongPress(uimodel::LayoutNode const& node,
                                                              Gtk::Widget& target,
                                                              uimodel::ComponentSchema const& schema,
                                                              ActionBinder const& binder)
  {
    if (!schema.accepts(uimodel::ActionSlot::PrimaryLongPress))
    {
      return;
    }

    _primaryLongPress = binder.bind(node, schema, uimodel::ActionSlot::PrimaryLongPress, target);

    if (!_primaryLongPress)
    {
      return;
    }

    _primaryLongPressGesturePtr = Gtk::GestureLongPress::create();
    _primaryLongPressGesturePtr->set_button(GDK_BUTTON_PRIMARY);
    _primaryLongPressGesturePtr->set_delay_factor(kLongPressDelayFactor);
    _primaryLongPressConn = _primaryLongPressGesturePtr->signal_pressed().connect(
      [this](double /*x*/, double /*y*/)
      {
        _primaryLongPressHandled = true;

        if (_primaryLongPress)
        {
          auto const action = _primaryLongPress;
          action();
        }
      });
    target.add_controller(_primaryLongPressGesturePtr);
  }

  void ComponentInteractionController::attachSecondaryLongPress(uimodel::LayoutNode const& node,
                                                                Gtk::Widget& target,
                                                                uimodel::ComponentSchema const& schema,
                                                                ActionBinder const& binder)
  {
    if (!schema.accepts(uimodel::ActionSlot::SecondaryLongPress))
    {
      return;
    }

    _secondaryLongPress = binder.bind(node, schema, uimodel::ActionSlot::SecondaryLongPress, target);

    if (!_secondaryLongPress)
    {
      return;
    }

    _secondaryLongPressGesturePtr = Gtk::GestureLongPress::create();
    _secondaryLongPressGesturePtr->set_button(GDK_BUTTON_SECONDARY);
    _secondaryLongPressGesturePtr->set_delay_factor(kLongPressDelayFactor);
    _secondaryLongPressConn = _secondaryLongPressGesturePtr->signal_pressed().connect(
      [this](double /*x*/, double /*y*/)
      {
        _secondaryLongPressHandled = true;

        if (_secondaryLongPress)
        {
          auto const action = _secondaryLongPress;
          action();
        }
      });
    target.add_controller(_secondaryLongPressGesturePtr);
  }
} // namespace ao::gtk::layout
