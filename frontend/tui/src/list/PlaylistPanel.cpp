// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/list/PlaylistPanel.h"

#include "tui/common/MouseBindings.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/shell/Render.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/WritableTagList.h>
#include <ao/uimodel/library/track/ListMembershipChoices.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>
#include <ao/utility/UnicodeText.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui
{
  namespace
  {
    using i18n::requiredText;
    using i18n::SharedMessageId;
    using i18n::TuiMessageId;
    using uimodel::ListMembershipScope;

    std::string targetName(i18n::MessageCatalog const& catalog, uimodel::WritableTagListTarget const& target)
    {
      auto const name = target.name.empty() ? requiredText(catalog, SharedMessageId::LibraryUnnamedList)
                                            : std::string_view{target.name};
      return target.listId == kInvalidListId ? flattenCellText(name)
                                             : std::format("#{} {}", target.listId.raw(), flattenCellText(name));
    }

    TuiMessageId membershipStatus(std::size_t const members, std::size_t const tracks) noexcept
    {
      if (members == 0)
      {
        return TuiMessageId::PlaylistNone;
      }

      return members == tracks ? TuiMessageId::PlaylistAll : TuiMessageId::PlaylistPartial;
    }

    struct ChoiceLabel final
    {
      std::string text;
      bool hasTagPreview = true;
    };

    std::optional<ChoiceLabel> choiceLabel(i18n::MessageCatalog const& catalog,
                                           uimodel::ListMembershipChoice const& choice,
                                           std::size_t const trackCount,
                                           std::int32_t const columns)
    {
      auto const prefix =
        choice.scope == ListMembershipScope::Unavailable
          ? "[?] "
          : std::format("[{}] ", requiredText(catalog, membershipStatus(choice.memberCount, trackCount)));
      auto const available = columns - cellWidth(prefix) - cellWidth(" · ");
      auto const minimumName = cellWidth(std::format("#{} …", choice.target.listId.raw()));
      auto const tag = flattenCellText(rt::serializeTagExpression(choice.target.tag));
      auto const tagColumns = cellWidth(tag);
      constexpr std::int32_t kTagPreviewColumns = 5;
      auto const minimumTag = std::min(tagColumns, kTagPreviewColumns);

      if (available < minimumName + minimumTag)
      {
        return std::nullopt;
      }

      auto const nameColumns =
        std::clamp(available / 2, std::max(minimumName, available - tagColumns), available - minimumTag);
      auto const name = ellipsizeToCellWidth(targetName(catalog, choice.target), nameColumns);
      auto const budget = available - cellWidth(name);
      auto const preview = ellipsizeToCellWidth(tag, budget);
      auto label = ChoiceLabel{.text = std::format("{}{} · {}", prefix, name, preview)};

      if (tagColumns > budget)
      {
        auto const visible = std::string_view{preview}.substr(0, preview.size() - kCellEllipsis.size());
        std::size_t const syntaxBytes = tag.starts_with("#\"") ? 2 : 1;
        auto const body = visible.substr(std::min(syntaxBytes, visible.size()));
        auto const slash = body.find('\\');
        label.hasTagPreview = utility::hasNonIgnorableUtf8Graphic(body.substr(0, slash));

        // The serializer emits only two-byte escapes and \xHH. The first complete one is already identifiable.
        if (!label.hasTagPreview && slash != std::string_view::npos)
        {
          auto const escaped = body.substr(slash);
          label.hasTagPreview = escaped.size() >= (escaped.starts_with("\\x") ? 4U : 2U);
        }
      }

      return label;
    }

    void appendChoices(ftxui::Elements& rows,
                       PlaylistPanel const& panel,
                       i18n::MessageCatalog const& catalog,
                       std::int32_t const columns,
                       std::int32_t const bodyRows)
    {
      using namespace ftxui;
      auto const count = panel.choices.size();
      auto const selected = std::min(panel.selected, count);
      auto const remaining = bodyRows - static_cast<std::int32_t>(rows.size()) - 1;
      auto warning = Elements{};

      if (selected < count && panel.choices[selected].scope != ListMembershipScope::Eligible && remaining > 1)
      {
        auto const notice = panel.choices[selected].scope == ListMembershipScope::Unavailable
                              ? requiredText(catalog, SharedMessageId::SmartListInvalidFilter)
                              : requiredText(catalog, SharedMessageId::PlaylistOutsideParent);
        auto const maxLines = static_cast<std::size_t>(remaining - 1);

        for (auto const& line : wrapCellText(notice, columns, {.maxLines = maxLines}))
        {
          warning.push_back(text(line) | style::warning());
        }
      }

      auto const capacity = std::max(0, remaining - static_cast<std::int32_t>(warning.size()));
      auto const visible = std::min(count, static_cast<std::size_t>(capacity));
      panel.firstVisible = std::min(selected - std::min(selected, visible / 2), count - visible);
      panel.choiceRows.assign(visible, kEmptyMouseBox);
      panel.listsWithoutTagPreview.clear();
      auto choices = Elements{};

      for (auto index = panel.firstVisible; index < panel.firstVisible + visible; ++index)
      {
        auto const& choice = panel.choices[index];
        auto const optLabel = choiceLabel(catalog, choice, panel.trackCount, columns);

        if (optLabel && !optLabel->hasTagPreview)
        {
          panel.listsWithoutTagPreview.push_back(choice.target.listId);
        }

        auto rowPtr = optLabel ? text(optLabel->text) | reflect(panel.choiceRows[index - panel.firstVisible])
                               : text(ellipsizeToCellWidth(targetName(catalog, choice.target), columns)) | dim;
        choices.push_back(index == selected ? std::move(rowPtr) | style::selected() : std::move(rowPtr));
      }

      if (!choices.empty())
      {
        rows.push_back(vbox(std::move(choices)) | reflect(panel.choiceBox));
      }

      auto createPtr = style::shortcutChip(
        "N", ellipsizeToCellWidth(requiredText(catalog, SharedMessageId::PlaylistCreateAndAdd), columns - 2));

      if (selected == count)
      {
        createPtr = std::move(createPtr) | style::selected();
      }

      rows.push_back(panel.bindings.bind(std::move(createPtr), Event::Character("N")));
      rows.append_range(std::move(warning));
    }

    std::string_view submitLabel(PlaylistPanel const& panel, i18n::MessageCatalog const& catalog)
    {
      if (panel.page == PlaylistPage::Choose)
      {
        return requiredText(catalog, TuiMessageId::EditorHintSelect);
      }

      if (panel.page == PlaylistPage::Retry)
      {
        return requiredText(catalog, SharedMessageId::PlaylistRetry);
      }

      if (panel.target.listId == kInvalidListId)
      {
        return requiredText(catalog, SharedMessageId::PlaylistCreateAndAdd);
      }

      return requiredText(catalog, panel.removing ? SharedMessageId::CommonRemove : SharedMessageId::CommonAdd);
    }

    ftxui::Elements footer(PlaylistPanel const& panel, i18n::MessageCatalog const& catalog, std::int32_t const columns)
    {
      using namespace ftxui;
      auto& bindings = panel.bindings;

      if (panel.page == PlaylistPage::Saving)
      {
        return {text(requiredText(catalog, SharedMessageId::CommonSaving)) | bold};
      }

      if (panel.page == PlaylistPage::Failed)
      {
        return {
          bindings.bind(style::shortcutChip("Esc", requiredText(catalog, SharedMessageId::CommonClose)), Event::Escape),
        };
      }

      auto const added = panel.page == PlaylistPage::Added;

      if (added && !panel.canOpen)
      {
        return {
          bindings.bind(style::shortcutChip("Enter/Esc", requiredText(catalog, SharedMessageId::PlaylistKeepBrowsing)),
                        Event::Escape),
        };
      }

      auto const actionKey = std::string_view{added ? "o" : "Enter"};
      auto const cancelKey = std::string_view{added ? "Enter/Esc" : "Esc"};
      auto const action = added ? requiredText(catalog, SharedMessageId::PlaylistOpen) : submitLabel(panel, catalog);
      auto const cancel = added ? requiredText(catalog, SharedMessageId::PlaylistKeepBrowsing)
                                : requiredText(catalog, SharedMessageId::CommonCancel);
      auto const arrows = panel.page == PlaylistPage::Choose && columns >= 20;
      auto const actionPrefix = cellWidth(actionKey) + 1 + (arrows ? cellWidth("↑ ↓ · ") : 0);
      auto const cancelPrefix = cellWidth(cancelKey) + 1;
      auto hints = Elements{};

      if (arrows)
      {
        hints.push_back(bindings.bind(text("↑ ") | bold, Event::ArrowUp));
        hints.push_back(bindings.bind(text("↓") | bold, Event::ArrowDown));
        hints.push_back(style::mutedSeparator());
      }

      hints.push_back(
        bindings.bind(style::shortcutChip(actionKey, ellipsizeToCellWidth(action, columns - actionPrefix)),
                      added ? Event::Character("o") : Event::Return));
      auto cancelPtr = bindings.bind(
        style::shortcutChip(cancelKey, ellipsizeToCellWidth(cancel, columns - cancelPrefix)), Event::Escape);

      if (actionPrefix + cellWidth(action) + 3 + cancelPrefix + cellWidth(cancel) > columns)
      {
        return {hbox(std::move(hints)), hbox({std::move(cancelPtr)})};
      }

      hints.push_back(style::mutedSeparator());
      hints.push_back(std::move(cancelPtr));
      return {hbox(std::move(hints))};
    }

    void appendNotice(ftxui::Elements& rows,
                      std::string_view const value,
                      std::int32_t const columns,
                      std::size_t const maxLines = 0)
    {
      for (auto const& line :
           wrapCellText(value, columns, {.lineBreaks = CellLineBreaks::Flatten, .maxLines = maxLines}))
      {
        rows.push_back(ftxui::text(line) | style::warning());
      }
    }

    void appendTag(ftxui::Elements& rows,
                   PlaylistPanel const& panel,
                   std::int32_t const columns,
                   std::int32_t const bodyRows)
    {
      using namespace ftxui;
      auto& pages = panel.tagPages;

      if (pages.lines.empty())
      {
        pages.lines = wrapLiteralCellText(rt::serializeTagExpression(panel.target.tag), columns);

        for (auto const& line : pages.lines)
        {
          pages.widest = std::max(pages.widest, cellWidth(line));
        }
      }

      panel.requiredColumns = std::max(panel.requiredColumns, pages.widest);
      auto const available = bodyRows - static_cast<std::int32_t>(rows.size());
      auto const paged = std::cmp_greater(pages.lines.size(), available);
      auto const capacity = static_cast<std::size_t>(std::max(1, available - (paged ? 1 : 0)));
      pages.count = 1 + ((pages.lines.size() - 1) / capacity);
      pages.index = std::min(pages.index, pages.count - 1);
      auto const first = pages.index * capacity;
      auto const end = std::min(first + capacity, pages.lines.size());

      for (auto index = first; index < end; ++index)
      {
        rows.push_back(text(pages.lines[index]));
      }

      if (pages.count > 1)
      {
        auto const position = std::format(" {}/{} ", pages.index + 1, pages.count);
        auto const compact = cellWidth(position) + 8 > columns;
        rows.push_back(hbox({
          panel.bindings.bind(text(compact ? "‹" : "PgUp") | bold, Event::PageUp),
          text(position),
          panel.bindings.bind(text(compact ? "›" : "PgDn") | bold, Event::PageDown),
        }));
      }
    }

    PlaylistRequest handleDecision(PlaylistPanel& panel, ftxui::Event const& event)
    {
      using ftxui::Event;
      auto& pages = panel.tagPages;
      auto const previous = pages.index;

      if (event == Event::Return && pages.index + 1 == pages.count)
      {
        return PlaylistRequest::Submit;
      }

      if (event == Event::Home)
      {
        pages.index = 0;
      }
      else if (event == Event::End)
      {
        pages.index = pages.count - 1;
      }
      else if (event == Event::PageUp && pages.index > 0)
      {
        --pages.index;
      }
      else if (event == Event::PageDown && pages.index + 1 < pages.count)
      {
        ++pages.index;
      }

      if (pages.index != previous)
      {
        panel.bodyBox = kEmptyMouseBox;
      }

      return PlaylistRequest::None;
    }

    PlaylistRequest handleMouse(PlaylistPanel& panel, ftxui::Mouse const& mouse)
    {
      if (!tryConsumeMouseActivation(mouse, panel.mouseReady))
      {
        return PlaylistRequest::None;
      }

      if (auto const optKey = panel.bindings.eventAt(mouse); optKey)
      {
        return panel.handle(*optKey);
      }

      if (panel.tagPages.count > 1 && !isLeftPress(mouse) && containsMouse(panel.bodyBox, mouse))
      {
        return panel.handle(mouseWheelDirection(mouse) < 0 ? ftxui::Event::PageUp : ftxui::Event::PageDown);
      }

      if (panel.page != PlaylistPage::Choose || !containsMouse(panel.choiceBox, mouse))
      {
        return PlaylistRequest::None;
      }

      if (!isLeftPress(mouse))
      {
        return panel.handle(mouseWheelDirection(mouse) < 0 ? ftxui::Event::ArrowUp : ftxui::Event::ArrowDown);
      }

      auto const optRow = mouseRowAt(panel.choiceRows, mouse);

      if (!optRow || panel.firstVisible >= panel.choices.size() || *optRow >= panel.choices.size() - panel.firstVisible)
      {
        return PlaylistRequest::None;
      }

      panel.selected = panel.firstVisible + *optRow;
      return panel.handle(ftxui::Event::Return);
    }
  } // namespace

  void PlaylistPanel::show(PlaylistPage const pageIn)
  {
    page = pageIn;
    tagPages = {};
    bodyBox = kEmptyMouseBox;
    mouseReady = false;
  }

  PlaylistRequest PlaylistPanel::handle(ftxui::Event const& event)
  {
    using ftxui::Event;

    if (page == PlaylistPage::Saving)
    {
      return PlaylistRequest::None;
    }

    if (event.is_mouse())
    {
      auto mouseEvent = event;
      return handleMouse(*this, mouseEvent.mouse());
    }

    mouseReady = false;

    if (event == Event::Escape)
    {
      return PlaylistRequest::Cancel;
    }

    if (bodyBox.IsEmpty() || page == PlaylistPage::Failed)
    {
      return PlaylistRequest::None;
    }

    auto const visible =
      bodyBox.x_max - bodyBox.x_min + 1 >= requiredColumns && bodyBox.y_max - bodyBox.y_min + 1 >= requiredRows;

    if (page == PlaylistPage::Choose)
    {
      selected = std::min(selected, choices.size());

      if (auto const optDelta = listNavigationDelta(event, navigationPageRows(choiceBox), true); optDelta)
      {
        selected =
          static_cast<std::size_t>(moveSelection(static_cast<std::int32_t>(selected), *optDelta, choices.size() + 1));
      }
      else if (event == Event::Character("N"))
      {
        selected = choices.size();
        return PlaylistRequest::Create;
      }
      else if (event == Event::Return && visible)
      {
        if (selected == choices.size())
        {
          return PlaylistRequest::Create;
        }

        if (choices[selected].scope == ListMembershipScope::Eligible && selected >= firstVisible &&
            selected - firstVisible < choiceRows.size() && !choiceRows[selected - firstVisible].IsEmpty())
        {
          return PlaylistRequest::Choose;
        }
      }
    }
    else if (page == PlaylistPage::Added)
    {
      if (canOpen && visible && event == Event::Character("o"))
      {
        return PlaylistRequest::Open;
      }

      if (event == Event::Return)
      {
        return PlaylistRequest::Cancel;
      }
    }
    else if (visible)
    {
      return handleDecision(*this, event);
    }

    return PlaylistRequest::None;
  }

  ftxui::Element PlaylistPanel::render(i18n::MessageCatalog const& catalog,
                                       std::int32_t const terminalColumns,
                                       std::int32_t const terminalRows) const
  {
    using namespace ftxui;
    bindings.clear();
    bodyBox = kEmptyMouseBox;
    choiceBox = kEmptyMouseBox;

    if (tagPages.terminalColumns != terminalColumns || tagPages.terminalRows != terminalRows)
    {
      tagPages = {.terminalColumns = terminalColumns, .terminalRows = terminalRows};
    }

    auto const width = std::clamp(terminalColumns, 3, 86) - 2;
    auto const columns = std::max(1, style::popupPanelBodyColumns(width));
    constexpr std::int32_t kMinimumActionColumns = 12;
    requiredColumns = std::max(columns, kMinimumActionColumns);
    auto const height = std::max(3, terminalRows) - 2;
    auto hints = footer(*this, catalog, columns);
    auto const bodyRows = height - 3 - static_cast<std::int32_t>(hints.size());
    auto const title = removing ? requiredText(catalog, SharedMessageId::PlaylistRemove)
                                : requiredText(catalog, SharedMessageId::ListAddToPlaylist);
    auto rows = Elements{};

    if (page == PlaylistPage::Added || page == PlaylistPage::Failed)
    {
      appendNotice(rows, message, columns, page == PlaylistPage::Failed ? 3U : 0U);
    }

    rows.push_back(text(ellipsizeToCellWidth(flattenCellText(selectionLabel), columns)) | bold);

    if (page == PlaylistPage::Choose)
    {
      appendChoices(rows, *this, catalog, columns, bodyRows);
    }
    else if (page != PlaylistPage::Saving)
    {
      rows.push_back(text(ellipsizeToCellWidth(targetName(catalog, target), columns)));

      if (page == PlaylistPage::Added || page == PlaylistPage::Failed)
      {
        rows.push_back(text(ellipsizeToCellWidth(rt::serializeTagExpression(target.tag), columns)));
      }

      if (created && page != PlaylistPage::Added)
      {
        auto const name = ellipsizeToCellWidth(flattenCellText(target.name), columns);
        appendNotice(rows, i18n::requiredFormat(catalog, SharedMessageId::PlaylistCreated, {{"name", name}}), columns);
      }
    }

    if (page == PlaylistPage::Confirm || page == PlaylistPage::Retry)
    {
      requiredColumns = std::max(requiredColumns, cellWidth("Enter ") + cellWidth(submitLabel(*this, catalog)));
      appendNotice(rows, message, columns, 3);

      if (shared)
      {
        appendNotice(rows, requiredText(catalog, SharedMessageId::PlaylistSharedTag), columns);
      }

      if (removing)
      {
        appendNotice(rows, requiredText(catalog, SharedMessageId::PlaylistRemoveImpact), columns);
      }

      appendTag(rows, *this, columns, bodyRows);
    }

    requiredRows = static_cast<std::int32_t>(rows.size() + hints.size()) + 1;

    if (page == PlaylistPage::Choose && !choiceRows.empty())
    {
      requiredRows += static_cast<std::int32_t>(choiceRows.size()) - 1;
    }

    mouseReady = true;
    auto panelPtr = style::popupPanel(ellipsizeToCellWidth(title, columns),
                                      vbox({
                                        vbox(std::move(rows)) | yframe | yflex_shrink,
                                        separator(),
                                        vbox(std::move(hints)),
                                      }) |
                                        reflect(bodyBox)) |
                    size(WIDTH, EQUAL, width) | size(HEIGHT, LESS_THAN, height);
    return centerPopover(std::move(panelPtr));
  }
} // namespace ao::tui
