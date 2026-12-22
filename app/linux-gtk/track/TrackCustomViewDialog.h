// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "linux-gtk/app/AppDialog.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/uimodel/library/presentation/CustomPresentationEditorModel.h>

#include <gtkmm/dropdown.h>
#include <gtkmm/entry.h>
#include <gtkmm/listbox.h>
#include <gtkmm/window.h>

#include <string_view>

namespace ao::gtk
{
  class TrackCustomViewDialog final : public AppDialog
  {
  public:
    TrackCustomViewDialog(Gtk::Window& parent,
                          i18n::MessageCatalog textCatalog,
                          rt::TrackPresentationSpec const& initialSpec,
                          std::string_view initialLabel);

    rt::CustomTrackPresentationPreset collectState();

  private:
    void buildUi();
    void populateFromSpec(rt::TrackPresentationSpec const& spec, std::string_view label);

    void rebuildSortList();
    void rebuildVisibleFieldsList();

    Gtk::Entry _nameEntry;
    Gtk::DropDown _groupDropdown;
    Gtk::ListBox _sortTermsList;
    Gtk::ListBox _visibleFieldsList;

    i18n::MessageCatalog _textCatalog;
    uimodel::CustomPresentationEditorModel _model;
  };
} // namespace ao::gtk
