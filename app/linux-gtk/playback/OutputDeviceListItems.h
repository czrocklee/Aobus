// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>

#include <glibmm/object.h>
#include <glibmm/refptr.h>

namespace ao::gtk
{
  class OutputDeviceRowItem final : public Glib::Object
  {
  public:
    static Glib::RefPtr<OutputDeviceRowItem> create(uimodel::OutputDeviceRow row);
    uimodel::OutputDeviceRow const& row() const;

  private:
    explicit OutputDeviceRowItem(uimodel::OutputDeviceRow row);

    uimodel::OutputDeviceRow _row;
  };
} // namespace ao::gtk
