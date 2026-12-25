// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/rt/NotificationIds.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace ftxui
{
  class Node;
  using Element = std::shared_ptr<Node>;
} // namespace ftxui

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::uimodel
{
  class ActivityStatusViewModel;
}

namespace ao::tui
{
  struct AnchoredOverlayTerminal;
  struct HitRegions;

  std::int32_t notificationCenterPanelColumns(i18n::MessageCatalog const& textCatalog,
                                              uimodel::ActivityStatusViewState const& state,
                                              std::int32_t terminalColumns);

  class NotificationCenterPanel final
  {
  public:
    ftxui::Box const& viewport() const noexcept { return _viewport; }
    void moveFocus(std::int32_t delta);
    void scroll(std::int32_t delta);
    void dismissFocused(uimodel::ActivityStatusViewModel& activity) const;
    void dismissAt(uimodel::ActivityStatusViewModel& activity, std::int32_t column, std::int32_t line) const;

    /// The popover borrows the panel and the frame's hit regions during layout and rendering.
    ftxui::Element renderPopover(i18n::MessageCatalog const& textCatalog,
                                 uimodel::ActivityStatusViewState const& state,
                                 HitRegions& hitRegions,
                                 AnchoredOverlayTerminal terminal);

    /// The returned element borrows the panel until the next render or reset.
    ftxui::Element render(i18n::MessageCatalog const& textCatalog,
                          uimodel::ActivityStatusViewState const& state,
                          std::int32_t columns = 0);

  private:
    class Content;

    struct Row final
    {
      std::optional<uimodel::ActivityDetailItem> optDetail{};
      std::size_t elementIndex = 0;
      std::int32_t firstLine = 0;
      std::int32_t lastLine = 0;
      ftxui::Box box{.x_max = -1, .y_max = -1};
      bool highlighted = false;

      rt::NotificationId id() const noexcept { return optDetail ? optDetail->id : rt::kInvalidNotificationId; }
      bool isDismissible() const noexcept { return !optDetail || optDetail->dismissible; }
    };

    std::vector<ftxui::Element> buildRows(i18n::MessageCatalog const& textCatalog,
                                          uimodel::ActivityStatusViewState const& state,
                                          std::int32_t bodyColumns);
    void reconcileRows(std::vector<Row> rows);
    std::optional<std::size_t> restoredFocus(std::vector<Row> const& rows) const;
    void layoutViewport(ftxui::Box viewport);
    Row const* visibleFocus() const;
    void dismiss(uimodel::ActivityStatusViewModel& activity, Row const& row) const;

    ftxui::Box _viewport{.x_max = -1, .y_max = -1};
    std::vector<Row> _rows{};
    std::uint64_t _compactRevision = 0;
    std::optional<std::size_t> _optFocus{};
    std::int32_t _top = 0;
    std::int32_t _lineCount = 0;
    bool _revealFocus = false;
  };
} // namespace ao::tui
