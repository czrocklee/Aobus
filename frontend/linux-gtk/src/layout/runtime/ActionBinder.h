// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>

#include <functional>

namespace Gtk
{
  class Widget;
  class Window;
}

namespace ao::gtk::layout
{
  class ActionRegistry;
  struct LayoutBuildContext;

  class ActionBinder final
  {
  public:
    ActionBinder(ActionRegistry const& registry, Gtk::Window& parentWindow);

    /** The caller must ensure @p anchorWidget outlives the returned function. */
    std::function<void()> bind(uimodel::LayoutNode const& node,
                               uimodel::ComponentSchema const& schema,
                               uimodel::ActionSlot slot,
                               Gtk::Widget& anchorWidget) const;

  private:
    ActionRegistry const& _registry;
    Gtk::Window& _parentWindow;
  };
} // namespace ao::gtk::layout
