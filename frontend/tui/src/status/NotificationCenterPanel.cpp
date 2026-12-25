// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/status/NotificationCenterPanel.h"

#include "tui/common/AnchoredOverlay.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/input/HitRegions.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/StatusBar.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    constexpr std::int32_t kActivityProgressRailColumns = 10;
    constexpr std::string_view kCompactTarget = "compact";
    constexpr std::string_view kDetailTarget = "detail";
    constexpr std::string_view kNoTarget = "none";
    constexpr std::string_view kHintSeparator = "  ";

    std::string notificationFooter(i18n::MessageCatalog const& catalog, std::string_view const target)
    {
      return i18n::requiredFormat(catalog,
                                  i18n::TuiMessageId::ShellNotificationFooter,
                                  {{"target", target}, {"hideKey", "x"}, {"closeKey", "Esc"}});
    }

    ftxui::Element footerRows(i18n::MessageCatalog const& catalog,
                              std::string_view const target,
                              std::int32_t const columns)
    {
      auto const footer = notificationFooter(catalog, target);
      auto rows = ftxui::Elements{ftxui::separator()};
      auto line = std::string{};
      auto const flushLine = [&]
      {
        for (auto const& wrapped : wrapCellText(line, columns))
        {
          rows.push_back(style::panelFooterHint(wrapped));
        }

        line.clear();
      };

      for (auto const part : std::views::split(footer, kHintSeparator))
      {
        auto const hint = std::string_view{part};

        if (!line.empty() && cellWidth(line) + cellWidth(kHintSeparator) + cellWidth(hint) > columns)
        {
          flushLine();
        }

        if (!line.empty())
        {
          line += kHintSeparator;
        }

        line += hint;
      }

      flushLine();
      return ftxui::vbox(std::move(rows));
    }

    std::int32_t compactChromeColumns(uimodel::ActivityCompactState const& compact)
    {
      auto const labelColumns = cellWidth(activityKindLabel(compact.kind)) + cellWidth(" ");

      if (compact.hasDetails)
      {
        return labelColumns + cellWidth(" …");
      }

      return labelColumns + (compact.dismissible ? cellWidth(" ×") : 0);
    }

    std::int32_t detailChromeColumns(uimodel::ActivityDetailItem const& item)
    {
      return cellWidth(activityKindLabel(activityKindForSeverity(item.severity))) + cellWidth(" ") +
             (item.dismissible ? cellWidth(" x") : 0);
    }
  } // namespace

  // The actual viewport is known only at layout time. Reserve the same footer height
  // when focus scrolls out of view so hiding the action hint cannot reveal it again.
  class NotificationCenterPanel::Content final : public ftxui::Node
  {
  public:
    Content(NotificationCenterPanel& panel,
            ftxui::Element bodyPtr,
            ftxui::Element footerPtr,
            ftxui::Element offscreenPtr,
            ftxui::Element closePtr)
      : Node{{std::move(bodyPtr), std::move(footerPtr), std::move(offscreenPtr), std::move(closePtr)}}, _panel{panel}
    {
    }

    void ComputeRequirement() override
    {
      Node::ComputeRequirement();
      requirement_ = children_.front()->requirement();
      _footerHeight = std::max(children_[1]->requirement().min_y, children_[2]->requirement().min_y);
      requirement_.min_y += _footerHeight;
      requirement_.flex_shrink_y = 1;
    }

    void SetBox(ftxui::Box const box) override
    {
      Node::SetBox(box);
      auto const height = box.y_max - box.y_min + 1;
      auto const closeOnly = height <= _footerHeight;
      auto viewport = box;
      viewport.y_max -= closeOnly ? std::clamp(height - 1, 0, 1) : _footerHeight;
      _panel.layoutViewport(viewport);
      auto content = viewport;
      content.y_min -= _panel._top;
      content.y_max = content.y_min + _panel._lineCount - 1;
      children_.front()->SetBox(content);

      if (height <= 1)
      {
        _footerPtr.reset();
        return;
      }

      auto const offscreen = _panel._optFocus && _panel.visibleFocus() == nullptr;
      _footerPtr = closeOnly ? children_.back() : children_[offscreen ? 2 : 1];
      auto footer = box;
      footer.y_min = viewport.y_max + 1;
      _footerPtr->SetBox(footer);
    }

    void Render(ftxui::Screen& screen) override
    {
      auto const stencil = screen.stencil;
      screen.stencil = ftxui::Box::Intersection(stencil, _panel._viewport);
      children_.front()->Render(screen);

      if (_footerPtr)
      {
        screen.stencil = ftxui::Box::Intersection(stencil, box_);
        _footerPtr->Render(screen);
      }

      screen.stencil = stencil;
    }

  private:
    NotificationCenterPanel& _panel;
    ftxui::Element _footerPtr{};
    std::int32_t _footerHeight = 0;
  };

  std::int32_t notificationCenterPanelColumns(i18n::MessageCatalog const& textCatalog,
                                              uimodel::ActivityStatusViewState const& state,
                                              std::int32_t const terminalColumns)
  {
    auto contentColumns = cellWidth(overlayLabel(textCatalog, Overlay::Notifications));

    if (hasVisibleActivity(&state))
    {
      contentColumns =
        std::max(contentColumns, compactChromeColumns(state.compact) + cellWidth(flattenCellText(state.compact.text)));

      if (state.compact.dismissible)
      {
        contentColumns = std::max(contentColumns, cellWidth(notificationFooter(textCatalog, kCompactTarget)));
      }
    }
    else if (!uimodel::hasDetailContent(state.detail))
    {
      contentColumns =
        std::max(contentColumns, cellWidth(i18n::requiredText(textCatalog, i18n::SharedMessageId::NotificationNone)));
    }

    if (state.detail.optLibraryTask)
    {
      contentColumns =
        std::max(contentColumns, cellWidth(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryTaskLabel)));
      contentColumns = std::max(
        contentColumns,
        cellWidth(flattenCellText(state.detail.optLibraryTask->message)) + cellWidth(" ") +
          cellWidth(activityProgressRail(state.detail.optLibraryTask->progressFraction, kActivityProgressRailColumns)));
    }

    auto detailTarget = kNoTarget;

    for (auto const& item : state.detail.items)
    {
      contentColumns = std::max(contentColumns, detailChromeColumns(item) + cellWidth(item.message));

      if (item.dismissible)
      {
        detailTarget = kDetailTarget;
      }
    }

    contentColumns = std::max(contentColumns, cellWidth(notificationFooter(textCatalog, detailTarget)));
    return style::popupPanelColumnsForContent(contentColumns, terminalColumns);
  }

  void NotificationCenterPanel::moveFocus(std::int32_t const delta)
  {
    auto const step = delta > 0 ? 1 : -1;

    if (!_optFocus)
    {
      scroll(step);
      return;
    }

    auto const count = static_cast<std::int32_t>(_rows.size());
    auto const current = static_cast<std::int32_t>(*_optFocus);

    for (auto index = current + step; index >= 0 && index < count; index += step)
    {
      if (auto const row = static_cast<std::size_t>(index); _rows[row].isDismissible())
      {
        _optFocus = row;
        _revealFocus = true;
        return;
      }
    }

    scroll(step);
  }

  void NotificationCenterPanel::scroll(std::int32_t const delta)
  {
    auto const maxTop = std::max(0, _lineCount - navigationPageRows(_viewport));
    _top = moveSelection(_top, delta, static_cast<std::size_t>(maxTop) + 1);
    _revealFocus = false;
  }

  void NotificationCenterPanel::dismissFocused(uimodel::ActivityStatusViewModel& activity) const
  {
    if (auto const* row = visibleFocus(); row != nullptr && row->highlighted && !row->box.IsEmpty())
    {
      dismiss(activity, *row);
    }
  }

  void NotificationCenterPanel::dismissAt(uimodel::ActivityStatusViewModel& activity,
                                          std::int32_t const column,
                                          std::int32_t const line) const
  {
    if (!_viewport.Contain(column, line))
    {
      return;
    }

    for (auto const& row : _rows)
    {
      if (row.isDismissible() && row.box.Contain(column, line))
      {
        dismiss(activity, row);
        return;
      }
    }
  }

  ftxui::Element NotificationCenterPanel::renderPopover(i18n::MessageCatalog const& textCatalog,
                                                        uimodel::ActivityStatusViewState const& state,
                                                        HitRegions& hitRegions,
                                                        AnchoredOverlayTerminal const terminal)
  {
    constexpr std::int32_t kPanelRows = 12;
    auto const columns =
      notificationCenterPanelColumns(textCatalog, state, std::max(1, terminal.columns - kAnchoredOverlayHaloColumns));
    return followingAnchoredOverlay(mousePanel(render(textCatalog, state, columns), hitRegions.overlayPanel) |
                                      ftxui::size(ftxui::HEIGHT, ftxui::LESS_THAN, kPanelRows),
                                    hitRegions.activityStatusBox,
                                    AnchoredOverlayPlacement::Above,
                                    AnchoredOverlaySize{.columns = columns, .rows = kPanelRows},
                                    terminal,
                                    AnchoredOverlayOptions{.fallbackToBottom = true});
  }

  ftxui::Element NotificationCenterPanel::render(i18n::MessageCatalog const& textCatalog,
                                                 uimodel::ActivityStatusViewState const& state,
                                                 std::int32_t const columns)
  {
    using namespace ftxui;

    auto const panelColumns = columns <= 0 ? notificationCenterPanelColumns(textCatalog, state, 0) : columns;
    auto const bodyColumns = style::popupPanelBodyColumns(panelColumns);
    auto rows = buildRows(textCatalog, state, bodyColumns);
    auto target = kNoTarget;

    if (_optFocus)
    {
      auto& selected = _rows[*_optFocus];
      selected.highlighted = true;
      target = selected.optDetail ? kDetailTarget : kCompactTarget;
      auto& elementPtr = rows[selected.elementIndex];
      elementPtr = std::move(elementPtr) | style::selected();
    }

    for (auto& row : _rows)
    {
      if (!row.isDismissible())
      {
        continue;
      }

      auto& elementPtr = rows[row.elementIndex];
      elementPtr = std::move(elementPtr) | reflect(row.box);
    }

    auto contentPtr =
      std::make_shared<Content>(*this,
                                vbox(std::move(rows)),
                                footerRows(textCatalog, target, bodyColumns),
                                _optFocus ? footerRows(textCatalog, "offscreen", bodyColumns) : emptyElement(),
                                style::panelFooterHint(notificationFooter(textCatalog, kNoTarget)));
    return style::popupPanel(overlayLabel(textCatalog, Overlay::Notifications), std::move(contentPtr)) |
           size(WIDTH, EQUAL, panelColumns);
  }

  std::vector<ftxui::Element> NotificationCenterPanel::buildRows(i18n::MessageCatalog const& textCatalog,
                                                                 uimodel::ActivityStatusViewState const& state,
                                                                 std::int32_t const bodyColumns)
  {
    using namespace ftxui;

    auto rows = Elements{};
    auto targets = std::vector<Row>{};
    targets.reserve(state.detail.items.size() + 1);

    if (hasVisibleActivity(&state))
    {
      if (state.compact.dismissible)
      {
        targets.push_back({});
      }

      auto compact = state.compact;
      compact.optProgressFraction.reset();
      auto const messageColumns = bodyColumns - compactChromeColumns(compact);
      compact.text = truncateToCellWidth(flattenCellText(compact.text), std::max(1, messageColumns));
      rows.push_back(activityCompactLine(compact));

      if (uimodel::hasDetailContent(state.detail))
      {
        rows.push_back(separator());
      }
    }

    if (state.detail.optLibraryTask)
    {
      rows.push_back(text(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryTaskLabel)) | style::accent());
      rows.push_back(hbox({
        text(flattenCellText(state.detail.optLibraryTask->message)) | flex,
        text(" "),
        text(activityProgressRail(state.detail.optLibraryTask->progressFraction, kActivityProgressRailColumns)) |
          style::accent(),
      }));

      if (!state.detail.items.empty())
      {
        rows.push_back(separator());
      }
    }

    auto lineCount = static_cast<std::int32_t>(rows.size());

    for (auto const& item : state.detail.items)
    {
      auto const itemKind = activityKindForSeverity(item.severity);
      auto const messageColumns = std::max(1, bodyColumns - detailChromeColumns(item));
      auto bodyRows = Elements{};

      for (auto const& line : wrapCellText(item.message, messageColumns))
      {
        bodyRows.push_back(text(line));
      }

      auto const firstLine = lineCount;
      lineCount += std::max(1, static_cast<std::int32_t>(bodyRows.size()));

      targets.push_back(
        {.optDetail = item, .elementIndex = rows.size(), .firstLine = firstLine, .lastLine = lineCount - 1});

      rows.push_back(hbox({
        text(activityKindLabel(itemKind)) | bold,
        text(" "),
        vbox(std::move(bodyRows)) | flex,
        item.dismissible ? text(" x") : emptyElement(),
      }));
    }

    if (rows.empty())
    {
      rows.push_back(text(i18n::requiredText(textCatalog, i18n::SharedMessageId::NotificationNone)));
    }

    _lineCount = std::max(1, lineCount);
    reconcileRows(std::move(targets));
    _compactRevision = state.compactRevision;
    return rows;
  }

  void NotificationCenterPanel::reconcileRows(std::vector<Row> rows)
  {
    auto const optFocus = restoredFocus(rows);

    if (optFocus && (!_optFocus || _rows[*_optFocus].id() != rows[*optFocus].id()))
    {
      _revealFocus = _revealFocus || !_optFocus || visibleFocus() != nullptr;
    }

    auto const anchor =
      std::ranges::find_if(_rows, [this](Row const& row) { return row.firstLine <= _top && _top <= row.lastLine; });

    if (anchor != _rows.end())
    {
      if (auto const current = std::ranges::find(rows, anchor->id(), &Row::id); current != rows.end())
      {
        _top = std::min(current->firstLine + (_top - anchor->firstLine), current->lastLine);
      }
    }

    _optFocus = optFocus;
    _rows = std::move(rows);
  }

  std::optional<std::size_t> NotificationCenterPanel::restoredFocus(std::vector<Row> const& rows) const
  {
    if (_optFocus)
    {
      auto const surviving = [&](Row const& old) -> std::optional<std::size_t>
      {
        if (!old.isDismissible())
        {
          return std::nullopt;
        }

        if (auto const current = std::ranges::find(rows, old.id(), &Row::id);
            current != rows.end() && current->isDismissible())
        {
          return static_cast<std::size_t>(current - rows.begin());
        }

        return std::nullopt;
      };

      for (auto index = *_optFocus; index < _rows.size(); ++index)
      {
        if (auto const optNext = surviving(_rows[index]); optNext)
        {
          return optNext;
        }
      }

      for (auto index = *_optFocus; index > 0; --index)
      {
        if (auto const optPrevious = surviving(_rows[index - 1]); optPrevious)
        {
          return optPrevious;
        }
      }
    }

    auto const first = std::ranges::find_if(rows, &Row::isDismissible);
    return first == rows.end() ? std::nullopt : std::optional<std::size_t>{first - rows.begin()};
  }

  void NotificationCenterPanel::layoutViewport(ftxui::Box const viewport)
  {
    _viewport = viewport;
    auto const height = std::max(0, viewport.y_max - viewport.y_min + 1);

    if (_revealFocus && _optFocus && height > 0)
    {
      auto const& row = _rows[*_optFocus];
      auto const bottom = std::min(row.lastLine, row.firstLine + height - 1);
      _top = std::clamp(_top, bottom - height + 1, row.firstLine);
      _revealFocus = false;
    }

    _top = std::clamp(_top, 0, std::max(0, _lineCount - height));
  }

  NotificationCenterPanel::Row const* NotificationCenterPanel::visibleFocus() const
  {
    if (!_optFocus || _viewport.IsEmpty())
    {
      return nullptr;
    }

    auto const& row = _rows[*_optFocus];
    auto const bottom = _top + _viewport.y_max - _viewport.y_min;
    return row.lastLine >= _top && row.firstLine <= bottom ? &row : nullptr;
  }

  void NotificationCenterPanel::dismiss(uimodel::ActivityStatusViewModel& activity, Row const& row) const
  {
    auto const& state = activity.viewState();

    if (!row.optDetail)
    {
      if (state.compact.dismissible && state.compactRevision == _compactRevision)
      {
        activity.dismissCompact();
      }

      return;
    }

    auto const& painted = *row.optDetail;
    auto const current = std::ranges::find(state.detail.items, painted.id, &uimodel::ActivityDetailItem::id);

    if (current != state.detail.items.end() && current->dismissible && current->severity == painted.severity &&
        current->message == painted.message)
    {
      activity.hideDetailNotification(painted.id);
    }
  }
} // namespace ao::tui
