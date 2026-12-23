// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "linux-gtk/track/TrackListItem.h"
#include "linux-gtk/track/TrackRowPathDemand.h"
#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/rt/projection/TrackListProjection.h>

#include <giomm/listmodel.h>
#include <glib-object.h>
#include <glib.h>
#include <glibmm/object.h>
#include <glibmm/refptr.h>
#include <gtkmm/sectionmodel.h>
#include <sigc++/signal.h>

#include <cstddef>
#include <memory>
#include <optional>

namespace ao::gtk
{
  class TrackRowCache;
  class TrackRowObject;

  class TrackListModel final
    : public Gio::ListModel
    , public Gtk::SectionModel
    , public Glib::Object
  {
  public:
    static Glib::RefPtr<TrackListModel> create(TrackRowCache const& provider);

    void bindProjection(std::unique_ptr<rt::TrackListProjection> projectionPtr);
    void bindProjection(std::shared_ptr<rt::TrackListProjection const> projectionPtr);
    void clearProjection();

    rt::TrackListProjection const* projection() const noexcept { return _projectionPtr.get(); }

    std::optional<std::size_t> indexOf(TrackId trackId) const noexcept;

    // Resolving fields is explicit: GTK also requests items just to compare identity.
    Glib::RefPtr<TrackRowObject> trackRow(TrackId trackId,
                                          TrackRowPathDemand pathDemand = TrackRowPathDemand::NoRequest) const;

    /// Update the track rendered as now-playing. This emits signalPlayingChanged()
    /// instead of items_changed(); visible cells restyle from playingTrackId(), and
    /// newly-bound/recycled cells read playingTrackId() at bind.
    void setPlayingTrackId(TrackId id);

    /// The track currently rendered as "playing", or kInvalidTrackId.
    TrackId playingTrackId() const noexcept { return _playingTrackId; }

    /// Emitted when the playing track changes. Cells subscribe once at setup so
    /// they can restyle in place without replacing a list item or rebinding fields.
    sigc::signal<void()>& signalPlayingChanged() noexcept { return _playingChanged; }

    /// Emitted before GTK reanchors its viewport to the old items' new positions.
    sigc::signal<void()>& signalBeforeReset() noexcept { return _beforeReset; }

  protected:
    TrackListModel();

    ::GType get_item_type_vfunc() override;
    ::guint get_n_items_vfunc() override;
    ::gpointer get_item_vfunc(::guint position) override;
    void get_section_vfunc(::guint position, ::guint& outStart, ::guint& outEnd) override;

  private:
    // The projection's owning Signal boundary diagnoses an escaping failure
    // before it can unwind into GTK.
    void applyDeltaBatch(rt::TrackListProjectionDeltaBatch const& batch);
    void applyResetDelta();
    void applySourceInvalidatedDelta();
    void applyInsertRange(rt::ProjectionInsertRange const& delta);
    void applyRemoveRange(rt::ProjectionRemoveRange const& delta);
    void applyUpdateRange(rt::ProjectionUpdateRange const& delta);
    void notifyReset(::guint oldSize, ::guint newSize);
    void notifyInsert(::guint position, ::guint count);
    void notifyRemove(::guint position, ::guint count);
    void notifyUpdate(::guint position, ::guint count);

    std::shared_ptr<rt::TrackListProjection const> _projectionPtr;
    async::Subscription _projectionSub;
    TrackRowCache const* _provider = nullptr;
    TrackListItemPool _items;
    // GTK asks for the same position once per column per row; memoize the last
    // identity lookup. A projection swap and every batch that moves positions
    // clear it before anything reads the model back; update-only batches keep
    // each position's identity.
    ::guint _lastItemPosition = G_MAXUINT;
    Glib::RefPtr<TrackListItem> _lastItemPtr;
    TrackId _playingTrackId{kInvalidTrackId};
    sigc::signal<void()> _playingChanged;
    sigc::signal<void()> _beforeReset;
    std::size_t _modelSize = 0;
  };
} // namespace ao::gtk
