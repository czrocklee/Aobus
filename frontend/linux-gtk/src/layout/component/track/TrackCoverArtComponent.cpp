// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/i18n/GtkText.h"
#include "linux-gtk/image/CoverArtView.h"
#include "linux-gtk/image/ImageWidgetLayout.h"
#include "linux-gtk/image/ResourceImageController.h"
#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/component/track/TrackDetailScope.h"
#include "linux-gtk/layout/component/track/TrackDetailSizing.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/projection/TrackDetailSnapshot.h>
#include <ao/uimodel/field/TrackFieldFormatter.h>
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/presentation/CoverArtPlaceholder.h>

#include <gtkmm/enums.h>
#include <gtkmm/label.h>
#include <gtkmm/object.h>
#include <gtkmm/widget.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::layout
{
  using namespace uimodel;
  namespace
  {
    class TrackCoverArtComponent final : public LayoutComponent
    {
    public:
      class CoverArtSlot final : public Gtk::Widget
      {
      public:
        explicit CoverArtSlot(CoverArtView& imageWidget)
          : _imageWidget{imageWidget}
        {
          set_overflow(Gtk::Overflow::HIDDEN);
          _imageWidget.set_parent(*this);
        }

        ~CoverArtSlot() override { _imageWidget.unparent(); }

        CoverArtSlot(CoverArtSlot const&) = delete;
        CoverArtSlot& operator=(CoverArtSlot const&) = delete;
        CoverArtSlot(CoverArtSlot&&) = delete;
        CoverArtSlot& operator=(CoverArtSlot&&) = delete;

        void setTargetSize(std::int32_t targetSize)
        {
          targetSize = std::max(0, targetSize);

          if (_targetSize == targetSize)
          {
            return;
          }

          _targetSize = targetSize;
          _imageWidget.setTargetSize(_targetSize);
          _imageWidget.setMaxRenderSize(_targetSize, _targetSize);
          queue_resize();
        }

      protected:
        Gtk::SizeRequestMode get_request_mode_vfunc() const override { return Gtk::SizeRequestMode::HEIGHT_FOR_WIDTH; }

        void measure_vfunc(Gtk::Orientation orientation,
                           int forSize,
                           int& minimum,
                           int& natural,
                           int& minimumBaseline,
                           int& naturalBaseline) const override
        {
          minimumBaseline = -1;
          naturalBaseline = -1;

          if (orientation == Gtk::Orientation::HORIZONTAL)
          {
            minimum = 0;
            natural = forSize > 0 ? coverArtSideForWidth(forSize, _targetSize) : _targetSize;
            return;
          }

          if (forSize < 0)
          {
            minimum = 0;
            natural = _targetSize;
            return;
          }

          auto const side = coverArtSideForWidth(forSize, _targetSize);
          minimum = 0;
          natural = side;
        }

        void size_allocate_vfunc(int width, int height, int baseline) override
        {
          auto side = coverArtSideForWidth(width, _targetSize);

          if (height > 0)
          {
            side = std::min(side, height);
          }

          auto const childX = std::max(0, (width - side) / 2);
          auto const childY = std::max(0, (height - side) / 2);
          measureImageWidgetForSquareAllocation(_imageWidget, side);
          _imageWidget.size_allocate(Gtk::Allocation{childX, childY, side, side}, baseline);
        }

      private:
        CoverArtView& _imageWidget;
        std::int32_t _targetSize = 0;
      };

      TrackCoverArtComponent(ResourceImageLoader* imageLoader,
                             i18n::MessageCatalog textCatalog,
                             LayoutBuildContext const& ctx,
                             LayoutNode const& node)
        : _textCatalog{std::move(textCatalog)}, _slot{_imageWidget}
      {
        if (imageLoader == nullptr)
        {
          _error = Gtk::make_managed<Gtk::Label>("Error: imageLoader missing");
          return;
        }

        _imageControllerPtr = std::make_unique<ResourceImageController>(_imageWidget, *imageLoader);
        auto const defaultStyle = uimodel::defaultCoverArtPlaceholderStyle(uimodel::CoverArtPlaceholderSlot::Inspector);
        auto const styleId = node.propertyOr<std::string>(
          uimodel::kPlaceholderStyleProp, std::string{uimodel::coverArtPlaceholderStyleId(defaultStyle)});
        auto const optParsedStyle = uimodel::parseCoverArtPlaceholderStyle(styleId);
        _placeholderStyle = optParsedStyle.value_or(defaultStyle);

        if (!optParsedStyle)
        {
          APP_LOG_WARN("track.coverArt: unknown placeholderStyle '{}'; using '{}'",
                       styleId,
                       uimodel::coverArtPlaceholderStyleId(defaultStyle));
        }

        _imageWidget.set_halign(Gtk::Align::FILL);
        _imageWidget.set_valign(Gtk::Align::FILL);
        _imageWidget.set_hexpand(true);
        _imageWidget.set_vexpand(true);
        _imageWidget.set_overflow(Gtk::Overflow::HIDDEN);
        _imageWidget.setAlternativeText(gtkText(_textCatalog, i18n::SharedMessageId::CoverArtTitle));

        auto targetSize =
          static_cast<std::int32_t>(node.propertyOr<std::int64_t>("targetSize", kDefaultCoverArtTargetSize));

        if (auto const it = node.layout.find("widthRequest"); it != node.layout.end())
        {
          targetSize = static_cast<std::int32_t>(it->second.asInt());
        }

        if (auto const it = node.layout.find("heightRequest"); it != node.layout.end())
        {
          auto const height = static_cast<std::int32_t>(it->second.asInt());
          targetSize = targetSize > 0 ? std::min(targetSize, height) : height;
        }

        _slot.setTargetSize(targetSize);

        if (auto const it = node.layout.find("cssClasses"); it != node.layout.end())
        {
          if (auto const* const classes = it->second.getIf<std::vector<std::string>>(); classes != nullptr)
          {
            for (auto const& className : *classes)
            {
              _imageWidget.add_css_class(className);
            }
          }
          else if (auto const className = it->second.asString(); !className.empty())
          {
            _imageWidget.add_css_class(className);
          }
        }

        if (ctx.detailScope != nullptr)
        {
          _scopeConn =
            ctx.detailScope->signalSnapshotChanged().connect([this](auto const& snap) { updateImage(snap); });
          updateImage(ctx.detailScope->snapshot());
        }
      }

      Gtk::Widget& widget() override
      {
        if (_error != nullptr)
        {
          return *_error;
        }

        return _slot;
      }

    private:
      void updateImage(rt::TrackDetailSnapshot const& snap)
      {
        if (snap.selectionKind == rt::SelectionKind::None)
        {
          _imageControllerPtr->clear();
          _imageWidget.set_visible(false);
          return;
        }

        auto const album = uimodel::formatTrackFieldDisplayText(_textCatalog, rt::TrackField::Album, snap, "", false);
        auto const albumArtist =
          uimodel::formatTrackFieldDisplayText(_textCatalog, rt::TrackField::AlbumArtist, snap, "", false);
        auto const artist = uimodel::formatTrackFieldDisplayText(_textCatalog, rt::TrackField::Artist, snap, "", false);
        auto const title = uimodel::formatTrackFieldDisplayText(_textCatalog, rt::TrackField::Title, snap, "", false);
        auto const candidates = std::array<std::string_view, 4>{album, albumArtist, artist, title};
        _imageControllerPtr->setPlaceholderPresentation(uimodel::makeCoverArtPlaceholderPresentation(
          _placeholderStyle, uimodel::makeCoverArtPlaceholderIdentity(candidates)));
        _imageControllerPtr->load(snap.singleCoverArtId);
        _imageWidget.set_visible(true);
      }

      i18n::MessageCatalog _textCatalog;
      CoverArtView _imageWidget;
      std::unique_ptr<ResourceImageController> _imageControllerPtr;
      CoverArtSlot _slot;
      Gtk::Label* _error = nullptr;
      uimodel::CoverArtPlaceholderStyle _placeholderStyle{
        uimodel::defaultCoverArtPlaceholderStyle(uimodel::CoverArtPlaceholderSlot::Inspector),
      };
      sigc::scoped_connection _scopeConn;
    };
  } // namespace

  void registerTrackCoverArtComponent(ComponentRegistry& registry,
                                      ResourceImageLoader* imageLoader,
                                      i18n::MessageCatalog const& textCatalog)
  {
    registry.registerSharedComponent(
      "track.coverArt",
      {
        .properties =
          {
            {
              .name = "targetSize",
              .kind = PropertyKind::Int,
              .label = "Target Size",
              .defaultValue = LayoutValue{static_cast<std::int64_t>(kDefaultCoverArtTargetSize)},
            },
            {
              .name = "forceSquare",
              .kind = PropertyKind::Bool,
              .label = "Force Square",
              .defaultValue = LayoutValue{true},
            },
          },
        .layoutProperties =
          {
            {.name = "widthRequest", .kind = PropertyKind::Int, .label = "Width Request"},
            {.name = "heightRequest", .kind = PropertyKind::Int, .label = "Height Request"},
            {.name = "cssClasses", .kind = PropertyKind::String, .label = "CSS Classes"},
          },
      },
      [imageLoader, textCatalog](LayoutBuildContext const& ctx, LayoutNode const& node)
      { return std::make_unique<TrackCoverArtComponent>(imageLoader, textCatalog, ctx, node); });
  }
} // namespace ao::gtk::layout
