// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/playback/OutputDeviceListItems.h"

#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>

#include <glibmm/objectbase.h>
#include <glibmm/refptr.h>

#include <utility>

namespace ao::gtk
{
  OutputDeviceRowItem::OutputDeviceRowItem(uimodel::OutputDeviceRow row)
    : Glib::ObjectBase{"OutputDeviceRowItem"}, _row{std::move(row)}
  {
  }

  Glib::RefPtr<OutputDeviceRowItem> OutputDeviceRowItem::create(uimodel::OutputDeviceRow row)
  {
    return Glib::make_refptr_for_instance<OutputDeviceRowItem>(new OutputDeviceRowItem{std::move(row)});
  }

  uimodel::OutputDeviceRow const& OutputDeviceRowItem::row() const
  {
    return _row;
  }
} // namespace ao::gtk
