// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/track/LibraryTrackCountLabel.h"
#include <ao/Contract.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/uimodel/layout/document/LayoutNode.h>

#include <gtkmm/widget.h>

#include <memory>
#include <utility>

namespace ao::gtk::layout
{
  using namespace uimodel;
  namespace
  {
    rt::TrackSourceLease acquireAllTracks(rt::TrackSourceCache& sources)
    {
      auto res = sources.acquire(rt::kAllTracksListId);

      AO_INVARIANT(res, "Failed to acquire All Tracks list");

      return std::move(*res);
    }

    class LibraryTrackCountComponent final : public LayoutComponent
    {
    public:
      LibraryTrackCountComponent(rt::TrackSourceCache& sources, i18n::MessageCatalog const& textCatalog)
        : _widget{acquireAllTracks(sources), textCatalog}
      {
      }

      Gtk::Widget& widget() override { return _widget.widget(); }

    private:
      LibraryTrackCountLabel _widget;
    };
  } // namespace

  void registerLibraryTrackCountComponent(ComponentRegistry& registry,
                                          rt::TrackSourceCache& sources,
                                          i18n::MessageCatalog const& textCatalog)
  {
    registry.registerSharedComponent(
      "status.trackCount",
      [&sources, textCatalog](LayoutBuildContext const& /*ctx*/, LayoutNode const& /*node*/)
      { return std::make_unique<LibraryTrackCountComponent>(sources, textCatalog); });
  }
} // namespace ao::gtk::layout
