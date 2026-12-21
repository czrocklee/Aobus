// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/common/TextField.h"
#include "tui/input/Keymap.h"
#include "tui/preference/SettingsEditor.h"
#include <ao/i18n/MessageCatalog.h>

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
    using i18n::MessageId;

    ftxui::Element settingsArrowButton(MouseBindings& bindings, bool const vertical, std::string const& label)
    {
      using namespace ftxui;
      return hbox({
        bindings.bind(
          text(vertical ? "↑" : "←") | style::accent() | bold, vertical ? Event::ArrowUp : Event::ArrowLeft),
        text("/") | style::accent() | bold,
        bindings.bind(
          text(vertical ? "↓" : "→") | style::accent() | bold, vertical ? Event::ArrowDown : Event::ArrowRight),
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
    auto const button = [&](std::string_view const key, MessageId const id, Event event)
    {
      auto const label = ellipsizeToCellWidth(i18n::requiredText(_textCatalog, id), columns - cellWidth(key) - 1);
      append(
        _mouseBindings.bind(style::shortcutChip(key, label), std::move(event)), cellWidth(key) + 1 + cellWidth(label));
    };
    auto const arrows = [&](bool const vertical, MessageId const id)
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
      button("Enter", MessageId::TuiSettingsActionDiscard, Event::Return);
      button("Ctrl+R", MessageId::TuiSettingsActionRetry, Event::CtrlR);
      button("Esc", MessageId::TuiSettingsActionKeepEditing, Event::Escape);
      return finish();
    }

    if (_optPreferenceCandidate || _optKeymapCandidate)
    {
      button("Ctrl+R", MessageId::TuiSettingsActionRetry, Event::CtrlR);
      button("Ctrl+G", MessageId::TuiSettingsActionDiscard, Event::CtrlG);
      button("Esc", MessageId::CommonClose, Event::Escape);
      return finish();
    }

    if (_editingChord || _editingTitle)
    {
      if (!_editingTitle || _titleError.empty())
      {
        button("Enter", MessageId::CommonSave, Event::Return);
      }

      button("Esc", MessageId::CommonCancel, Event::Escape);
      return finish();
    }

    if (_choosingLanguage)
    {
      arrows(true, MessageId::TuiSettingsActionChoose);
      button("Enter", MessageId::CommonApply, Event::Return);
      button("Esc", MessageId::CommonCancel, Event::Escape);
      return finish();
    }

    if (_search.isActive())
    {
      if (_search.matches(actionLabel(_row) + " " + std::string{actionDescriptors()[_row].actionId}))
      {
        arrows(true, MessageId::TuiSettingsActionChoose);
        button("Enter", MessageId::TuiSettingsActionEdit, Event::Return);
      }

      button("Esc", MessageId::TuiSettingsActionClear, Event::Escape);
      return finish();
    }

    if (_page == SettingsPage::Keyboard)
    {
      auto const chords = _keymap.chordsFor(actionDescriptors()[_row].actionId);
      button("/", MessageId::TuiSettingsActionSearch, Event::Character("/"));

      if (chords.size() > 1)
      {
        arrows(false, MessageId::TuiSettingsActionBinding);
      }

      button("Enter", MessageId::TuiSettingsActionEdit, Event::Return);
      button("a", MessageId::CommonAdd, Event::Character("a"));

      if (!chords.empty())
      {
        button("Delete", MessageId::CommonRemove, Event::Delete);
      }

      button("r", MessageId::CommonReset, Event::Character("r"));
    }
    else if (isTitleRow(_row))
    {
      button("Enter", MessageId::TuiSettingsActionEdit, Event::Return);
    }
    else if (_page == SettingsPage::General)
    {
      button("Enter", MessageId::TuiSettingsActionChoose, Event::Return);
    }
    else
    {
      arrows(false, MessageId::TuiSettingsActionChange);
    }

    button("Tab", MessageId::TuiSettingsActionPages, Event::Tab);
    button("Esc", MessageId::CommonClose, Event::Escape);
    return finish();
  }

  ftxui::Element SettingsEditor::renderFooter(std::int32_t const columns) const
  {
    using namespace ftxui;
    auto rows = Elements{};

    if (_confirmClose)
    {
      rows.push_back(paragraph(i18n::requiredText(_textCatalog, MessageId::TuiSettingsClosePrompt)));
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
