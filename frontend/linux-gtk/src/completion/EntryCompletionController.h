// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "linux-gtk/common/DismissController.h"
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/completion/CompletionResult.h>

#include <glibmm/object.h>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <gtkmm/entry.h>
#include <gtkmm/eventcontrollerfocus.h>
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/gestureclick.h>
#include <gtkmm/listview.h>
#include <gtkmm/popover.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/singleselection.h>
#include <sigc++/scoped_connection.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace Gio
{
  template<typename T>
  class ListStore;
}

namespace ao::gtk
{
  struct EntryCompletionControllerOptions final
  {
    bool acceptOnReturn = false;
  };

  struct StagedCompletionProvider final
  {
    compat::MoveOnlyFunction<rt::CompletionResponse(std::string_view text, std::size_t cursor)> query;
    compat::MoveOnlyFunction<std::uint64_t()> generation;
  };

  class EntryCompletionController final
  {
  public:
    EntryCompletionController(Gtk::Entry& entry,
                              i18n::MessageCatalog textCatalog,
                              rt::CompletionProvider provider,
                              EntryCompletionControllerOptions options = {});
    EntryCompletionController(Gtk::Entry& entry,
                              i18n::MessageCatalog textCatalog,
                              StagedCompletionProvider provider,
                              EntryCompletionControllerOptions options = {});
    ~EntryCompletionController();

    EntryCompletionController(EntryCompletionController const&) = delete;
    EntryCompletionController& operator=(EntryCompletionController const&) = delete;
    EntryCompletionController(EntryCompletionController&&) = delete;
    EntryCompletionController& operator=(EntryCompletionController&&) = delete;

    void update();
    bool hasActiveRequest() const noexcept;
    void refreshPending();
    void invalidate();
    void dismissIfStale();
    void hide();
    void applySelected();
    bool tryMoveSelection(std::int32_t delta);

    void setTextProgrammatically(Glib::ustring const& text);

  private:
    struct StagedRequest;
    struct StagedState;

    class SuggestionList final : public Gtk::ListView
    {
    public:
      void reveal(std::uint32_t position);
      void deferScrollingUntilLayout(Gtk::Popover& popover);
      void cancelLayoutScroll();

    protected:
      void size_allocate_vfunc(int width, int height, int baseline) override;

    private:
      sigc::scoped_connection _scrollAfterLayout;
      sigc::scoped_connection _manualScroll;
      std::optional<std::uint32_t> _optScrollPosition;
    };

    bool tryHandleKeyPressed(std::uint32_t keyval);
    bool tryMovePageSelection(std::int32_t direction);
    bool acceptsStagedInput() const;
    void handlePreeditChanged(bool active);
    void replaceText(Glib::ustring const& text, std::optional<std::int32_t> optCursor);
    void queryAndPresent(StagedRequest& request);
    void present(rt::CompletionResponse response, std::uint32_t selected = 0);
    void updateRows(rt::CompletionResult& result, std::uint32_t selected);
    bool hasRows() const noexcept;
    void clearRows();

    Gtk::Entry& _entry;
    i18n::MessageCatalog _textCatalog;
    rt::CompletionProvider _provider;
    std::unique_ptr<StagedState> _stagedPtr;
    EntryCompletionControllerOptions _options;
    Gtk::Popover _popover;
    Gtk::ScrolledWindow _scrolledWindow;
    SuggestionList _listView;
    sigc::scoped_connection _changedConnection;
    sigc::scoped_connection _closeConnection;
    // Owned by _entry once installed; kept here so the destructor can remove them, otherwise their
    // lambdas would outlive `this` on a borrowed entry that survives this controller (e.g. when a
    // host re-installs a fresh provider on the same entry) and fire into freed memory.
    Glib::RefPtr<Gtk::EventControllerKey> _keyControllerPtr;
    Glib::RefPtr<Gtk::EventControllerKey> _popoverKeyControllerPtr;
    Glib::RefPtr<Gtk::GestureClick> _clickControllerPtr;
    Glib::RefPtr<Gtk::EventControllerFocus> _focusControllerPtr;
    DismissController _dismissController;
    Glib::RefPtr<Gio::ListStore<Glib::Object>> _itemsPtr;
    Glib::RefPtr<Gtk::SingleSelection> _selectionPtr;
    std::size_t _replaceBegin = 0;
    std::size_t _replaceEnd = 0;
  };
} // namespace ao::gtk
