// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>

#include <optional>

namespace ao::uimodel
{
  struct PanelSizePromotion final
  {
    LayoutDocument layout;
    LayoutComponentStateDocument componentState;
  };

  /**
   * @brief Promote runtime panel sizes from @p stateDoc into @p doc defaults.
   *
   * Match effective instances and write overrides on their authored nodes.
   * `split.positionPercent` becomes `initialPositionPercent` and
   * `collapsibleSplit.size` becomes `position`. Remaining state (e.g. `revealed`)
   * uses the new effective baseline.
   *
   * @return The proposed layout and remaining state, no value if no size matches,
   * or the preparation error from the original or proposed layout.
   */
  Result<std::optional<PanelSizePromotion>> promotePanelSizeDefaults(LayoutDocument const& doc,
                                                                     LayoutComponentStateDocument const& stateDoc);
} // namespace ao::uimodel
