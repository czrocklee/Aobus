// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/track/TrackViewPage.h"

#include "linux-gtk/app/GtkStyleRuntime.h"
#include "linux-gtk/common/UiWorkflow.h"
#include "linux-gtk/i18n/GtkText.h"
#include "linux-gtk/image/CoverArtView.h"
#include "linux-gtk/image/ImageWidgetLayout.h"
#include "linux-gtk/image/ResourceImageController.h"
#include "linux-gtk/image/ResourceImageLoader.h"
#include "linux-gtk/layout/LayoutConstants.h"
#include "linux-gtk/tag/TagPopover.h"
#include "linux-gtk/track/TrackColumnFactoryBuilder.h"
#include "linux-gtk/track/TrackColumnViewHost.h"
#include "linux-gtk/track/TrackFieldUi.h"
#include "linux-gtk/track/TrackListModel.h"
#include "linux-gtk/track/TrackOrderActions.h"
#include "linux-gtk/track/TrackOrderDragController.h"
#include "linux-gtk/track/TrackRowObject.h"
#include "linux-gtk/track/TrackRowPathDemand.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/Log.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/uimodel/library/list/ListOrder.h>
#include <ao/uimodel/library/list/ListOrderOutcome.h>
#include <ao/uimodel/library/list/ListOrderSession.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackGroupHeadingPresentation.h>
#include <ao/uimodel/library/track/TrackAuthoring.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>
#include <ao/uimodel/presentation/CoverArtPlaceholder.h>

#include <gdkmm/rectangle.h>
#include <glib/gtypes.h>
#include <glibmm/main.h>
#include <glibmm/object.h>
#include <glibmm/refptr.h>
#include <gtk/gtkstyleprovider.h>
#include <gtkmm/box.h>
#include <gtkmm/columnview.h>
#include <gtkmm/enums.h>
#include <gtkmm/label.h>
#include <gtkmm/listheader.h>
#include <gtkmm/multiselection.h>
#include <gtkmm/object.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/selectionmodel.h>
#include <gtkmm/signallistitemfactory.h>
#include <gtkmm/widget.h>
#include <pangomm/layout.h>
#include <sigc++/adaptors/track_obj.h>
#include <sigc++/functors/mem_fun.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace ao::gtk
{
  namespace
  {
    void configureSectionLabel(Gtk::Label& label)
    {
      label.set_halign(Gtk::Align::START);
      label.set_ellipsize(Pango::EllipsizeMode::END);
      label.set_single_line_mode(true);
      label.set_lines(1);
      label.set_xalign(0.0F);
    }

    class TrackSectionCoverSlot final : public Gtk::Widget
    {
    public:
      TrackSectionCoverSlot(CoverArtView& imageWidget, std::int32_t size)
        : _imageWidget{imageWidget}, _size{std::max(0, size)}
      {
        set_overflow(Gtk::Overflow::HIDDEN);
        _imageWidget.setTargetSize(_size);
        _imageWidget.setMaxRenderSize(_size, _size);
        _imageWidget.setForceSquareTarget(true);
        _imageWidget.set_halign(Gtk::Align::FILL);
        _imageWidget.set_valign(Gtk::Align::FILL);
        _imageWidget.set_hexpand(true);
        _imageWidget.set_vexpand(true);
        _imageWidget.set_overflow(Gtk::Overflow::HIDDEN);
        _imageWidget.set_parent(*this);
      }

      ~TrackSectionCoverSlot() override { _imageWidget.unparent(); }

      TrackSectionCoverSlot(TrackSectionCoverSlot const&) = delete;
      TrackSectionCoverSlot& operator=(TrackSectionCoverSlot const&) = delete;
      TrackSectionCoverSlot(TrackSectionCoverSlot&&) = delete;
      TrackSectionCoverSlot& operator=(TrackSectionCoverSlot&&) = delete;

    protected:
      Gtk::SizeRequestMode get_request_mode_vfunc() const override { return Gtk::SizeRequestMode::CONSTANT_SIZE; }

      void measure_vfunc(Gtk::Orientation /*orientation*/,
                         int /*forSize*/,
                         int& minimum,
                         int& natural,
                         int& minimumBaseline,
                         int& naturalBaseline) const override
      {
        minimum = _size;
        natural = minimum;
        minimumBaseline = -1;
        naturalBaseline = -1;
      }

      void size_allocate_vfunc(int width, int height, int baseline) override
      {
        auto const side = std::min({width, height, _size});
        auto const childX = std::max(0, (width - side) / 2);
        auto const childY = std::max(0, (height - side) / 2);

        measureImageWidgetForSquareAllocation(_imageWidget, side);
        _imageWidget.size_allocate(Gtk::Allocation{childX, childY, side, side}, baseline);
      }

    private:
      CoverArtView& _imageWidget;
      std::int32_t _size = 0;
    };

    class TrackSectionHeaderWidget final : public Gtk::Box
    {
    public:
      TrackSectionHeaderWidget(ResourceImageLoader& thumbnailLoader,
                               i18n::MessageCatalog textCatalog,
                               uimodel::CoverArtPlaceholderStyle const placeholderStyle)
        : Gtk::Box{Gtk::Orientation::HORIZONTAL}
        , _coverArtSlot{_coverArt, layout::kSectionCoverLogicalSize}
        , _coverArtController{_coverArt, thumbnailLoader}
        , _textCatalog{std::move(textCatalog)}
        , _placeholderStyle{placeholderStyle}
      {
        set_spacing(layout::kSpacingXLarge);
        add_css_class("ao-track-section-box");

        _coverArt.setAlternativeText(gtkText(_textCatalog, i18n::MessageId::CoverArtTitle));
        _coverArtController.enableThumbnailMode(layout::kSectionCoverLogicalSize);
        _coverArtSlot.add_css_class("ao-track-section-cover");
        _coverArtSlot.set_valign(Gtk::Align::CENTER);
        append(_coverArtSlot);

        auto* const vbox = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL);
        vbox->set_hexpand(true);
        vbox->set_valign(Gtk::Align::CENTER);
        vbox->set_spacing(layout::kSpacingSmall);
        append(*vbox);

        configureSectionLabel(_primaryLabel);
        _primaryLabel.add_css_class("ao-track-section-title");
        _primaryLabel.add_css_class("title-3");
        vbox->append(_primaryLabel);

        auto* const subtitleBox = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL);
        subtitleBox->set_hexpand(true);
        subtitleBox->set_spacing(layout::kSpacingMedium);
        subtitleBox->add_css_class("ao-track-section-subtitle");
        vbox->append(*subtitleBox);

        configureSectionLabel(_secondaryLabel);
        _secondaryLabel.add_css_class("dim-label");
        subtitleBox->append(_secondaryLabel);

        _separatorLabel.set_text("•");
        _separatorLabel.add_css_class("dim-label");
        _separatorLabel.set_halign(Gtk::Align::CENTER);
        subtitleBox->append(_separatorLabel);

        configureSectionLabel(_tertiaryLabel);
        _tertiaryLabel.add_css_class("dim-label");
        subtitleBox->append(_tertiaryLabel);

        configureSectionLabel(_countLabel);
        _countLabel.add_css_class("dim-label");
        subtitleBox->append(_countLabel);
      }

      void bind(rt::TrackGroupSectionSnapshot const& snap, ::guint count, bool hasSection)
      {
        auto const heading = uimodel::formatTrackGroupHeading(_textCatalog, snap.heading);
        _primaryLabel.set_text(heading.primaryText);
        _secondaryLabel.set_text(heading.secondaryText);
        _tertiaryLabel.set_text(heading.tertiaryText);

        if (auto const countText =
              "(" + i18n::requiredFormat(_textCatalog, i18n::MessageId::TrackCount, {{"count", count}}) + ")";
            heading.secondaryText.empty() && heading.tertiaryText.empty())
        {
          _countLabel.set_text(countText);
        }
        else
        {
          _countLabel.set_text("• " + countText);
        }

        _secondaryLabel.set_visible(!heading.secondaryText.empty());
        _tertiaryLabel.set_visible(!heading.tertiaryText.empty());
        _separatorLabel.set_visible(!heading.secondaryText.empty() && !heading.tertiaryText.empty());
        _coverArtSlot.set_visible(hasSection);

        if (hasSection)
        {
          auto const identity = uimodel::CoverArtPlaceholderIdentity{
            .primaryText = heading.primaryText,
            .optMonogram = uimodel::trackGroupCoverArtMonogram(snap.heading),
          };
          _coverArtController.setPlaceholderPresentation(
            uimodel::makeCoverArtPlaceholderPresentation(_placeholderStyle, identity));
          _coverArtController.load(snap.imageId);
        }
        else
        {
          _coverArtController.clear();
        }
      }

    private:
      CoverArtView _coverArt;
      TrackSectionCoverSlot _coverArtSlot;
      ResourceImageController _coverArtController;
      i18n::MessageCatalog _textCatalog;
      uimodel::CoverArtPlaceholderStyle _placeholderStyle;
      Gtk::Label _primaryLabel;
      Gtk::Label _secondaryLabel;
      Gtk::Label _separatorLabel;
      Gtk::Label _tertiaryLabel;
      Gtk::Label _countLabel;
    };
  } // namespace

  TrackViewPage::TrackViewPage(ListId listId,
                               Glib::RefPtr<TrackListModel> modelPtr,
                               uimodel::TrackColumnLayouts& columnLayouts,
                               i18n::MessageCatalog textCatalog,
                               async::Runtime& asyncRuntime,
                               uimodel::LibraryEditing editing,
                               rt::ViewService& views,
                               ResourceImageLoader& thumbnailLoader,
                               rt::TrackPresentationSpec const& presentation,
                               rt::ViewId const viewId)
    : Gtk::Box{Gtk::Orientation::VERTICAL}
    , _listId{listId}
    , _viewId{viewId}
    , _renderedPresentation{presentation}
    , _modelPtr{std::move(modelPtr)}

    , _columnLayouts{columnLayouts}
    , _textCatalog{std::move(textCatalog)}
    , _asyncRuntime{asyncRuntime}
    , _editing{editing}
    , _views{views}
    , _thumbnailLoader{thumbnailLoader}
    , _selectionModelPtr{Gtk::MultiSelection::create(_modelPtr)}
    , _viewHostPtr{
        std::make_unique<TrackColumnViewHost>(_modelPtr, _columnLayouts, _textCatalog, _selectionModelPtr, listId),
      }
  {
    _viewHostPtr->configureSelectionActivation();

    _themeRefreshConnection = GtkStyleRuntime::instance().signalRefreshed().connect(
      [this]
      {
        APP_LOG_INFO("Executing theme refresh for TrackViewPage...");
        _viewHostPtr->columnController().updateTitlePositionVariable();
        _viewHostPtr->columnView().queue_draw();
      });

    buildStatusBar();
    configureHeaderFactory();

    auto const visibleFields =
      uimodel::visibleTrackFieldsInStoredLayout(presentation, _columnLayouts.layoutForList(_listId));
    _viewHostPtr->configureColumns(columnFactoryProvider(visibleFields));

    installOrderDragController();
    _viewHostPtr->columnController().applyColumnLayout(visibleFields);
    _viewHostPtr->columnController().updateTitlePositionVariable();
    configureColumnSorting();

    updateSectionHeaders();

    applyColumnViewStyles(_viewHostPtr->columnView());

    _viewHostPtr->columnView().set_model(_selectionModelPtr);

    _scrolledWindow.set_child(_viewHostPtr->columnView());
    _scrolledWindow.set_vexpand(true);
    _scrolledWindow.set_hexpand(true);

    append(_statusLabel);
    append(_scrolledWindow);
    _beforeResetConnection =
      _modelPtr->signalBeforeReset().connect(sigc::mem_fun(*this, &TrackViewPage::rememberSortScrollPosition));
  }

  TrackViewPage::~TrackViewPage()
  {
    // GtkStyleRuntime outlives this page, and the refresh handler reaches
    // _viewHostPtr. Member order retires the subscription before _viewHostPtr,
    // but only once this body has finished; disconnect first so a refresh
    // emitted while the main context runs cannot enter a page whose teardown
    // steps below have already started.
    _themeRefreshConnection.disconnect();
    _beforeResetConnection.disconnect();
    _viewHostPtr->columnController().disconnectSorting();
    _tasks.cancelAll();
    _orderDragControllerPtr.reset();
    _viewHostPtr->columnView().set_model(Glib::RefPtr<Gtk::SelectionModel>{});
    _scrolledWindow.unset_child();
  }

  void TrackViewPage::on_map()
  {
    Gtk::Box::on_map();

    Glib::signal_idle().connect_once(sigc::track_object(
      [this]
      {
        if (auto const primaryId = _viewHostPtr->selectionController().primarySelectedTrackId();
            primaryId != kInvalidTrackId)
        {
          _viewHostPtr->selectionController().scrollToTrack(primaryId);
        }
      },
      *this));
  }

  void TrackViewPage::configureHeaderFactory()
  {
    _sectionHeaderFactoryPtr = Gtk::SignalListItemFactory::create();

    _sectionHeaderFactoryPtr->signal_setup_obj().connect(
      [this](Glib::RefPtr<Glib::Object> const& objectPtr)
      {
        auto const headerPtr = std::dynamic_pointer_cast<Gtk::ListHeader>(objectPtr);

        if (!headerPtr)
        {
          return;
        }

        auto* const widget =
          Gtk::make_managed<TrackSectionHeaderWidget>(_thumbnailLoader, _textCatalog, _groupCoverPlaceholderStyle);
        headerPtr->set_child(*widget);
      });

    _sectionHeaderFactoryPtr->signal_bind_obj().connect(
      [this](Glib::RefPtr<Glib::Object> const& objectPtr)
      {
        auto const headerPtr = std::dynamic_pointer_cast<Gtk::ListHeader>(objectPtr);
        auto* const widget = headerPtr ? dynamic_cast<TrackSectionHeaderWidget*>(headerPtr->get_child()) : nullptr;

        if (headerPtr == nullptr || widget == nullptr)
        {
          return;
        }

        auto snap = rt::TrackGroupSectionSnapshot{};
        bool hasSection = false;

        if (auto const* const proj = _modelPtr->projection(); proj != nullptr)
        {
          auto const start = headerPtr->get_start();

          if (auto const optGroupIndex = proj->groupIndexAt(start); optGroupIndex)
          {
            snap = proj->groupAt(*optGroupIndex);
            hasSection = true;

            // Warm the next section's cover so its header binds from cache as the
            // user scrolls down. Decode budget mirrors the section thumbnail size.
            if (auto const nextGroupIndex = *optGroupIndex + 1; nextGroupIndex < proj->groupCount())
            {
              auto const nextImageId = proj->groupAt(nextGroupIndex).imageId;

              if (nextImageId != kInvalidResourceId)
              {
                auto const scale = std::max(1, _viewHostPtr->columnView().get_scale_factor());
                _thumbnailLoader.prefetchThumbnail(nextImageId, layout::kSectionCoverLogicalSize * scale);
              }
            }
          }
        }

        widget->bind(snap, headerPtr->get_n_items(), hasSection);
      });

    _viewHostPtr->columnView().set_header_factory(_sectionHeaderFactoryPtr);
  }

  void TrackViewPage::buildStatusBar()
  {
    _statusLabel.set_visible(false);
    _statusLabel.set_halign(Gtk::Align::START);
    _statusLabel.set_valign(Gtk::Align::CENTER);
    _statusLabel.add_css_class("ao-track-status-message");

    auto const contextPtr = _statusLabel.get_style_context();
    contextPtr->add_class("dim-label");
  }

  void TrackViewPage::setStatusMessage(std::string_view message)
  {
    _optOrderCapabilityStatus.reset();
    _statusLabel.set_text(std::string{message});

    if (message.empty())
    {
      clearStatusMessage();
      return;
    }

    _statusLabel.set_visible(true);
  }

  void TrackViewPage::clearStatusMessage()
  {
    _optOrderCapabilityStatus.reset();
    _statusLabel.set_text("");
    _statusLabel.set_visible(false);
  }

  void TrackViewPage::setOrderCapabilityStatus(std::string_view const message)
  {
    _optOrderCapabilityStatus = std::string{message};
    _statusLabel.set_text(*_optOrderCapabilityStatus);
    _statusLabel.set_visible(!message.empty());
  }

  void TrackViewPage::clearOrderCapabilityStatus()
  {
    if (!_optOrderCapabilityStatus)
    {
      return;
    }

    if (_statusLabel.get_text().raw() == *_optOrderCapabilityStatus)
    {
      _statusLabel.set_text("");
      _statusLabel.set_visible(false);
    }

    _optOrderCapabilityStatus.reset();
  }

  void TrackViewPage::bindProjection(std::shared_ptr<rt::TrackListProjection const> const& projectionPtr,
                                     rt::TrackPresentationSpec const& presentation)
  {
    _modelPtr->bindProjection(projectionPtr);
    _keepSortAtTop = false;
    _renderedPresentation = presentation;
    rebuildColumnView();
  }

  void TrackViewPage::applyPresentation(rt::TrackPresentationSpec const& presentation)
  {
    // The model already delivered any row changes. Keep the mounted table, its
    // measured columns and selection when only the displayed sort has changed.
    auto const keepAtTop = std::exchange(_keepSortAtTop, false);
    auto const unchanged = _renderedPresentation == presentation;
    auto const canKeepColumns = unchanged || _renderedPresentation.hasOnlyColumnSortChange(presentation);
    _renderedPresentation = presentation;

    if (auto const& columns = _viewHostPtr->columnController(); canKeepColumns && columns.hasCurrentLayout())
    {
      if (auto const capabilities = orderCapabilities(); capabilities.canGapMove == hasOrderDragHandle())
      {
        updateOrderCapabilityStatus(capabilities);
        // Binding a replacement projection may already have installed this spec.
        // Its posted notification must not discard a newer click on that table.
        if (!unchanged || !columns.hasPendingSort())
        {
          configureColumnSorting();
        }

        if (keepAtTop && _modelPtr->get_n_items() != 0 &&
            selectionController().primarySelectedTrackId() == kInvalidTrackId)
        {
          _viewHostPtr->columnView().scroll_to(0);
        }

        return;
      }
    }

    rebuildColumnView();
  }

  void TrackViewPage::refreshOrderCapabilities()
  {
    if (auto const capabilities = orderCapabilities(); hasOrderDragHandle() != capabilities.canGapMove)
    {
      rebuildColumnView();
    }
    else
    {
      updateOrderCapabilityStatus(capabilities);
    }
  }

  void TrackViewPage::setPlayingTrackId(TrackId trackId)
  {
    _playingTrackId = trackId;
    _viewHostPtr->selectionController().setPlayingTrackId(trackId);
  }

  void TrackViewPage::setGroupCoverPlaceholderStyle(uimodel::CoverArtPlaceholderStyle const style)
  {
    if (_groupCoverPlaceholderStyle == style)
    {
      return;
    }

    _groupCoverPlaceholderStyle = style;

    // Header widgets belong to the current column-view generation. Detaching
    // the factory retires them before replacements receive this stable value.
    _viewHostPtr->columnView().set_header_factory({});
    updateSectionHeaders();
  }

  TrackColumnViewHost::FactoryProvider TrackViewPage::columnFactoryProvider(
    std::span<rt::TrackField const> const visibleFields)
  {
    // Capture the effective demand of this generation, not the active page or model.
    auto const pathDemand = std::ranges::contains(visibleFields, rt::TrackField::FilePath)
                              ? TrackRowPathDemand::OnLoad
                              : TrackRowPathDemand::NoRequest;
    return [this, pathDemand](rt::TrackField field)
    {
      return buildColumnFactory(
        field,
        [editing = _editing](Glib::RefPtr<TrackRowObject> const& rowPtr)
        {
          auto const trackIds = std::array{rowPtr->trackId()};
          return uimodel::TrackAuthoringSession::begin(editing, trackIds);
        },
        std::bind_front(&TrackViewPage::commitMetadataChange, this),
        *_modelPtr,
        pathDemand);
    };
  }

  void TrackViewPage::rebuildColumnView()
  {
    auto const visibleFields =
      uimodel::visibleTrackFieldsInStoredLayout(_renderedPresentation, _columnLayouts.layoutForList(_listId));
    auto const factoryProvider = columnFactoryProvider(visibleFields);

    // 1. Detach UI from Model and Tree immediately.
    _viewHostPtr->columnController().disconnectSorting();
    _orderDragControllerPtr.reset();
    _viewHostPtr->columnView().set_model(Glib::RefPtr<Gtk::SelectionModel>{});
    _scrolledWindow.unset_child();

    // 2. Create a new generation off-tree.
    auto& newView = _viewHostPtr->rebuild(_modelPtr, _columnLayouts, _selectionModelPtr, factoryProvider, _listId);

    // 3. Configure structural properties before attaching model (Safe)
    applyColumnViewStyles(newView);

    installOrderDragController();
    _viewHostPtr->columnController().applyColumnLayout(visibleFields);
    _viewHostPtr->columnController().updateTitlePositionVariable();
    configureColumnSorting();

    // 4. Apply decorations (Section Headers)
    updateSectionHeaders();

    // 5. Attach the model first so items_changed has a listener
    newView.set_model(_selectionModelPtr);

    // 6. Restore playing state after model is attached
    if (_playingTrackId != kInvalidTrackId)
    {
      _viewHostPtr->selectionController().setPlayingTrackId(_playingTrackId);
    }

    // 7. Swap the child in the live UI tree
    _scrolledWindow.set_child(newView);

    // 8. Restore scroll position to selection if possible (Deferred to idle for stability)
    Glib::signal_idle().connect_once(sigc::track_object(
      [this]
      {
        if (auto const primaryId = _viewHostPtr->selectionController().primarySelectedTrackId();
            primaryId != kInvalidTrackId)
        {
          _viewHostPtr->selectionController().scrollToTrack(primaryId);
        }
      },
      *this));

    _viewHostPtr->configureSelectionActivation();
  }

  void TrackViewPage::rememberSortScrollPosition()
  {
    // GTK follows the old first item across a reset. At the top with no selection,
    // a header reorder should show the new first row instead. A marker-only
    // change sends no reset and leaves the user's scroll position alone.
    if (auto const* live = _views.findTrackListPresentation(_viewId);
        live == nullptr || !get_mapped() || !_renderedPresentation.hasOnlyColumnSortChange(*live))
    {
      return;
    }

    if (auto const adjustmentPtr = _scrolledWindow.get_vadjustment();
        adjustmentPtr && adjustmentPtr->get_value() <= adjustmentPtr->get_lower() &&
        selectionController().primarySelectedTrackId() == kInvalidTrackId)
    {
      _keepSortAtTop = true;
    }
  }

  void TrackViewPage::configureColumnSorting()
  {
    if (_viewId == rt::kInvalidViewId)
    {
      return;
    }

    auto onSort = [this, presentation = _renderedPresentation](rt::TrackColumnSort const sort)
    {
      // The preset can change after GTK queues the click but before this generation is rebuilt.
      if (auto const* live = _views.findTrackListPresentation(_viewId); live == nullptr || *live != presentation)
      {
        return;
      }

      if (auto const res = _views.setColumnSort(_viewId, sort); !res)
      {
        APP_LOG_ERROR("Failed to sort track view: {}", res.error().message);
        setStatusMessage(
          i18n::requiredFormat(_textCatalog, i18n::MessageId::TrackSortFailed, {{"detail", res.error().message}}));
      }
    };
    _viewHostPtr->columnController().configureSorting(_renderedPresentation.optColumnSort, std::move(onSort));
  }

  void TrackViewPage::updateOrderCapabilityStatus(uimodel::ListOrderCapabilityState const& capabilities)
  {
    if (_viewId == rt::kInvalidViewId || capabilities.canGapMove)
    {
      clearOrderCapabilityStatus();
      return;
    }

    auto const stateRes = _views.findTrackListState(_viewId);
    auto const sourceStateRes = _views.listSourceState(_viewId);
    auto const savedList = stateRes && !rt::isVirtualListId(stateRes->listId);
    auto const authoring = _editing.library().authoringAvailability();
    auto const shouldExplain =
      savedList && (capabilities.canAuthorOrder || stateRes->presentation.isPreset(rt::BuiltinPreset::ListOrder) ||
                    authoring.state == rt::LibraryAuthoringState::Maintenance || stateRes->optFilterError ||
                    !sourceStateRes || *sourceStateRes != rt::TrackSourceState::Live);

    if (shouldExplain)
    {
      setOrderCapabilityStatus(capabilities.disabledReason);
    }
    else
    {
      clearOrderCapabilityStatus();
    }
  }

  void TrackViewPage::installOrderDragController()
  {
    auto const capabilities = orderCapabilities();
    updateOrderCapabilityStatus(capabilities);

    if (!capabilities.canGapMove)
    {
      return;
    }

    _orderDragControllerPtr = std::make_unique<TrackOrderDragController>(
      _asyncRuntime,
      _editing,
      _views,
      _viewId,
      _textCatalog,
      _viewHostPtr->columnView(),
      _scrolledWindow,
      _viewHostPtr->selectionController(),
      TrackOrderDragController::Callbacks{
        .onStatus = [this](std::string message) { setStatusMessage(message); },
        .onClearStatus = [this] { clearStatusMessage(); },
      });
    _viewHostPtr->columnController().prependUtilityColumn(_orderDragControllerPtr->column());
  }

  uimodel::ListOrderCapabilityState TrackViewPage::orderCapabilities() const
  {
    auto const stateRes = _views.findTrackListState(_viewId);

    if (!stateRes)
    {
      return uimodel::ListOrderCapabilityState{
        .disabledReason = gtkText(_textCatalog, i18n::MessageId::ListOrderListUnavailable),
      };
    }

    auto const sourceStateRes = _views.listSourceState(_viewId);
    return uimodel::describeViewListOrderCapabilities(_textCatalog,
                                                      *stateRes,
                                                      sourceStateRes.value_or(rt::TrackSourceState::Invalidated),
                                                      _editing.library().authoringAvailability());
  }

  void TrackViewPage::applyListOrderCommand(TrackOrderCommand const command)
  {
    auto sessionRes = uimodel::ListOrderAuthoringSession::begin(_editing, _views, _viewId, _textCatalog);

    if (!sessionRes)
    {
      setStatusMessage(sessionRes.error().message);
      return;
    }

    auto const submit = [this](auto task)
    {
      spawnUiTask(_asyncRuntime,
                  _tasks,
                  *this,
                  "list order command",
                  std::move(task),
                  [](TrackViewPage* owner, auto res)
                  {
                    if (!res)
                    {
                      owner->setStatusMessage(res.error().message);
                      return;
                    }

                    owner->setStatusMessage(uimodel::formatListOrderOutcome(owner->_textCatalog, *res));
                  });
    };
    auto& session = *sessionRes;
    auto selectedIds = _viewHostPtr->selectionController().selectedTrackIds();

    switch (command)
    {
      case TrackOrderCommand::MoveUp: submit(session.moveUpAsync(std::move(selectedIds))); return;
      case TrackOrderCommand::MoveDown: submit(session.moveDownAsync(std::move(selectedIds))); return;
      case TrackOrderCommand::MoveToTop: submit(session.moveToTopAsync(std::move(selectedIds))); return;
      case TrackOrderCommand::MoveToBottom: submit(session.moveToBottomAsync(std::move(selectedIds))); return;
      case TrackOrderCommand::Reset: submit(session.resetOrderAsync()); return;
      case TrackOrderCommand::ForgetHidden: submit(session.forgetHiddenPositionsAsync()); return;
    }
  }

  void TrackViewPage::updateSectionHeaders()
  {
    auto const* const proj = _modelPtr->projection();
    auto const groupBy = proj != nullptr ? proj->presentation().groupBy : rt::TrackGroupKey::None;

    if (groupBy == rt::TrackGroupKey::None)
    {
      _viewHostPtr->columnView().set_header_factory({});
      _viewHostPtr->columnView().set_show_row_separators(true);
      return;
    }

    _viewHostPtr->columnView().set_header_factory(_sectionHeaderFactoryPtr);
    _viewHostPtr->columnView().set_show_row_separators(false);
  }

  TrackViewPage::CreateSmartListRequestedSignal& TrackViewPage::signalCreateSmartListRequested() noexcept
  {
    return _createSmartListRequested;
  }

  void TrackViewPage::openTagPopover(TagPopover& popover, double xPosition, double yPosition)
  {
    auto const rect = Gdk::Rectangle{static_cast<std::int32_t>(xPosition), static_cast<std::int32_t>(yPosition), 1, 1};

    if (popover.get_parent() != &_viewHostPtr->columnView())
    {
      popover.set_parent(_viewHostPtr->columnView());
    }

    popover.set_pointing_to(rect);
    popover.popup();
  }

  void TrackViewPage::commitMetadataChange(Glib::RefPtr<TrackRowObject> const& rowPtr,
                                           rt::TrackField field,
                                           std::string newValue,
                                           uimodel::TrackAuthoringSession& session)
  {
    auto const* uiDef = trackFieldUiDefinition(field);

    if (uiDef == nullptr || !canInlineEdit(*uiDef))
    {
      return;
    }

    if (newValue == rowPtr->fieldText(field).raw())
    {
      return;
    }

    auto editValueRes = uiDef->parseInlineEdit(newValue);

    if (!editValueRes)
    {
      setStatusMessage(editValueRes.error().message);
      return;
    }

    auto patch = rt::MetadataPatch{};

    if (!uimodel::tryWriteTrackFieldPatch(patch, field, *editValueRes))
    {
      return;
    }

    spawnUiTask(_asyncRuntime,
                _tasks,
                *this,
                "inline metadata edit",
                session.submitMetadataAsync(std::move(patch)),
                [](TrackViewPage* owner, Result<uimodel::TrackMetadataSubmitResult> replyRes)
                {
                  if (!replyRes)
                  {
                    APP_LOG_ERROR("Metadata update failed: {}", replyRes.error().message);
                    owner->setStatusMessage(replyRes.error().message);
                    return;
                  }

                  switch (replyRes->status)
                  {
                    case rt::AuthoringStatus::NoOp: return;
                    case rt::AuthoringStatus::Busy:
                      owner->setStatusMessage(gtkText(owner->_textCatalog, i18n::MessageId::LibraryBusyTryAgain));
                      return;
                    case rt::AuthoringStatus::Stale:
                      owner->setStatusMessage(gtkText(owner->_textCatalog, i18n::MessageId::TrackEditStale));
                      return;
                    case rt::AuthoringStatus::Unavailable:
                      owner->setStatusMessage(gtkText(owner->_textCatalog, i18n::MessageId::TrackEditingUnavailable));
                      return;
                    case rt::AuthoringStatus::Applied: break;
                  }

                  // The row follows LibraryChanges and may already reflect a newer edit.
                  owner->clearStatusMessage();
                });
  }

  void TrackViewPage::applyColumnViewStyles(Gtk::ColumnView& view)
  {
    view.set_reorderable(false);
    view.get_style_context()->add_provider(_viewHostPtr->cssProvider(), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  }
} // namespace ao::gtk
