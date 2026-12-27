// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

namespace ao::uimodel
{
  struct LayoutComponentStateDocument;
  struct LayoutDocument;

  /**
   * @brief Promote runtime panel sizes from @p stateDoc into @p doc defaults.
   *
   * Match effective instances and write overrides on their authored nodes.
   * `split.positionPercent` becomes `initialPositionPercent` and
   * `collapsibleSplit.size` becomes `position`. Remaining state (e.g. `revealed`)
   * uses the new effective baseline.
   *
   * @return False without changing either document if no size matches or
   * preparation fails before or after promotion.
   */
  bool tryPromotePanelSizeDefaults(LayoutDocument& doc, LayoutComponentStateDocument& stateDoc);
} // namespace ao::uimodel
