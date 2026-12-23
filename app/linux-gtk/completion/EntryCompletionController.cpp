// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/completion/EntryCompletionController.h"

#include "linux-gtk/common/DismissController.h"
#include "linux-gtk/layout/LayoutConstants.h"
#include <ao/Contract.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/utility/ScopedRegistration.h>

#include <gdk/gdkkeysyms.h>
#include <gdkmm/display.h>
#include <gdkmm/enums.h>
#include <giomm/liststore.h>
#include <glib.h>
#include <glibmm/objectbase.h>
#include <glibmm/quark.h>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <gtk/gtk.h>
#include <gtkmm/box.h>
#include <gtkmm/cssprovider.h>
#include <gtkmm/entry.h>
#include <gtkmm/enums.h>
#include <gtkmm/eventcontroller.h>
#include <gtkmm/eventcontrollerfocus.h>
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/gestureclick.h>
#include <gtkmm/label.h>
#include <gtkmm/listitem.h>
#include <gtkmm/listview.h>
#include <gtkmm/object.h>
#include <gtkmm/popover.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/signallistitemfactory.h>
#include <gtkmm/singleselection.h>
#include <gtkmm/stylecontext.h>
#include <gtkmm/text.h>
#include <pangomm/layout.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace ao::gtk
{
  namespace
  {
    constexpr guint kInvalidListPosition = std::numeric_limits<guint>::max();

    void ensureCompletionStyle(Glib::RefPtr<Gdk::Display> const& displayPtr)
    {
      static auto const kStyle = Glib::Quark{"ao-completion-scrollbar-style"};

      if (displayPtr->get_data(kStyle) != nullptr)
      {
        return;
      }

      // GTK rounds the overlay slider's animated margins and borders separately. Re-presenting at
      // the transient minimum height makes GTK close the popup when the minimum grows back.
      auto const providerPtr = Gtk::CssProvider::create();
      providerPtr->load_from_string(".ao-query-completion-popover scrollbar.vertical slider { "
                                    "transition-property: background-color, border-color; }");
      Gtk::StyleContext::add_provider_for_display(displayPtr, providerPtr, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
      displayPtr->set_data(kStyle, providerPtr->gobj());
    }

    struct ActivePreedit final
    {
      std::uint64_t generation;
      std::string baseline;
    };

    struct DismissedPreedit final
    {};

    struct EndedPreedit final
    {
      std::string text;
    };

    std::int32_t wrapSelection(std::int32_t const current, std::int32_t const delta, std::int32_t const itemCount)
    {
      auto next = (static_cast<std::int64_t>(current) + static_cast<std::int64_t>(delta)) % itemCount;

      if (next < 0)
      {
        next += itemCount;
      }

      return static_cast<std::int32_t>(next);
    }

    class CompletionListItem final : public Glib::Object
    {
    public:
      rt::CompletionItem const& item() const noexcept { return _item; }

      static Glib::RefPtr<CompletionListItem> create(rt::CompletionItem item)
      {
        auto objPtr = Glib::make_refptr_for_instance<CompletionListItem>(new CompletionListItem{});
        objPtr->_item = std::move(item);
        return objPtr;
      }

    protected:
      CompletionListItem()
        : Glib::ObjectBase{"CompletionListItem"}
      {
      }

    private:
      rt::CompletionItem _item;
    };

    std::size_t charOffsetToByteOffset(std::string const& text, std::int32_t charOffset)
    {
      if (charOffset <= 0)
      {
        return 0;
      }

      auto const* const begin = text.c_str();
      auto const charCount = ::g_utf8_strlen(begin, static_cast<gssize>(text.size()));
      auto const clampedOffset = std::min(static_cast<glong>(charOffset), charCount);
      auto const* const pointer = ::g_utf8_offset_to_pointer(begin, clampedOffset);
      return static_cast<std::size_t>(pointer - begin);
    }

    std::int32_t byteOffsetToCharOffset(std::string const& text, std::size_t byteOffset)
    {
      auto const clampedOffset = std::min(byteOffset, text.size());
      auto const* const begin = text.c_str();
      auto const charOffset = ::g_utf8_pointer_to_offset(begin, begin + clampedOffset);
      auto const maxOffset = static_cast<glong>(std::numeric_limits<std::int32_t>::max());
      return static_cast<std::int32_t>(std::min(charOffset, maxOffset));
    }
  } // namespace

  struct EntryCompletionController::StagedRequest final
  {
    std::string text;
    std::int32_t cursor;
    std::int32_t selectionBound;
    std::uint64_t generation;
    bool pending = false;
    std::optional<std::string> optSelectedText{};
  };

  struct EntryCompletionController::StagedState final
  {
    StagedState(StagedCompletionProvider source, Gtk::Text& text)
      : provider{std::move(source)}, delegate{text}
    {
    }

    StagedCompletionProvider provider;
    Gtk::Text& delegate;
    std::optional<StagedRequest> optRequest;
    std::variant<std::monostate, ActivePreedit, DismissedPreedit, EndedPreedit> preedit;
    utility::ScopedRegistration preeditRegistration;
    sigc::scoped_connection cursorChanged;
    sigc::scoped_connection selectionChanged;
    sigc::scoped_connection rowChanged;
    sigc::scoped_connection unmapped;
  };

  void EntryCompletionController::SuggestionList::reveal(std::uint32_t position)
  {
    if (_scrollAfterLayout.connected())
    {
      _optScrollPosition = position;
      return;
    }

    scroll_to(position);
  }

  void EntryCompletionController::SuggestionList::deferScrollingUntilLayout(Gtk::Popover& popover)
  {
    auto const surfacePtr = popover.get_surface();

    if (!surfacePtr || _scrollAfterLayout.connected())
    {
      return;
    }

    _manualScroll = get_vadjustment()->signal_value_changed().connect([this] { _optScrollPosition.reset(); });
    _scrollAfterLayout = surfacePtr->signal_layout().connect(
      [this](auto, auto)
      {
        auto const optPosition = _optScrollPosition;
        cancelLayoutScroll();

        if (optPosition && get_model()->is_selected(*optPosition))
        {
          scroll_to(*optPosition);
        }
      },
      true);
    surfacePtr->request_layout();
  }

  void EntryCompletionController::SuggestionList::cancelLayoutScroll()
  {
    _scrollAfterLayout.disconnect();
    _manualScroll.disconnect();
    _optScrollPosition.reset();
  }

  void EntryCompletionController::SuggestionList::size_allocate_vfunc(int width, int height, int baseline)
  {
    // GTK clamps the scroll offset when the list shrinks. That is not a manual scroll.
    _manualScroll.block();
    Gtk::ListView::size_allocate_vfunc(width, height, baseline);
    _manualScroll.unblock();
  }

  EntryCompletionController::EntryCompletionController(Gtk::Entry& entry,
                                                       i18n::MessageCatalog textCatalog,
                                                       rt::CompletionProvider provider,
                                                       EntryCompletionControllerOptions options)
    : _entry{entry}, _textCatalog{std::move(textCatalog)}, _provider{std::move(provider)}, _options{options}
  {
    _itemsPtr = Gio::ListStore<Glib::Object>::create();
    _selectionPtr = Gtk::SingleSelection::create(_itemsPtr);

    auto const factoryPtr = Gtk::SignalListItemFactory::create();
    factoryPtr->signal_setup().connect(
      [](Glib::RefPtr<Gtk::ListItem> const& listItemPtr)
      {
        auto* const row = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 8);
        row->add_css_class("ao-query-completion-row");

        auto* const title = Gtk::make_managed<Gtk::Label>("");
        title->set_halign(Gtk::Align::START);
        title->set_xalign(0.0F);
        title->set_hexpand(true);
        title->add_css_class("ao-query-completion-row-title");
        row->append(*title);

        auto* const detail = Gtk::make_managed<Gtk::Label>("");
        detail->set_halign(Gtk::Align::END);
        detail->set_xalign(1.0F);
        detail->add_css_class("ao-query-completion-row-detail");
        row->append(*detail);

        listItemPtr->set_child(*row);
      });

    factoryPtr->signal_bind().connect(
      [this](Glib::RefPtr<Gtk::ListItem> const& listItemPtr)
      {
        auto* const row = dynamic_cast<Gtk::Box*>(listItemPtr->get_child());

        if (row == nullptr)
        {
          return;
        }

        auto* const title = dynamic_cast<Gtk::Label*>(row->get_first_child());
        auto* const detail = title == nullptr ? nullptr : dynamic_cast<Gtk::Label*>(title->get_next_sibling());
        auto const itemPtr = std::dynamic_pointer_cast<CompletionListItem>(listItemPtr->get_item());

        if (title == nullptr || detail == nullptr || !itemPtr)
        {
          return;
        }

        // GTK's single-click mode also selects on hover, even when a refresh maps a row under a stationary pointer.
        // https://docs.gtk.org/gtk4/property.ListView.single-click-activate.html
        listItemPtr->set_selectable(!_stagedPtr);

        auto const& item = itemPtr->item();
        auto const detailText = uimodel::completionDetail(_textCatalog, item.detail);
        title->set_text(item.displayText);

        if (_stagedPtr)
        {
          // A heavier selection font can raise the minimum width after GTK sizes the popup.
          // GTK dismisses the popup if its surface cannot fit that minimum.
          title->set_ellipsize(Pango::EllipsizeMode::END);
        }

        detail->set_text(detailText);
        detail->set_visible(!detailText.empty());
      });

    _listView.set_factory(factoryPtr);
    _listView.set_model(_selectionPtr);
    _listView.set_can_focus(false);
    _listView.set_focusable(false);
    _listView.set_single_click_activate(true);
    _listView.signal_activate().connect(
      [this](guint position)
      {
        if (!_itemsPtr || position >= _itemsPtr->get_n_items())
        {
          return;
        }

        _selectionPtr->set_selected(position);
        applySelected();
      });

    _scrolledWindow.set_policy(Gtk::PolicyType::NEVER, Gtk::PolicyType::AUTOMATIC);
    _scrolledWindow.set_min_content_width(layout::kCompletionPopoverWidth);
    _scrolledWindow.set_min_content_height(0);
    _scrolledWindow.set_max_content_height(layout::kCompletionPopoverMaxHeight);
    _scrolledWindow.set_propagate_natural_height(true);
    _scrolledWindow.set_vexpand(false);
    _scrolledWindow.set_valign(Gtk::Align::START);
    _scrolledWindow.set_can_focus(false);
    _scrolledWindow.set_focusable(false);
    _scrolledWindow.set_child(_listView);

    _listView.set_vexpand(false);
    _listView.set_valign(Gtk::Align::START);

    _popover.set_autohide(false);
    _popover.set_has_arrow(false);
    _popover.set_position(Gtk::PositionType::BOTTOM);
    _popover.set_child(_scrolledWindow);
    _popover.set_parent(_entry);
    _popover.add_css_class("ao-query-completion-popover");
    _popover.signal_realize().connect([&popover = _popover] { ensureCompletionStyle(popover.get_display()); });
    _closeConnection = _popover.signal_closed().connect(
      [this]
      {
        if (hasRows())
        {
          hide();
        }
      });

    _changedConnection = _entry.signal_changed().connect(
      [this]
      {
        // GtkText also emits changed when a preedit ends without committing any text.
        if (auto const* const ended = _stagedPtr ? std::get_if<EndedPreedit>(&_stagedPtr->preedit) : nullptr;
            ended != nullptr && ended->text == ::gtk_editable_get_text(GTK_EDITABLE(_entry.gobj())))
        {
          return;
        }

        update();
      });

    _keyControllerPtr = Gtk::EventControllerKey::create();
    _keyControllerPtr->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    _keyControllerPtr->signal_key_pressed().connect(
      [this](guint keyval, guint, Gdk::ModifierType) { return tryHandleKeyPressed(keyval); }, false);
    _entry.add_controller(_keyControllerPtr);

    _popoverKeyControllerPtr = Gtk::EventControllerKey::create();
    _popoverKeyControllerPtr->set_propagation_phase(Gtk::PropagationPhase::CAPTURE);
    _popoverKeyControllerPtr->signal_key_pressed().connect(
      [this](guint keyval, guint, Gdk::ModifierType) { return tryHandleKeyPressed(keyval); }, false);
    _popover.add_controller(_popoverKeyControllerPtr);

    _clickControllerPtr = Gtk::GestureClick::create();
    _clickControllerPtr->signal_released().connect([this](std::int32_t, double, double) { update(); });
    _entry.add_controller(_clickControllerPtr);

    _focusControllerPtr = Gtk::EventControllerFocus::create();
    _focusControllerPtr->signal_leave().connect([this] { hide(); });
    _entry.add_controller(_focusControllerPtr);
  }

  EntryCompletionController::EntryCompletionController(Gtk::Entry& entry,
                                                       i18n::MessageCatalog textCatalog,
                                                       StagedCompletionProvider provider,
                                                       EntryCompletionControllerOptions options)
    : EntryCompletionController{entry, std::move(textCatalog), rt::CompletionProvider{}, options}
  {
    AO_EXPECTS(provider.query && provider.generation);

    // GtkEntry can report the high end for both positions. GtkText exposes the directional pair.
    auto* const delegate = ::gtk_editable_get_delegate(GTK_EDITABLE(_entry.gobj()));
    AO_INVARIANT(GTK_IS_TEXT(delegate));
    auto* const textWidget = Glib::wrap(GTK_TEXT(delegate));
    AO_INVARIANT(textWidget != nullptr);
    _stagedPtr = std::make_unique<StagedState>(std::move(provider), *textWidget);
    _scrolledWindow.set_propagate_natural_width(true);
    auto const moved = [this, delegate]
    {
      // On insertion the caret can move before changed delivers the new query.
      if (auto const& optRequest = _stagedPtr->optRequest;
          optRequest && optRequest->text == ::gtk_editable_get_text(delegate))
      {
        dismissIfStale();
      }
    };
    _stagedPtr->cursorChanged = _stagedPtr->delegate.property_cursor_position().signal_changed().connect(moved);
    _stagedPtr->selectionChanged = _stagedPtr->delegate.property_selection_bound().signal_changed().connect(moved);
    _stagedPtr->rowChanged = _selectionPtr->property_selected().signal_changed().connect(
      [this]
      {
        if (auto& optRequest = _stagedPtr->optRequest; optRequest)
        {
          optRequest->optSelectedText.reset();
        }
      });
    _stagedPtr->unmapped = _entry.signal_unmap().connect([this] { hide(); });

    // A popdown can withdraw stale rows while another result is pending. Observe current visibility
    // instead of letting a late closed signal dismiss the replacement popup.
    _closeConnection = _popover.property_visible().signal_changed().connect(
      [this]
      {
        if (hasRows() && !_popover.get_visible())
        {
          hide();
        }
      });

    // gtkmm does not wrap GtkText's preedit-changed signal.
    auto const handler =
      ::g_signal_connect_data(delegate,
                              "preedit-changed",
                              G_CALLBACK(+[](::GtkText*, char const* text, ::gpointer data)
                                         {
                                           try
                                           {
                                             auto& controller = *static_cast<EntryCompletionController*>(data);
                                             controller.handlePreeditChanged(text != nullptr && *text != '\0');
                                           }
                                           catch (...)
                                           {
                                             AO_FATAL_EXCEPTION(std::current_exception(), "GTK completion preedit");
                                           }
                                         }),
                              this,
                              nullptr,
                              G_CONNECT_DEFAULT);
    _stagedPtr->preeditRegistration = utility::ScopedRegistration{[text = g_object_ref(delegate), handler]
                                                                  {
                                                                    ::g_signal_handler_disconnect(text, handler);
                                                                    ::g_object_unref(text);
                                                                  }};
  }

  EntryCompletionController::~EntryCompletionController()
  {
    _changedConnection.disconnect();
    _closeConnection.disconnect();
    _listView.cancelLayoutScroll();
    _stagedPtr.reset();

    if (_keyControllerPtr)
    {
      _entry.remove_controller(_keyControllerPtr);
    }

    if (_clickControllerPtr)
    {
      _entry.remove_controller(_clickControllerPtr);
    }

    if (_focusControllerPtr)
    {
      _entry.remove_controller(_focusControllerPtr);
    }

    if (_popoverKeyControllerPtr)
    {
      _popover.remove_controller(_popoverKeyControllerPtr);
    }

    _dismissController.remove();
    _popover.popdown();
    _popover.unparent();
  }

  bool EntryCompletionController::tryHandleKeyPressed(std::uint32_t keyval)
  {
    dismissIfStale();

    if (!hasActiveRequest())
    {
      return false;
    }

    bool const visible = _popover.get_visible();

    switch (keyval)
    {
      case GDK_KEY_Up:
      case GDK_KEY_Down:
      case GDK_KEY_Page_Up:
      case GDK_KEY_Page_Down:
        if (visible)
        {
          std::int32_t const delta = keyval == GDK_KEY_Up || keyval == GDK_KEY_Page_Up ? -1 : 1;
          return keyval == GDK_KEY_Up || keyval == GDK_KEY_Down ? tryMoveSelection(delta) : tryMovePageSelection(delta);
        }

        break;
      case GDK_KEY_Tab:
      case GDK_KEY_KP_Tab:
      case GDK_KEY_Return:
      case GDK_KEY_KP_Enter:
        if (visible && (_options.acceptOnReturn || keyval == GDK_KEY_Tab || keyval == GDK_KEY_KP_Tab))
        {
          applySelected();
          return true;
        }

        break;
      case GDK_KEY_ISO_Left_Tab:
        if (!_stagedPtr)
        {
          return false;
        }

        break;
      case GDK_KEY_Escape:
      case GDK_KEY_Left:
      case GDK_KEY_Right:
      case GDK_KEY_Home:
      case GDK_KEY_End: break;
      default: return false;
    }

    hide();
    return visible && keyval == GDK_KEY_Escape;
  }

  bool EntryCompletionController::acceptsStagedInput() const
  {
    return _entry.get_mapped() && _entry.is_sensitive() && _focusControllerPtr->contains_focus();
  }

  void EntryCompletionController::update()
  {
    if (_stagedPtr && (std::holds_alternative<ActivePreedit>(_stagedPtr->preedit) ||
                       std::holds_alternative<DismissedPreedit>(_stagedPtr->preedit)))
    {
      return;
    }

    auto const cursor =
      _stagedPtr ? _stagedPtr->delegate.property_cursor_position().get_value() : _entry.get_position();

    if (cursor < 0 || (_stagedPtr && !acceptsStagedInput()))
    {
      hide();
      return;
    }

    auto text = std::string{_entry.get_text()};

    if (!_stagedPtr)
    {
      present({.optResult = _provider(text, charOffsetToByteOffset(text, cursor))});
      return;
    }

    _stagedPtr->preedit = std::monostate{};
    auto& request = _stagedPtr->optRequest.emplace(StagedRequest{
      .text = std::move(text),
      .cursor = cursor,
      .selectionBound = _stagedPtr->delegate.property_selection_bound().get_value(),
      .generation = _stagedPtr->provider.generation(),
    });
    queryAndPresent(request);

    if (hasRows())
    {
      _listView.reveal(0);
    }
  }

  bool EntryCompletionController::hasActiveRequest() const noexcept
  {
    return _stagedPtr ? _stagedPtr->optRequest.has_value() : hasRows();
  }

  void EntryCompletionController::refreshPending()
  {
    if (_stagedPtr && _stagedPtr->optRequest && _stagedPtr->optRequest->pending)
    {
      invalidate();
    }
  }

  void EntryCompletionController::invalidate()
  {
    dismissIfStale();

    if (!_stagedPtr || !_stagedPtr->optRequest)
    {
      return;
    }

    auto const previous = _selectionPtr->get_selected();
    auto& request = _stagedPtr->optRequest.value();

    if (auto const selectedPtr = std::dynamic_pointer_cast<CompletionListItem>(_selectionPtr->get_selected_item());
        selectedPtr && !request.optSelectedText)
    {
      request.optSelectedText = selectedPtr->item().insertText;
    }

    queryAndPresent(request);

    if (auto const selected = _selectionPtr->get_selected(); selected != kInvalidListPosition && selected != previous)
    {
      _listView.reveal(selected);
    }
  }

  void EntryCompletionController::dismissIfStale()
  {
    if (!_stagedPtr || !_stagedPtr->optRequest)
    {
      return;
    }

    if (auto const& request = _stagedPtr->optRequest.value();
        request.generation != _stagedPtr->provider.generation() || !acceptsStagedInput() ||
        request.cursor != _stagedPtr->delegate.property_cursor_position().get_value() ||
        request.selectionBound != _stagedPtr->delegate.property_selection_bound().get_value() ||
        request.text != ::gtk_editable_get_text(GTK_EDITABLE(_entry.gobj())))
    {
      hide();
    }
  }

  void EntryCompletionController::hide()
  {
    if (_stagedPtr)
    {
      _stagedPtr->optRequest.reset();

      // Keep suppressing composition changes until preedit ends, but a dismissed edit cannot reopen.
      if (std::holds_alternative<ActivePreedit>(_stagedPtr->preedit))
      {
        _stagedPtr->preedit = DismissedPreedit{};
      }
    }

    clearRows();
    _dismissController.remove();
  }

  void EntryCompletionController::applySelected()
  {
    dismissIfStale();

    if (!hasRows())
    {
      hide();
      return;
    }

    auto selected = _selectionPtr ? _selectionPtr->get_selected() : kInvalidListPosition;

    if (selected == kInvalidListPosition || selected >= _itemsPtr->get_n_items())
    {
      selected = 0;
    }

    auto const itemPtr = std::dynamic_pointer_cast<CompletionListItem>(_itemsPtr->get_item(selected));

    if (!itemPtr)
    {
      hide();
      return;
    }

    auto const& replacement = itemPtr->item().insertText;
    auto text = std::string{_entry.get_text()};

    if (_replaceBegin > text.size() || _replaceEnd > text.size() || _replaceBegin > _replaceEnd)
    {
      hide();
      return;
    }

    text.replace(_replaceBegin, _replaceEnd - _replaceBegin, replacement);
    auto const newCursor = byteOffsetToCharOffset(text, _replaceBegin + replacement.size());

    replaceText(text, newCursor);
  }

  bool EntryCompletionController::tryMoveSelection(std::int32_t delta)
  {
    if (!_selectionPtr || !_itemsPtr || _itemsPtr->get_n_items() == 0)
    {
      return false;
    }

    auto const selected = _selectionPtr->get_selected();
    auto const itemCount = static_cast<std::int32_t>(_itemsPtr->get_n_items());
    auto const current = (selected == kInvalidListPosition) ? 0 : static_cast<std::int32_t>(selected);
    auto const next = wrapSelection(current, delta, itemCount);

    _selectionPtr->set_selected(static_cast<guint>(next));
    _listView.reveal(static_cast<guint>(next));
    return true;
  }

  bool EntryCompletionController::tryMovePageSelection(std::int32_t const direction)
  {
    if (!_selectionPtr || !_itemsPtr || _itemsPtr->get_n_items() == 0)
    {
      return false;
    }

    auto const selected = _selectionPtr->get_selected();
    auto const itemCount = static_cast<std::int32_t>(_itemsPtr->get_n_items());
    auto const current = (selected == kInvalidListPosition) ? 0 : static_cast<std::int32_t>(selected);
    std::int32_t pageItems = 1;

    if (auto const adjustmentPtr = _scrolledWindow.get_vadjustment(); adjustmentPtr)
    {
      auto const contentHeight = adjustmentPtr->get_upper();

      if (auto const viewportHeight = adjustmentPtr->get_page_size(); contentHeight > 0.0 && viewportHeight > 0.0)
      {
        pageItems = std::clamp(
          static_cast<std::int32_t>(viewportHeight * static_cast<double>(itemCount) / contentHeight), 1, itemCount);
      }
    }

    auto const next = static_cast<std::int32_t>(std::clamp<std::int64_t>(
      static_cast<std::int64_t>(current) + (static_cast<std::int64_t>(direction) * pageItems), 0, itemCount - 1));
    _selectionPtr->set_selected(static_cast<guint>(next));
    _listView.reveal(static_cast<guint>(next));
    return true;
  }

  void EntryCompletionController::setTextProgrammatically(Glib::ustring const& text)
  {
    replaceText(text, std::nullopt);
  }

  void EntryCompletionController::handlePreeditChanged(bool active)
  {
    auto& staged = *_stagedPtr;

    if (active)
    {
      if (auto* const current = std::get_if<ActivePreedit>(&staged.preedit); current != nullptr)
      {
        // An IM can commit one segment and start another without an intervening empty preedit.
        current->baseline = _entry.get_text().raw();
      }
      else if (!std::holds_alternative<DismissedPreedit>(staged.preedit))
      {
        hide();
        staged.preedit = ActivePreedit{.generation = staged.provider.generation(), .baseline = _entry.get_text().raw()};
      }

      return;
    }

    // An IM can commit before clearing preedit. Query that edit once, then ignore the trailing
    // changed notification for the same buffer. A commit after preedit goes through changed instead.
    auto text = std::string{_entry.get_text()};
    auto const* const current = std::get_if<ActivePreedit>(&staged.preedit);
    bool const committed =
      current != nullptr && current->baseline != text && current->generation == staged.provider.generation();
    staged.preedit = std::monostate{};

    if (committed && !_changedConnection.blocked())
    {
      update();
    }

    if (std::holds_alternative<std::monostate>(staged.preedit))
    {
      staged.preedit = EndedPreedit{std::move(text)};
    }
  }

  void EntryCompletionController::replaceText(Glib::ustring const& text, std::optional<std::int32_t> optCursor)
  {
    _changedConnection.block();
    _entry.set_text(text);

    if (optCursor)
    {
      _entry.set_position(*optCursor);
    }

    _changedConnection.unblock();

    if (_stagedPtr && std::holds_alternative<EndedPreedit>(_stagedPtr->preedit))
    {
      _stagedPtr->preedit = std::monostate{};
    }

    hide();
  }

  void EntryCompletionController::queryAndPresent(StagedRequest& request)
  {
    auto response = _stagedPtr->provider.query(request.text, charOffsetToByteOffset(request.text, request.cursor));
    request.pending = response.status.isPending();
    std::uint32_t selected = 0;

    if (auto const& optResult = response.optResult; optResult && !optResult->items.empty() && request.optSelectedText)
    {
      bool const sameSpan = _replaceBegin == optResult->replaceBegin && _replaceEnd == optResult->replaceEnd;

      if (sameSpan)
      {
        auto const it =
          std::ranges::find(optResult->items, request.optSelectedText.value(), &rt::CompletionItem::insertText);

        if (it != optResult->items.end())
        {
          selected = static_cast<std::uint32_t>(it - optResult->items.begin());
        }
      }

      if (!sameSpan || response.status.isDefinitive())
      {
        request.optSelectedText.reset();
      }
    }

    // An automatic fallback on the literal page must not replace the user's choice while aliases load.
    _stagedPtr->rowChanged.block();
    present(std::move(response), selected);
    _stagedPtr->rowChanged.unblock();
  }

  void EntryCompletionController::present(rt::CompletionResponse response, std::uint32_t selected)
  {
    if (auto& optResult = response.optResult; !optResult || optResult->items.empty())
    {
      if (response.status.isDefinitive())
      {
        hide();
        return;
      }

      clearRows();
    }
    else
    {
      updateRows(*optResult, selected);
    }

    auto const buttons = _stagedPtr ? DismissButtons::Any : DismissButtons::Primary;
    _dismissController.install(_entry, {&_entry, &_popover}, [this] { hide(); }, buttons);

    if (hasRows() && !_popover.get_visible())
    {
      _popover.popup();
    }
  }

  void EntryCompletionController::updateRows(rt::CompletionResult& result, std::uint32_t selected)
  {
    _replaceBegin = result.replaceBegin;
    _replaceEnd = result.replaceEnd;
    auto const oldSize = _itemsPtr->get_n_items();
    guint keep = 0;

    if (_stagedPtr)
    {
      while (keep < oldSize && keep < result.items.size())
      {
        if (auto const rowPtr = std::dynamic_pointer_cast<CompletionListItem>(_itemsPtr->get_item(keep));
            !rowPtr || rowPtr->item() != result.items[keep])
        {
          break;
        }

        ++keep;
      }
    }

    bool const rowsChanged = keep != oldSize || keep != result.items.size();

    if (rowsChanged)
    {
      auto newItems = std::vector<Glib::RefPtr<Glib::Object>>{};
      newItems.reserve(result.items.size() - keep);

      for (std::size_t index = keep; index < result.items.size(); ++index)
      {
        newItems.push_back(CompletionListItem::create(std::move(result.items[index])));
      }

      _itemsPtr->splice(keep, oldSize - keep, newItems);
    }

    if (_selectionPtr->get_selected() != selected)
    {
      _selectionPtr->set_selected(selected);
    }

    if (!_stagedPtr)
    {
      _listView.reveal(selected);
    }
    else if (rowsChanged && _popover.get_visible())
    {
      _popover.present();

      // Before layout, GTK can anchor a zero-height row just below the viewport.
      _listView.deferScrollingUntilLayout(_popover);
    }
  }

  bool EntryCompletionController::hasRows() const noexcept
  {
    return _itemsPtr && _itemsPtr->get_n_items() != 0;
  }

  void EntryCompletionController::clearRows()
  {
    _listView.cancelLayoutScroll();

    if (hasRows())
    {
      _itemsPtr->remove_all();
    }

    if (_popover.get_visible())
    {
      _popover.popdown();
    }
  }
} // namespace ao::gtk
