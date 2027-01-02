// SPDX-License-Identifier: MIT

#include "linux-gtk/image/ImageWidgetLayout.h"

#include "linux-gtk/common/WidgetMeasure.h"

#include <gtkmm/enums.h>
#include <gtkmm/widget.h>

#include <cstdint>

namespace ao::gtk
{
  void measureImageWidgetForSquareAllocation(Gtk::Widget const& imageWidget, std::int32_t side)
  {
    measureWidget(imageWidget, Gtk::Orientation::HORIZONTAL, -1);
    measureWidget(imageWidget, Gtk::Orientation::VERTICAL, side);
  }
} // namespace ao::gtk
