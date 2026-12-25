// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/track/edit/TrackPropertiesEditor.h"

#include "tui/common/MouseBindings.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/track/TrackSelection.h"
#include "tui/track/edit/TrackCreditsEditor.h"
#include <ao/Contract.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/TrackMutation.h>
#include <ao/utility/String.h>
#include <ao/utility/UnicodeText.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui
{
  TrackPropertiesEditor::TrackPropertiesEditor(i18n::MessageCatalog textCatalog,
                                               TrackEditorPreparation preparation,
                                               CompletionProvider completionProvider,
                                               TrackEditorMode const mode,
                                               TrackCreditsEditor::CompletionProvider creditCompletionProvider)
    : _textCatalog{std::move(textCatalog)}
    , _targets{std::move(preparation.targets)}
    , _scope{preparation.scope}
    , _metadataEditor{_textCatalog,
                      std::move(preparation.baseline),
                      std::move(completionProvider),
                      std::move(creditCompletionProvider)}
    , _tagEditor{_textCatalog, targetCount(), std::move(preparation.tagCounts), std::move(preparation.tagSuggestions)}
    , _mode{mode}
    , _tab{mode == TrackEditorMode::Tags ? TrackEditorTab::Tags : TrackEditorTab::Metadata}
  {
    AO_EXPECTS(targetCount() == _targets.size(),
               "Track editor baseline and prepared identities must have the same target count");
    AO_EXPECTS(_scope != TrackSelectionScope::Focused || targetCount() == 1,
               "A focused selection must identify exactly one track");

    for (auto& target : _targets)
    {
      if (utility::trim(target.title).empty() || !utility::validateUtf8(target.title))
      {
        target.title =
          i18n::requiredFormat(_textCatalog, i18n::SharedMessageId::TrackFallback, {{"id", target.id.raw()}});
      }
    }
  }

  TrackSelection TrackPropertiesEditor::selection() const
  {
    return {
      .ids = _targets | std::views::transform(&TrackEditorTarget::id) | std::ranges::to<std::vector>(),
      .scope = _scope,
    };
  }

  bool TrackPropertiesEditor::isDirty() const noexcept
  {
    return (_mode == TrackEditorMode::Properties && _metadataEditor.isDirty()) || _tagEditor.isDirty();
  }

  void TrackPropertiesEditor::setStatus(TrackEditorStatus const status, std::string diagnostic)
  {
    _status = status;
    _diagnostic = std::move(diagnostic);

    // A question about a draft is meaningless once the write it guarded is
    // already running or already refused.
    if (_status != TrackEditorStatus::Ready)
    {
      _metadataEditor.closeCompletion();
      _confirmingDiscard = false;
      _confirmingReload = false;
    }
  }

  TrackEditorRequest TrackPropertiesEditor::takeRequest() noexcept
  {
    return std::exchange(_request, TrackEditorRequest::None);
  }

  bool TrackPropertiesEditor::canApply() const noexcept
  {
    return _status == TrackEditorStatus::Ready && !isEditingCredits() && isDirty() &&
           (_mode == TrackEditorMode::Tags || !_metadataEditor.hasInvalidFields());
  }

  TrackEditorPatchSummary TrackPropertiesEditor::patchSummary() const noexcept
  {
    return TrackEditorPatchSummary{
      .fieldCount = _mode == TrackEditorMode::Properties ? _metadataEditor.editedFieldCount() : 0,
      .clearCount = _mode == TrackEditorMode::Properties ? _metadataEditor.clearedFieldCount() : 0,
      .tagAddCount = _tagEditor.additionCount(),
      .tagRemoveCount = _tagEditor.removalCount(),
    };
  }

  rt::TrackPropertiesPatch TrackPropertiesEditor::buildPatch() const
  {
    auto patch = rt::TrackPropertiesPatch{};

    if (isEditingCredits())
    {
      return patch;
    }

    if (_mode == TrackEditorMode::Properties)
    {
      patch.metadata = _metadataEditor.buildPatch();
    }

    _tagEditor.appendChanges(patch.tagsToAdd, patch.tagsToRemove);
    return patch;
  }

  bool TrackPropertiesEditor::tryHandleEvent(ftxui::Event const& event)
  {
    // A write in flight cannot be steered, cancelled, or escaped from, so the
    // surface stays visible and inert until its terminal result arrives.
    if (_status == TrackEditorStatus::Submitting)
    {
      return true;
    }

    if (_mode == TrackEditorMode::Tags)
    {
      return tryHandleTagPopoverEvent(event);
    }

    if (event.is_mouse())
    {
      auto mouseEvent = event;
      auto const& mouse = mouseEvent.mouse();

      if (!tryConsumeMouseActivation(mouse, _mouseReady))
      {
        return true;
      }

      handleMouse(mouse);
      return true;
    }

    _mouseReady = false;

    if (tryHandleConfirmationEvent(event) || tryHandleHiddenBatchClear(event))
    {
      return true;
    }

    if (_status == TrackEditorStatus::Ready)
    {
      _diagnostic.clear();
    }

    if (_tab == TrackEditorTab::Metadata && _metadataEditor.tryHandleCompletionEvent(event))
    {
      return true;
    }

    if (isEditingCredits() && event != ftxui::Event::CtrlR)
    {
      _metadataEditor.handleCreditsEvent(event);
      return true;
    }

    // A query filters the tag list and is never part of the draft, so Escape
    // drops it before it says anything about the editor itself.
    if (_tab == TrackEditorTab::Tags && _tagEditor.tryDismissQuery(event))
    {
      return true;
    }

    if (event == ftxui::Event::Escape)
    {
      // A draft nobody confirmed losing is worth one question; a clean editor
      // closes at once because there is nothing to lose.
      if (isDirty())
      {
        _confirmingDiscard = true;
      }
      else
      {
        _request = TrackEditorRequest::Close;
      }

      return true;
    }

    if (event == ftxui::Event::CtrlS)
    {
      if (canApply())
      {
        _request = TrackEditorRequest::Apply;
      }

      return true;
    }

    if (event == ftxui::Event::CtrlR)
    {
      // Reload re-reads every captured target, so a draft is genuinely lost.
      if (isDirty())
      {
        _confirmingReload = true;
      }
      else
      {
        _request = TrackEditorRequest::Reload;
      }

      return true;
    }

    if (event == ftxui::Event::Tab)
    {
      cycleTab(1);
      return true;
    }

    if (event == ftxui::Event::TabReverse)
    {
      cycleTab(-1);
      return true;
    }

    switch (_tab)
    {
      case TrackEditorTab::Metadata: _metadataEditor.handleEvent(event); break;
      case TrackEditorTab::Tags: _tagEditor.handleEvent(event); break;
      case TrackEditorTab::Properties: _metadataEditor.handlePropertiesEvent(event); break;
      case TrackEditorTab::Tracks: handleTargetEvent(event); break;
    }

    return true;
  }

  void TrackPropertiesEditor::handleMouse(ftxui::Mouse const& mouse)
  {
    if (_renderedTab != _tab)
    {
      return;
    }

    if (auto const optEvent = _mouseBindings.eventAt(mouse); optEvent)
    {
      _mouseBindings.clear();
      tryHandleEvent(*optEvent);
      return;
    }

    if (_confirmingDiscard || _confirmingReload)
    {
      return;
    }

    if (isLeftPress(mouse) && !isEditingCredits())
    {
      if (auto const optTab = mouseRowAt(_tabBoxes, mouse); optTab)
      {
        selectTab(availableTabs()[*optTab]);
        _mouseBindings.clear();
        return;
      }
    }

    if (!containsMouse(_bodyBox, mouse))
    {
      return;
    }

    if (auto const wheel = mouseWheelDirection(mouse); wheel != 0)
    {
      tryHandleEvent(wheel < 0 ? ftxui::Event::ArrowUp : ftxui::Event::ArrowDown);
      return;
    }

    if (auto const event = ftxui::Event::Mouse("", mouse); isEditingCredits())
    {
      _metadataEditor.handleCreditsEvent(event);
    }
    else if (_tab == TrackEditorTab::Metadata)
    {
      if (!_metadataEditor.tryHandleCompletionEvent(event))
      {
        _metadataEditor.handleEvent(event);
      }
    }
    else if (_tab == TrackEditorTab::Tags)
    {
      _tagEditor.handleEvent(event);
    }
  }

  void TrackPropertiesEditor::handleTargetEvent(ftxui::Event const& event)
  {
    if (auto optDelta =
          listNavigationDelta(event, std::max(1, navigationPageRows(_targetViewport) / kTargetRowLines), true);
        optDelta)
    {
      scrollTargets(*optDelta);
    }
  }

  void TrackPropertiesEditor::scrollTargets(std::int32_t const delta)
  {
    auto const count = static_cast<std::int32_t>(_targets.size());

    if (count == 0)
    {
      return;
    }

    auto const target = moveSelection(static_cast<std::int32_t>(_tracksRow), delta, static_cast<std::size_t>(count));
    _tracksRow = static_cast<std::size_t>(target);
  }

  void TrackPropertiesEditor::selectTab(TrackEditorTab const tab)
  {
    if (tab == _tab)
    {
      return;
    }

    _metadataEditor.closeCompletion();
    _tagEditor.clearQuery();
    _tab = tab;
  }

  void TrackPropertiesEditor::cycleTab(std::int32_t const delta)
  {
    auto const tabs = availableTabs();
    auto const it = std::ranges::find(tabs, _tab);
    auto const current = static_cast<std::int32_t>(it != tabs.end() ? it - tabs.begin() : 0);
    auto const count = static_cast<std::int32_t>(tabs.size());
    auto const next = (((current + delta) % count) + count) % count;
    selectTab(tabs[static_cast<std::size_t>(next)]);
  }

  std::vector<TrackEditorTab> TrackPropertiesEditor::availableTabs() const
  {
    auto tabs = std::vector{TrackEditorTab::Metadata, TrackEditorTab::Tags, TrackEditorTab::Properties};

    if (hasTracksTab())
    {
      tabs.push_back(TrackEditorTab::Tracks);
    }

    return tabs;
  }

  bool TrackPropertiesEditor::tryHandleConfirmationEvent(ftxui::Event const& event)
  {
    // A confirmation owns the keyboard until it is answered, so a stray key
    // cannot both dismiss the question and act on the form behind it.
    if (!_confirmingDiscard && !_confirmingReload)
    {
      return false;
    }

    if (event == ftxui::Event::Return)
    {
      _request = _confirmingReload ? TrackEditorRequest::Reload : TrackEditorRequest::Close;
    }
    else if (event != ftxui::Event::Escape)
    {
      return true;
    }

    _confirmingDiscard = false;
    _confirmingReload = false;
    return true;
  }

  bool TrackPropertiesEditor::tryHandleHiddenBatchClear(ftxui::Event const& event)
  {
    if (event != ftxui::Event::CtrlD || !hasTracksTab() || _tab != TrackEditorTab::Metadata || isEditingCredits())
    {
      return false;
    }

    if (_status == TrackEditorStatus::Ready && _diagnostic.empty() && !_metadataEditor.hasCompletion())
    {
      return false;
    }

    // A warning or completion popup can hide the scoped action. Dismiss that
    // obstruction first; do not stage a clear while its scope is hidden.
    if (_status == TrackEditorStatus::Ready)
    {
      _diagnostic.clear();
    }

    _metadataEditor.closeCompletion();
    return true;
  }
} // namespace ao::tui
