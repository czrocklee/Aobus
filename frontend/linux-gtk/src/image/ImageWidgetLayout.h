// SPDX-License-Identifier: MIT

#pragma once

#include <gtkmm/widget.h>

#include <cstdint>

namespace ao::gtk
{
  void measureImageWidgetForSquareAllocation(Gtk::Widget const& imageWidget, std::int32_t side);
} // namespace ao::gtk
