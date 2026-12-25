// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/command/Command.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/input/Keymap.h"
#include "tui/preference/SettingsEditor.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/uimodel/input/KeyChord.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::tui
{
  std::vector<std::string> SettingsEditor::keyboardLabels() const
  {
    auto labels = std::vector<std::string>{};

    for (std::size_t index = 0; index < actionDescriptors().size(); ++index)
    {
      labels.push_back(actionLabel(index) + " " + std::string{actionDescriptors()[index].actionId});
    }

    return labels;
  }

  void SettingsEditor::applyKeymap(uimodel::KeymapModel candidate)
  {
    auto const chords = candidate.chordsFor(actionDescriptors()[_row].actionId);
    _chord = std::min(_chord, chords.empty() ? std::size_t{0} : chords.size() - 1);

    if (auto const res = _outputs.applyKeymap(candidate); !res)
    {
      _diagnostic = i18n::requiredFormat(
        _textCatalog, i18n::SharedMessageId::SettingsSaveFailed, {{"detail", res.error().message}});
      _optKeymapCandidate = std::move(candidate);
      return;
    }

    _optKeymapCandidate.reset();
    _confirmClose = false;
    _diagnostic.clear();
  }

  void SettingsEditor::handleChordEditing(ftxui::Event const& event)
  {
    if (event == ftxui::Event::Escape)
    {
      _editingChord = false;
      _diagnostic.clear();
      return;
    }

    if (event != ftxui::Event::Return)
    {
      std::ignore = _chordInput.tryApplyEvent(event);
      return;
    }

    auto const optChord = uimodel::KeyChord::parse(_chordInput.value());

    if (!optChord)
    {
      _diagnostic =
        i18n::requiredFormat(_textCatalog, i18n::TuiMessageId::SettingsInvalidChord, {{"example", "Ctrl+P"}});
      return;
    }

    auto const& action = actionDescriptors()[_row];
    auto const eventRes = validateActionBinding(_keymap, action.actionId, *optChord);

    if (!eventRes)
    {
      reportBindingError(eventRes.error());
      return;
    }

    auto const chords = _keymap.chordsFor(action.actionId);
    auto candidate = _keymap;

    // Terminal aliases for one action represent a single physical binding.
    for (std::size_t index = 0; index < chords.size(); ++index)
    {
      if ((!_addingChord && index == _chord) || eventForChord(chords[index]) == *eventRes)
      {
        std::ignore = candidate.tryUnbind(action.actionId, chords[index]);
      }
    }

    std::ignore = candidate.tryBind(action.actionId, *optChord);
    _editingChord = false;
    applyKeymap(std::move(candidate));
  }

  void SettingsEditor::reportBindingError(Error const& error)
  {
    auto const conflict = error.code == Error::Code::Conflict;
    auto const message = conflict ? i18n::TuiMessageId::SettingsConflict : i18n::TuiMessageId::SettingsUnsupported;
    auto detail = error.message;

    if (conflict)
    {
      auto const descriptors = actionDescriptors();
      auto const it = std::ranges::find(descriptors, detail, &ActionDescriptor::actionId);

      if (it != descriptors.end())
      {
        detail = actionLabel(static_cast<std::size_t>(it - descriptors.begin()));
      }
    }

    _diagnostic = i18n::requiredFormat(_textCatalog, message, {{"detail", detail}});
  }

  void SettingsEditor::handleKeyboard(ftxui::Event const& event)
  {
    if (_editingChord)
    {
      handleChordEditing(event);
      return;
    }

    auto const& action = actionDescriptors()[_row];
    auto const chords = _keymap.chordsFor(action.actionId);
    _chord = std::min(_chord, chords.empty() ? std::size_t{0} : chords.size() - 1);

    if (event == ftxui::Event::ArrowLeft || event == ftxui::Event::ArrowRight)
    {
      _chord = movedIndex(_chord, event == ftxui::Event::ArrowLeft ? -1 : 1, chords.size());
    }
    else if (event == ftxui::Event::Return || event == ftxui::Event::Insert || event == ftxui::Event::Character("a"))
    {
      _addingChord = event != ftxui::Event::Return || chords.empty();
      _chordInput.reset(_addingChord ? std::string{} : chords[_chord].toString());
      _editingChord = true;
      _diagnostic.clear();
    }
    else if (event == ftxui::Event::Delete && !chords.empty())
    {
      auto candidate = _keymap;
      std::ignore = candidate.tryUnbind(action.actionId, chords[_chord]);
      // Removal is a recovery operation even if another saved chord is unsupported.
      applyKeymap(std::move(candidate));
    }
    else if (event == ftxui::Event::Character("r"))
    {
      auto candidate = _keymap;
      candidate.resetToDefault(action.actionId);

      if (auto const res = validateActionBindings(candidate, action.actionId); !res)
      {
        reportBindingError(res.error());
        return;
      }

      applyKeymap(std::move(candidate));
    }
  }

  std::string SettingsEditor::actionLabel(std::size_t const index) const
  {
    auto const& descriptor = actionDescriptors()[index];

    if (auto const optCommand = commandActionForKeyAction(descriptor.action); optCommand)
    {
      for (auto const& alias : commandAliasSpecs())
      {
        if (alias.action == *optCommand)
        {
          return std::string{i18n::requiredText(_textCatalog, alias.detail)};
        }
      }
    }

    switch (descriptor.action)
    {
      case KeyAction::BeginPanelResize:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::BeginPanelResize)};
      case KeyAction::FocusDetails:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::DetailFocus)};
      case KeyAction::SwitchWorkspaceFocus:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::NavigationFocus)};
      case KeyAction::OpenQuickFilter:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::ShellDetailQuickFilter)};
      case KeyAction::OpenCommandPalette:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::SettingsPalette)};
      case KeyAction::PreviousRow:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::SettingsPreviousRow)};
      case KeyAction::NextRow:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::SettingsNextRow)};
      case KeyAction::PreviousSection:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::SettingsPreviousGroup)};
      case KeyAction::NextSection:
        return std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::SettingsNextGroup)};
      case KeyAction::SeekBackward:
        return std::string{i18n::requiredText(_textCatalog, i18n::SharedMessageId::SettingsSeekBack)};
      case KeyAction::SeekForward:
        return std::string{i18n::requiredText(_textCatalog, i18n::SharedMessageId::SettingsSeekForward)};
      case KeyAction::VolumeDown:
        return std::string{i18n::requiredText(_textCatalog, i18n::SharedMessageId::SettingsVolumeDown)};
      case KeyAction::VolumeUp:
        return std::string{i18n::requiredText(_textCatalog, i18n::SharedMessageId::SettingsVolumeUp)};
      default: return descriptor.actionId;
    }
  }

  ftxui::Element SettingsEditor::renderKeyboard(std::int32_t const columns) const
  {
    using namespace ftxui;
    auto rows = Elements{};

    _rowBoxes.assign(rowCount(), kEmptyMouseBox);
    auto const labels = keyboardLabels();

    for (std::size_t index = 0; index < rowCount(); ++index)
    {
      if (!_search.matches(labels[index]))
      {
        continue;
      }

      auto cells = Elements{};
      cells.reserve(8);
      cells.push_back(text(ellipsizeToCellWidth(actionLabel(index), columns / 2)) | size(WIDTH, EQUAL, columns / 2));
      auto const& keymap = _optKeymapCandidate ? *_optKeymapCandidate : _keymap;
      auto const chords = keymap.chordsFor(actionDescriptors()[index].actionId);

      if (chords.empty())
      {
        _chordBoxes.push_back(ChordHit{.row = index});
        cells.push_back(text(i18n::requiredText(_textCatalog, i18n::SharedMessageId::SettingsUnbound)) |
                        ftxui::reflect(_chordBoxes.back().box));
      }

      for (std::size_t chordIndex = 0; chordIndex < chords.size(); ++chordIndex)
      {
        auto const selected = index == _row && chordIndex == _chord;
        _chordBoxes.push_back(ChordHit{.row = index, .chord = chordIndex});
        cells.push_back(text((selected ? "[" : " ") + keyChordLabel(chords[chordIndex]) + (selected ? "] " : "  ")) |
                        ftxui::reflect(_chordBoxes.back().box));
      }

      auto rowPtr = hbox(std::move(cells));
      rows.push_back((index == _row ? std::move(rowPtr) | style::selected() | focus : rowPtr) |
                     ftxui::reflect(_rowBoxes[index]));
    }

    if (rows.empty())
    {
      rows.push_back(text(i18n::requiredText(_textCatalog, i18n::TuiMessageId::ListSearchEmpty)));
    }

    auto warningPtr = emptyElement();

    if (auto const id = actionDescriptors()[_row].actionId; _search.matches(labels[_row]))
    {
      if (auto const res = validateActionBindings(_keymap, id); !res)
      {
        warningPtr = style::panelBody(
          paragraph(i18n::requiredFormat(
            _textCatalog, i18n::SharedMessageId::SettingsStoredIssue, {{"detail", res.error().message}})) |
          style::warning());
      }
    }

    return vbox({
             style::panelBody(paragraph(i18n::requiredText(_textCatalog, i18n::TuiMessageId::SettingsKeyboardScope))),
             _search.isActive() ? style::panelBody(_search.render(_textCatalog, !_editingChord)) : emptyElement(),
             style::scrollablePanelBody(vbox(std::move(rows)) | vscroll_indicator | yframe | flex |
                                        reflect(_keyboardViewport)),
             std::move(warningPtr),
           }) |
           flex;
  }
} // namespace ao::tui
