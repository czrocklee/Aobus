// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/track/TrackQuickFilter.h"

#include "linux-gtk/common/AccessibleLabel.h"
#include "linux-gtk/completion/EntryCompletionController.h"
#include "linux-gtk/i18n/GtkText.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/uimodel/library/track/TrackFilterView.h>

#include <gdkmm/enums.h>
#include <glibmm/main.h>
#include <glibmm/value.h>
#include <gobject/gtype.h>
#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/droptarget.h>
#include <gtkmm/entry.h>
#include <gtkmm/enums.h>
#include <gtkmm/eventcontrollerfocus.h>
#include <sigc++/connection.h>
#include <sigc++/functors/mem_fun.h>
#include <sigc++/functors/slot.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ao::gtk
{
  namespace
  {
    constexpr auto kFilterDebounceInterval = std::chrono::milliseconds{200};

    sigc::connection scheduleDefaultDebounce(std::chrono::milliseconds interval, sigc::slot<bool()> callback)
    {
      return Glib::signal_timeout().connect(std::move(callback), interval.count());
    }

    std::optional<std::string> stringFromDropValue(Glib::ValueBase const& value)
    {
      if (value.gobj()->g_type != G_TYPE_STRING)
      {
        return std::nullopt;
      }

      auto stringValue = Glib::Value<std::string>{};
      stringValue.init(value.gobj());
      return stringValue.get();
    }
  } // namespace

  TrackQuickFilter::TrackQuickFilter(rt::CompletionService& completion,
                                     rt::ViewService& views,
                                     rt::WorkspaceService& workspace,
                                     i18n::MessageCatalog const& textCatalog,
                                     DebounceScheduler debounceScheduler)
    : Gtk::Box{Gtk::Orientation::HORIZONTAL, 0}
    , _completer{completion}
    , _completionController{_entry,
                            textCatalog,
                            StagedCompletionProvider{
                              .query =
                                [this, &workspace](std::string_view text, std::size_t cursor)
                              {
                                if (_filterViewModel.observedFocusGeneration() != workspace.focusGeneration())
                                {
                                  return rt::CompletionResponse{};
                                }

                                return _completer.query(text, cursor);
                              },
                              .generation = [&workspace] { return workspace.focusGeneration(); },
                            },
                            EntryCompletionControllerOptions{.acceptOnReturn = true}}
    , _debounceScheduler{std::move(debounceScheduler)}
    , _textChangedConn{_entry.signal_changed().connect(
        sigc::mem_fun(*this, &TrackQuickFilter::handleFilterTextChanged))}
    , _filterViewModel{views,
                       workspace,
                       textCatalog,
                       [this](ao::uimodel::TrackFilterViewState const& state) { applyState(state); }}
  {
    add_css_class("ao-quick-filter");
    set_hexpand(true);

    _entry.add_css_class("ao-quick-filter-entry");
    _entry.set_placeholder_text(gtkText(textCatalog, i18n::SharedMessageId::LibraryQuickFilterPlaceholder));
    _entry.set_hexpand(true);
    _entry.set_icon_from_icon_name("system-search-symbolic", Gtk::Entry::IconPosition::PRIMARY);
    _entry.set_icon_sensitive(Gtk::Entry::IconPosition::PRIMARY, false);

    _clearButton.add_css_class("ao-quick-filter-action");
    _clearButton.add_css_class("ao-quick-filter-clear");
    _clearButton.set_icon_name("edit-clear-symbolic");
    _clearButton.set_has_frame(false);
    setTooltipAndAccessibleLabel(_clearButton, gtkText(textCatalog, i18n::SharedMessageId::LibraryClearFilter));
    _clearButton.set_visible(false);
    _clearButton.signal_clicked().connect(sigc::mem_fun(*this, &TrackQuickFilter::handleClearClicked));

    _createSmartListButton.add_css_class("ao-quick-filter-action");
    _createSmartListButton.add_css_class("ao-quick-filter-create");
    _createSmartListButton.set_icon_name("list-add-symbolic");
    _createSmartListButton.set_has_frame(false);
    setTooltipAndAccessibleLabel(
      _createSmartListButton, gtkText(textCatalog, i18n::SharedMessageId::ListCreateFromFilter));
    _createSmartListButton.set_sensitive(false);
    _createSmartListButton.signal_clicked().connect(
      sigc::mem_fun(*this, &TrackQuickFilter::handleCreateSmartListClicked));

    append(_entry);
    append(_clearButton);
    append(_createSmartListButton);

    _focusControllerPtr = Gtk::EventControllerFocus::create();
    _focusControllerPtr->signal_enter().connect([this] { setActive(true); });
    _focusControllerPtr->signal_leave().connect([this] { setActive(false); });
    add_controller(_focusControllerPtr);

    auto const dropTargetPtr = Gtk::DropTarget::create(Glib::Value<std::string>::value_type(), Gdk::DragAction::COPY);
    dropTargetPtr->signal_drop().connect(
      [this](Glib::ValueBase const& value, double /*x*/, double /*y*/)
      {
        if (auto const optText = stringFromDropValue(value); optText)
        {
          _entry.set_text(*optText);
          return true;
        }

        return false;
      },
      false);

    _entry.add_controller(dropTargetPtr);

    _quickReadySub = completion.onQuickReady([this] { _completionController.refreshPending(); });
    _quickInvalidatedSub = completion.onQuickInvalidated(
      [this]
      {
        if (!_completionController.hasActiveRequest())
        {
          return;
        }

        // Never rebuild the synchronous vocabulary during library publication.
        if (!_quickReadySub || uimodel::isExplicitTrackFilterExpression(_entry.get_text().raw()))
        {
          _completionController.hide();
          return;
        }

        _completionController.invalidate();
      });
  }

  TrackQuickFilter::~TrackQuickFilter()
  {
    _quickInvalidatedSub.reset();
    _quickReadySub.reset();
    _debounceTimer.disconnect();
    _textChangedConn.disconnect();
  }

  void TrackQuickFilter::setText(Glib::ustring const& text)
  {
    _entry.set_text(text);
  }

  Glib::ustring TrackQuickFilter::text() const
  {
    return _entry.get_text();
  }

  void TrackQuickFilter::setPosition(std::int32_t position)
  {
    _entry.set_position(position);
  }

  std::int32_t TrackQuickFilter::position() const
  {
    return _entry.get_position();
  }

  void TrackQuickFilter::handleFilterTextChanged()
  {
    auto const text = _entry.get_text();

    // IME preedit can emit changed without changing the editable text.
    if (text.raw() == _renderedText)
    {
      return;
    }

    _filterViewModel.editFilter(text.raw());
    _debounceTimer.disconnect();
    auto callback = sigc::slot<bool()>{[this]
                                       {
                                         _filterViewModel.commitDraft();
                                         return false;
                                       }};

    _debounceTimer = _debounceScheduler ? _debounceScheduler(kFilterDebounceInterval, std::move(callback))
                                        : scheduleDefaultDebounce(kFilterDebounceInterval, std::move(callback));
  }

  void TrackQuickFilter::handleClearClicked()
  {
    _entry.set_text({});
    _entry.grab_focus();
  }

  void TrackQuickFilter::handleCreateSmartListClicked()
  {
    if (_createSmartListButton.get_sensitive() && !_resolvedExpression.empty())
    {
      _signalCreateSmartListRequested.emit(_resolvedExpression);
    }
  }

  void TrackQuickFilter::applyState(ao::uimodel::TrackFilterViewState const& view)
  {
    _completionController.dismissIfStale();
    _renderedText = view.entryText;
    set_sensitive(view.enabled);
    _resolvedExpression = view.resolvedExpression;

    if (_entry.get_text().raw() != view.entryText)
    {
      _textChangedConn.block();
      _completionController.setTextProgrammatically(view.entryText);
      _textChangedConn.unblock();
    }

    if (view.hasError)
    {
      add_css_class("ao-query-invalid");
      _entry.add_css_class("ao-query-invalid");
    }
    else
    {
      remove_css_class("ao-query-invalid");
      _entry.remove_css_class("ao-query-invalid");
    }

    set_tooltip_text(view.tooltip);
    _entry.set_tooltip_text(view.tooltip);
    _createSmartListButton.set_sensitive(view.canCreateSmartList);
    updateClearButton();
  }

  void TrackQuickFilter::updateClearButton()
  {
    _clearButton.set_visible(!_entry.get_text().empty());
  }

  void TrackQuickFilter::setActive(bool active)
  {
    if (active)
    {
      add_css_class("ao-quick-filter-active");
    }
    else
    {
      remove_css_class("ao-quick-filter-active");
    }
  }
} // namespace ao::gtk
