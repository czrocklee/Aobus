// SPDX-License-Identifier: MIT

#pragma once

#include <ao/uimodel/layout/document/LayoutNode.h>

#include <gtkmm/widget.h>

namespace ao::gtk::layout
{
  void applyCommonProps(Gtk::Widget& widget, uimodel::LayoutNode const& node);
}
