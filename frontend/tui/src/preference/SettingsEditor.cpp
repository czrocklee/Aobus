// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/preference/SettingsEditor.h"

#include "tui/common/MouseBindings.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/image/CoverArt.h"
#include "tui/input/Keymap.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/Render.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    constexpr std::int32_t kTitleControlColumns = 6;
    enum class AppearancePreference : std::uint8_t
    {
      DimBackdrop,
      ReducedMotion,
      CoverArt,
      PanelSeparator,
      RevealIndicators,
      TerminalTitle,
      TerminalSoul,
    };

    struct AppearanceRow final
    {
      AppearancePreference preference;
      i18n::TuiMessageId label;
    };

    constexpr std::int32_t kPreferenceControlColumns = 6;

    using i18n::SharedMessageId;
    constexpr auto kPages = std::to_array<i18n::MessageRef>({
      SharedMessageId::SettingsPageGeneral,
      SharedMessageId::SettingsPageAppearance,
      i18n::TuiMessageId::SettingsInteraction,
      SharedMessageId::SettingsPageKeyboard,
    });
    constexpr auto kAppearanceRows = std::to_array<AppearanceRow>({
      {.preference = AppearancePreference::DimBackdrop, .label = i18n::TuiMessageId::SettingsDim},
      {.preference = AppearancePreference::ReducedMotion, .label = i18n::TuiMessageId::SettingsMotion},
      {.preference = AppearancePreference::CoverArt, .label = i18n::TuiMessageId::SettingsCover},
      {.preference = AppearancePreference::PanelSeparator, .label = i18n::TuiMessageId::SettingsSeparator},
      {
        .preference = AppearancePreference::RevealIndicators,
        .label = i18n::TuiMessageId::SettingsRevealIndicatorsOnHover,
      },
      {.preference = AppearancePreference::TerminalTitle, .label = i18n::TuiMessageId::SettingsTerminalTitle},
      {.preference = AppearancePreference::TerminalSoul, .label = i18n::TuiMessageId::SettingsTerminalSoul},
    });
    constexpr auto kInteractionLabels = std::to_array<i18n::TuiMessageId>({
      i18n::TuiMessageId::SettingsMouse,
      i18n::TuiMessageId::SettingsWheel,
      i18n::TuiMessageId::SettingsSeek,
      i18n::TuiMessageId::SettingsVolume,
      i18n::TuiMessageId::SettingsHover,
    });

    std::span<i18n::CatalogLocale const> languageChoices()
    {
      static auto const kChoices = []
      {
        auto result = std::vector<i18n::CatalogLocale>{{.tag = "", .selfName = ""}};
        result.append_range(i18n::availableCatalogLocales());
        return result;
      }();
      return kChoices;
    }

    ftxui::Element selectedRow(std::string value, bool const selected)
    {
      auto elementPtr = ftxui::text(std::move(value));
      return selected ? std::move(elementPtr) | style::selected() | ftxui::focus : elementPtr;
    }
  } // namespace

  SettingsEditor::SettingsEditor(i18n::MessageCatalog const& textCatalog,
                                 Preferences const& preferences,
                                 uimodel::KeymapModel const& keymap,
                                 Outputs outputs)
    : _textCatalog{textCatalog}, _preferences{preferences}, _keymap{keymap}, _outputs{std::move(outputs)}
  {
  }

  void SettingsEditor::open()
  {
    retire();
    _active = true;
    _page = SettingsPage::General;
    _row = 0;
    _chord = 0;
    _diagnostic.clear();
  }

  void SettingsEditor::retire()
  {
    _search.clear();
    _active = false;
    _editingChord = false;
    _editingTitle = false;
    _titlePreview.clear();
    _titleError.clear();
    _choosingLanguage = false;
    _confirmClose = false;
    _optPreferenceCandidate.reset();
    _optKeymapCandidate.reset();
    _diagnostic.clear();
  }

  bool SettingsEditor::tryHandleEvent(ftxui::Event const& event)
  {
    if (!_active)
    {
      return false;
    }

    if (event.is_mouse())
    {
      auto mouseEvent = event;
      auto const& mouse = mouseEvent.mouse();

      if (!tryConsumeMouseActivation(mouse, _mouseReady))
      {
        return true;
      }

      if (_page == SettingsPage::Keyboard && !_editingChord && _search.tryHandleEvent(event))
      {
        return true;
      }

      handleMouse(mouse);
      return true;
    }

    _mouseReady = false;

    if (tryHandlePrompt(event))
    {
      return true;
    }

    if (_editingTitle)
    {
      handleTitleEditing(event);
      return true;
    }

    if (_choosingLanguage)
    {
      handleLanguageChoice(event);
      return true;
    }

    if (_editingChord)
    {
      handleKeyboard(event);
      return true;
    }

    if (_page == SettingsPage::Keyboard && _search.tryHandleEvent(event))
    {
      moveRow(0);
      return true;
    }

    if (isTitleRow(_row) && (event == ftxui::Event::ArrowLeft || event == ftxui::Event::ArrowRight ||
                             event == ftxui::Event::Character(" ")))
    {
      return true;
    }

    if (event == ftxui::Event::Escape)
    {
      retire();

      return true;
    }

    if (event == ftxui::Event::Tab || event == ftxui::Event::TabReverse)
    {
      auto const delta = event == ftxui::Event::Tab ? 1 : -1;
      _page = static_cast<SettingsPage>(
        (static_cast<std::int32_t>(_page) + delta + static_cast<std::int32_t>(kPages.size())) %
        static_cast<std::int32_t>(kPages.size()));
      _search.clear();
      _row = 0;
      _chord = 0;
      _diagnostic.clear();
    }
    else if (auto optDelta =
               listNavigationDelta(event,
                                   navigationPageRows(_page == SettingsPage::Keyboard ? _keyboardViewport : _bodyBox),
                                   !_search.isActive());
             optDelta)
    {
      moveRow(*optDelta);
    }
    else if (_page == SettingsPage::Keyboard)
    {
      if (_search.matches(actionLabel(_row) + " " + std::string{actionDescriptors()[_row].actionId}))
      {
        handleKeyboard(event);
      }
    }
    else if (event == ftxui::Event::Return || event == ftxui::Event::ArrowRight ||
             event == ftxui::Event::Character(" "))
    {
      changePreference(1);
    }
    else if (event == ftxui::Event::ArrowLeft)
    {
      changePreference(-1);
    }

    return true;
  }

  ftxui::Element SettingsEditor::renderModal(std::int32_t const columns, std::int32_t const rows) const
  {
    using namespace ftxui;
    auto const width = std::min(std::max(0, columns - 2), std::clamp(columns - 4, 76, 100));
    auto const height = std::clamp(rows - 2, 0, 28);
    _mouseBindings.clear();
    _tabBoxes.assign(kPages.size(), kEmptyMouseBox);
    _rowBoxes.clear();
    _decreaseBoxes.clear();
    _valueBoxes.clear();
    _chordBoxes.clear();
    _renderedPage = _page;
    _renderedLanguage = _choosingLanguage;
    _renderedChord = _editingChord;
    _renderedTitle = _editingTitle;
    auto tabs = Elements{};
    _mouseReady = true;

    for (std::size_t index = 0; index < kPages.size(); ++index)
    {
      auto itemPtr = text(" " + std::string{i18n::requiredText(_textCatalog, kPages[index])} + " ");
      tabs.push_back((index == static_cast<std::size_t>(_page) ? std::move(itemPtr) | style::selected() : itemPtr) |
                     ftxui::reflect(_tabBoxes[index]));
    }

    auto title = std::string{i18n::requiredText(_textCatalog, SharedMessageId::SettingsTitle)};
    auto const context = std::string{i18n::requiredText(_textCatalog, i18n::TuiMessageId::SettingsGlobal)};

    title += " · " + context;
    auto const contentColumns = style::popupPanelBodyColumns(width);
    auto modalPtr = vbox({
                      style::panelBody(hbox({
                        text(ellipsizeToCellWidth(title, contentColumns - kTitleControlColumns)) | bold | flex,
                        _mouseBindings.bind(text(" × "), Event::Escape),
                      })),
                      style::panelBody(hflow(std::move(tabs))),
                      style::panelBody(separator()),
                      renderBody(contentColumns) | ftxui::reflect(_bodyBox),
                      style::panelBody(separator()),
                      style::panelBody(renderFooter(contentColumns)),
                    }) |
                    border | size(WIDTH, EQUAL, width) | size(HEIGHT, EQUAL, height);
    return centerPopover(std::move(modalPtr));
  }

  void SettingsEditor::handleLanguageChoice(ftxui::Event const& event)
  {
    if (event == ftxui::Event::Escape)
    {
      _choosingLanguage = false;
    }
    else if (auto optDelta = listNavigationDelta(event, navigationPageRows(_bodyBox), true); optDelta)
    {
      _language = movedIndex(_language, *optDelta, languageChoices().size());
    }
    else if (event == ftxui::Event::Return)
    {
      auto candidate = _preferences;
      candidate.language = languageChoices()[_language].tag;
      _choosingLanguage = false;
      applyPreferences(std::move(candidate));
    }
  }

  void SettingsEditor::handleMouse(ftxui::Mouse const& mouse)
  {
    if (_renderedPage != _page || _renderedLanguage != _choosingLanguage || _renderedChord != _editingChord ||
        _renderedTitle != _editingTitle)
    {
      return;
    }

    if (auto const optEvent = _mouseBindings.eventAt(mouse); optEvent)
    {
      _mouseBindings.clear();
      tryHandleEvent(*optEvent);
      return;
    }

    if (_editingTitle)
    {
      if (isLeftPress(mouse) && containsMouse(_titleInputBox, mouse))
      {
        _titleInput.tryMoveToCell(mouse.x - _titleTextBox.x_min);
      }

      return;
    }

    if (_editingChord && isLeftPress(mouse) && containsMouse(_chordInputBox, mouse))
    {
      _chordInput.tryMoveToCell(mouse.x - _chordTextBox.x_min);
      return;
    }

    if (_confirmClose || _optPreferenceCandidate || _optKeymapCandidate || _editingChord)
    {
      return;
    }

    if (auto const wheel = mouseWheelDirection(mouse); wheel != 0 && containsMouse(_bodyBox, mouse))
    {
      if (_choosingLanguage)
      {
        _language = movedIndex(_language, wheel, languageChoices().size());
      }
      else
      {
        moveRow(wheel);
      }

      return;
    }

    if (!isLeftPress(mouse))
    {
      return;
    }

    if (!_choosingLanguage)
    {
      if (auto const optTab = mouseRowAt(_tabBoxes, mouse); optTab)
      {
        _page = static_cast<SettingsPage>(*optTab);
        _search.clear();
        _row = 0;
        _chord = 0;
        _diagnostic.clear();
        _mouseBindings.clear();
        return;
      }
    }

    auto const optRow = mouseRowAt(_rowBoxes, mouse);

    if (!optRow)
    {
      return;
    }

    if (_choosingLanguage)
    {
      _language = *optRow;
      tryHandleEvent(ftxui::Event::Return);
      return;
    }

    if (*optRow >= rowCount())
    {
      return;
    }

    _row = *optRow;
    _chord = 0;
    _diagnostic.clear();

    if (_page == SettingsPage::Keyboard)
    {
      auto const hit = std::ranges::find_if(
        _chordBoxes, [&](ChordHit const& chord) { return chord.row == _row && containsMouse(chord.box, mouse); });

      if (hit != _chordBoxes.end())
      {
        _chord = hit->chord;
        handleKeyboard(ftxui::Event::Return);
      }
    }
    else if (mouseRowAt(_decreaseBoxes, mouse))
    {
      changePreference(-1);
    }
    else if (mouseRowAt(_valueBoxes, mouse) || _page == SettingsPage::General)
    {
      changePreference(1);
    }
  }

  std::size_t SettingsEditor::rowCount() const
  {
    switch (_page)
    {
      case SettingsPage::General: return 1;
      case SettingsPage::Appearance: return kAppearanceRows.size();
      case SettingsPage::Interaction: return kInteractionLabels.size();
      case SettingsPage::Keyboard: return actionDescriptors().size();
    }

    return 0;
  }

  bool SettingsEditor::isTitleRow(std::size_t const index) const noexcept
  {
    return _page == SettingsPage::Appearance &&
           kAppearanceRows[index].preference == AppearancePreference::TerminalTitle;
  }

  std::size_t SettingsEditor::movedIndex(std::size_t const index, std::int32_t const delta, std::size_t const count)
  {
    if (count == 0)
    {
      return 0;
    }

    return static_cast<std::size_t>(
      std::clamp(static_cast<std::int64_t>(index) + delta, std::int64_t{0}, static_cast<std::int64_t>(count - 1)));
  }

  void SettingsEditor::moveRow(std::int32_t const delta)
  {
    if (_page == SettingsPage::Keyboard)
    {
      if (auto optTarget = _search.selection(keyboardLabels(), static_cast<std::int32_t>(_row), delta); optTarget)
      {
        _row = static_cast<std::size_t>(*optTarget);
      }
    }
    else
    {
      _row = movedIndex(_row, delta, rowCount());
    }

    _chord = 0;
    _diagnostic.clear();
  }

  void SettingsEditor::changePreference(std::int32_t const delta)
  {
    auto candidate = _preferences;

    if (_page == SettingsPage::General)
    {
      _choosingLanguage = true;
      auto const choices = languageChoices();
      auto const it = std::ranges::find(choices, candidate.language, &i18n::CatalogLocale::tag);
      _language = it == choices.end() ? 0 : static_cast<std::size_t>(it - choices.begin());
      return;
    }

    if (_page == SettingsPage::Appearance)
    {
      switch (kAppearanceRows[_row].preference)
      {
        case AppearancePreference::DimBackdrop: candidate.dimBackdrop = !candidate.dimBackdrop; break;
        case AppearancePreference::ReducedMotion: candidate.reducedMotion = !candidate.reducedMotion; break;
        case AppearancePreference::CoverArt:
        {
          auto const index = static_cast<std::int32_t>(std::ranges::distance(
            kCoverArtModes.begin(),
            std::ranges::find(kCoverArtModes, candidate.coverArtMode, &CoverArtModeDescriptor::name)));
          auto const count = static_cast<std::int32_t>(kCoverArtModes.size());
          candidate.coverArtMode = kCoverArtModes[static_cast<std::size_t>((index + delta + count) % count)].name;
          break;
        }
        case AppearancePreference::PanelSeparator:
          candidate.panelSeparator = candidate.panelSeparator == "single" ? "double" : "single";
          break;
        case AppearancePreference::RevealIndicators:
          candidate.revealIndicatorsOnHover = !candidate.revealIndicatorsOnHover;
          break;
        case AppearancePreference::TerminalTitle: beginTitleEditing(); return;
        case AppearancePreference::TerminalSoul: candidate.terminalTitleSoul = !candidate.terminalTitleSoul; break;
      }
    }
    else if (_page == SettingsPage::Interaction)
    {
      switch (_row)
      {
        case 0: candidate.mouseEnabled = !candidate.mouseEnabled; break;
        case 1: candidate.wheelStep = std::clamp(candidate.wheelStep + delta, 1, kMaximumWheelStep); break;
        case 2: candidate.seekSeconds = std::clamp(candidate.seekSeconds + delta, 1, kMaximumSeekSeconds); break;
        case 3: candidate.volumePercent = std::clamp(candidate.volumePercent + delta, 1, kMaximumVolumePercent); break;
        case 4: candidate.qualityHover = !candidate.qualityHover; break;
        default: return;
      }
    }

    if (candidate != _preferences)
    {
      applyPreferences(std::move(candidate));
    }
  }

  void SettingsEditor::applyPreferences(Preferences candidate)
  {
    if (auto const res = _outputs.applyPreferences(candidate); !res)
    {
      _diagnostic =
        i18n::requiredFormat(_textCatalog, SharedMessageId::SettingsSaveFailed, {{"detail", res.error().message}});
      _optPreferenceCandidate = std::move(candidate);
      return;
    }

    _optPreferenceCandidate.reset();
    _confirmClose = false;
    _diagnostic.clear();
  }

  void SettingsEditor::retry()
  {
    if (_optPreferenceCandidate)
    {
      applyPreferences(*_optPreferenceCandidate);
    }
    else if (_optKeymapCandidate)
    {
      applyKeymap(*_optKeymapCandidate);
    }
  }

  bool SettingsEditor::tryHandlePrompt(ftxui::Event const& event)
  {
    if (_confirmClose)
    {
      if (event == ftxui::Event::Escape)
      {
        _confirmClose = false;
      }
      else if (event == ftxui::Event::CtrlR)
      {
        retry();
      }
      else if (event == ftxui::Event::Return)
      {
        retire();
      }

      return true;
    }

    if (_optPreferenceCandidate || _optKeymapCandidate)
    {
      if (event == ftxui::Event::CtrlR)
      {
        retry();
      }
      else if (event == ftxui::Event::CtrlG)
      {
        _optPreferenceCandidate.reset();
        _optKeymapCandidate.reset();
        _diagnostic.clear();
      }
      else if (event == ftxui::Event::Escape)
      {
        _confirmClose = true;
      }

      return true;
    }

    return false;
  }

  std::string SettingsEditor::preferenceLabel(std::size_t const index) const
  {
    auto id = i18n::MessageRef{SharedMessageId::SettingsLanguage};

    if (_page == SettingsPage::Appearance)
    {
      id = kAppearanceRows[index].label;
    }
    else if (_page == SettingsPage::Interaction)
    {
      id = kInteractionLabels[index];
    }

    return std::string{i18n::requiredText(_textCatalog, id)};
  }

  std::string SettingsEditor::preferenceValue(std::size_t const index) const
  {
    auto const& preferences = _optPreferenceCandidate ? *_optPreferenceCandidate : _preferences;
    auto const boolean = [&](bool value)
    {
      return std::string{
        i18n::requiredText(_textCatalog, value ? SharedMessageId::SettingsOn : SharedMessageId::SettingsOff)};
    };

    if (_page == SettingsPage::General)
    {
      auto const choices = languageChoices();
      auto const it = std::ranges::find(choices, preferences.language, &i18n::CatalogLocale::tag);
      return it == choices.end() || it->tag.empty()
               ? std::string{i18n::requiredText(_textCatalog, SharedMessageId::SettingsSystem)}
               : std::string{it->selfName};
    }

    if (_page == SettingsPage::Appearance)
    {
      switch (kAppearanceRows[index].preference)
      {
        case AppearancePreference::DimBackdrop: return boolean(preferences.dimBackdrop);
        case AppearancePreference::ReducedMotion: return boolean(preferences.reducedMotion);
        case AppearancePreference::CoverArt: return preferences.coverArtMode;
        case AppearancePreference::PanelSeparator:
          return std::string{i18n::requiredText(_textCatalog,
                                                preferences.panelSeparator == "double"
                                                  ? i18n::TuiMessageId::SettingsSeparatorDouble
                                                  : i18n::TuiMessageId::SettingsSeparatorSingle)};
        case AppearancePreference::RevealIndicators: return boolean(preferences.revealIndicatorsOnHover);
        case AppearancePreference::TerminalSoul: return boolean(preferences.terminalTitleSoul);
        case AppearancePreference::TerminalTitle:
          return preferences.terminalTitleFormat.empty()
                   ? std::string{i18n::requiredText(_textCatalog, SharedMessageId::SettingsOff)}
                   : preferences.terminalTitleFormat;
      }

      return {};
    }

    switch (index)
    {
      case 0: return boolean(preferences.mouseEnabled);
      case 1:
        return i18n::requiredFormat(_textCatalog, SharedMessageId::SettingsTracks, {{"count", preferences.wheelStep}});
      case 2:
        return i18n::requiredFormat(
          _textCatalog, SharedMessageId::SettingsSeconds, {{"count", preferences.seekSeconds}});
      case 3: return std::format("{}%", preferences.volumePercent);
      default: return boolean(preferences.qualityHover);
    }
  }

  ftxui::Element SettingsEditor::renderBody(std::int32_t const columns) const
  {
    using namespace ftxui;
    auto rows = Elements{};

    if (_editingTitle)
    {
      return renderTitleEditing(columns);
    }

    if (_choosingLanguage)
    {
      _rowBoxes.assign(languageChoices().size(), kEmptyMouseBox);

      for (auto const& [index, choice] : std::views::enumerate(languageChoices()))
      {
        rows.push_back(
          selectedRow(std::string{choice.tag.empty() ? i18n::requiredText(_textCatalog, SharedMessageId::SettingsSystem)
                                                     : choice.selfName},
                      std::cmp_equal(index, _language)) |
          ftxui::reflect(_rowBoxes[static_cast<std::size_t>(index)]));
      }
    }
    else if (_page == SettingsPage::Keyboard)
    {
      return renderKeyboard(columns);
    }
    else
    {
      _rowBoxes.assign(rowCount(), kEmptyMouseBox);
      _decreaseBoxes.assign(rowCount(), kEmptyMouseBox);
      _valueBoxes.assign(rowCount(), kEmptyMouseBox);

      for (std::size_t index = 0; index < rowCount(); ++index)
      {
        auto const titleFormat = isTitleRow(index);
        auto rowPtr = hbox({
          text(ellipsizeToCellWidth(preferenceLabel(index), columns / 2)) | flex,
          titleFormat ? emptyElement() : text(" < ") | ftxui::reflect(_decreaseBoxes[index]),
          text(ellipsizeToCellWidth(preferenceValue(index), (columns / 2) - kPreferenceControlColumns) +
               (titleFormat ? " … " : " > ")) |
            ftxui::reflect(_valueBoxes[index]),
        });
        rows.push_back((index == _row ? std::move(rowPtr) | style::selected() | focus : rowPtr) |
                       ftxui::reflect(_rowBoxes[index]));

        if (_page == SettingsPage::General)
        {
          rows.push_back(paragraph(i18n::requiredText(_textCatalog, i18n::TuiMessageId::SettingsLanguageHint)));
        }
        else if (_page == SettingsPage::Appearance &&
                 kAppearanceRows[index].preference == AppearancePreference::CoverArt)
        {
          rows.push_back(paragraph(i18n::requiredFormat(
            _textCatalog, i18n::TuiMessageId::SettingsEffectiveCover, {{"mode", _outputs.coverMode()}})));
        }
      }
    }

    return style::scrollablePanelBody(vbox(std::move(rows)) | vscroll_indicator | yframe | flex);
  }
} // namespace ao::tui
