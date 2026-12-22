// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "linux-gtk/track/TrackRowObject.h"
#include "linux-gtk/track/TrackRowPathDemand.h"
#include <ao/Error.h>
#include <ao/rt/TrackField.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <glibmm/refptr.h>
#include <gtkmm/signallistitemfactory.h>

#include <functional>
#include <string>

namespace ao::gtk
{
  class TrackListModel;

  using MetadataEditSessionFn =
    std::function<Result<uimodel::TrackAuthoringSession>(Glib::RefPtr<TrackRowObject> const& rowPtr)>;
  using MetadataCommitFn = std::function<void(Glib::RefPtr<TrackRowObject> const& rowPtr,
                                              rt::TrackField field,
                                              std::string newValue,
                                              uimodel::TrackAuthoringSession& session)>;

  /**
   * Setup subscribes once to model playing changes; bind observes the bound row's fields; unbind disconnects the field
   * observer, retires any edit session, and releases the row.
   *
   * viewPathDemand is the view generation's demand for non-FilePath cells.
   * FilePath cells always require a path attempt, even if the row is cached.
   */
  Glib::RefPtr<Gtk::SignalListItemFactory> buildColumnFactory(
    rt::TrackField field,
    MetadataEditSessionFn const& beginEditSession,
    MetadataCommitFn const& commitFn,
    TrackListModel& model,
    TrackRowPathDemand viewPathDemand = TrackRowPathDemand::NoRequest);
} // namespace ao::gtk
