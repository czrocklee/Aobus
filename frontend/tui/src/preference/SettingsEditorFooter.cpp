// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/common/TextField.h"
#include "tui/input/Keymap.h"
#include "tui/preference/SettingsEditor.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui
{
  namespace
  {
    using i18n::SharedMessageId;

    ftxui::Element settingsArrowButton(MouseBindings& bindings, bool const vertical, std::string const& label)
    {
      using namespace ftxui;
      return hbox({
        bindings.bind(text(vertical ? "↑" : "←") | style::accent(), vertical ? Event::ArrowUp : Event::ArrowLeft),
        text("/") | style::accent(),
        bindings.bind(text(vertical ? "↓" : "→") | style::accent(), vertical ? Event::ArrowDown : Event::ArrowRight),
        bindings.bind(text(" " + label), vertical ? Event::ArrowDown : Event::ArrowRight),
      });
    }
  } // namespace

  ftxui::Element SettingsEditor::renderFooterActions(std::int32_t const columns) const
  {
    using namespace ftxui;
    auto rows = Elements{};
    auto parts = Elements{};
    std::int32_t usedColumns = 0;
    auto flush = [&]
    {
      parts.insert(parts.begin(), filler());
      rows.push_back(hbox(std::move(parts)));
      parts = Elements{};
      usedColumns = 0;
    };
    auto append = [&](Element chipPtr, std::int32_t const width)
    {
      if (!parts.empty() && usedColumns + 3 + width > columns)
      {
        flush();
      }

      if (!parts.empty())
      {
        parts.push_back(style::mutedSeparator());
        usedColumns += 3;
      }

      parts.push_back(std::move(chipPtr));
      usedColumns += width;
    };
    auto const button = [&](std::string_view const key, i18n::MessageRef const id, Event event)
    {
      auto const label = ellipsizeToCellWidth(i18n::requiredText(_textCatalog, id), columns - cellWidth(key) - 1);
      append(
        _mouseBindings.bind(style::shortcutChip(key, label), std::move(event)), cellWidth(key) + 1 + cellWidth(label));
    };
    auto const arrows = [&](bool const vertical, i18n::TuiMessageId const id)
    {
      auto const label = ellipsizeToCellWidth(i18n::requiredText(_textCatalog, id), columns - 4);
      append(settingsArrowButton(_mouseBindings, vertical, label), 4 + cellWidth(label));
    };

    auto const finish = [&]
    {
      flush();
      return vbox(std::move(rows));
    };

    if (_confirmClose)
    {
      button("Enter", SharedMessageId::SettingsActionDiscard, Event::Return);
      button("Ctrl+R", SharedMessageId::SettingsActionRetry, Event::CtrlR);
      button("Esc", SharedMessageId::SettingsActionKeepEditing, Event::Escape);
      return finish();
    }

    if (_optPreferenceCandidate || _optKeymapCandidate)
    {
      button("Ctrl+R", SharedMessageId::SettingsActionRetry, Event::CtrlR);
      button("Ctrl+G", SharedMessageId::SettingsActionDiscard, Event::CtrlG);
      button("Esc", SharedMessageId::CommonClose, Event::Escape);
      return finish();
    }

    if (_editingChord || _editingTitle)
    {
      if (!_editingTitle || _titleError.empty())
      {
        button("Enter", SharedMessageId::CommonSave, Event::Return);
      }

      button("Esc", SharedMessageId::CommonCancel, Event::Escape);
      return finish();
    }

    if (_choosingLanguage)
    {
      arrows(true, i18n::TuiMessageId::SettingsActionChoose);
      button("Enter", SharedMessageId::CommonApply, Event::Return);
      button("Esc", SharedMessageId::CommonCancel, Event::Escape);
      return finish();
    }

    if (_search.isActive())
    {
      if (_search.matches(actionLabel(_row) + " " + std::string{actionDescriptors()[_row].actionId}))
      {
        arrows(true, i18n::TuiMessageId::SettingsActionChoose);
        button("Enter", i18n::TuiMessageId::SettingsActionEdit, Event::Return);
      }

      button("Esc", i18n::TuiMessageId::SettingsActionClear, Event::Escape);
      return finish();
    }

    if (_page == SettingsPage::Keyboard)
    {
      auto const chords = _keymap.chordsFor(actionDescriptors()[_row].actionId);
      button("/", i18n::TuiMessageId::SettingsActionSearch, Event::Character("/"));

      if (chords.size() > 1)
      {
        arrows(false, i18n::TuiMessageId::SettingsActionBinding);
      }

      button("Enter", i18n::TuiMessageId::SettingsActionEdit, Event::Return);
      button("a", SharedMessageId::CommonAdd, Event::Character("a"));

      if (!chords.empty())
      {
        button("Delete", SharedMessageId::CommonRemove, Event::Delete);
      }

      button("r", SharedMessageId::CommonReset, Event::Character("r"));
    }
    else if (isTitleRow(_row))
    {
      button("Enter", i18n::TuiMessageId::SettingsActionEdit, Event::Return);
    }
    else if (_page == SettingsPage::General)
    {
      button("Enter", i18n::TuiMessageId::SettingsActionChoose, Event::Return);
    }
    else
    {
      arrows(false, i18n::TuiMessageId::SettingsActionChange);
    }

    button("Tab", i18n::TuiMessageId::SettingsActionPages, Event::Tab);
    button("Esc", SharedMessageId::CommonClose, Event::Escape);
    return finish();
  }

  ftxui::Element SettingsEditor::renderFooter(std::int32_t const columns) const
  {
    using namespace ftxui;
    auto rows = Elements{};

    if (_confirmClose)
    {
      rows.push_back(paragraph(i18n::requiredText(_textCatalog, SharedMessageId::SettingsClosePrompt)));
    }
    else
    {
      if (!_diagnostic.empty())
      {
        rows.push_back(paragraph(_diagnostic) | style::danger());
      }

      if (_editingChord)
      {
        rows.push_back(textFieldValue(_chordInput, &_chordTextBox) | ftxui::reflect(_chordInputBox));
      }
    }

    rows.push_back(renderFooterActions(columns));
    return vbox(std::move(rows));
  }
} // namespace ao::tui
