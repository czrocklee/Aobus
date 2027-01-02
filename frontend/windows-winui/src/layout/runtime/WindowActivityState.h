// SPDX-License-Identifier: MIT

#pragma once

namespace ao::winui::layout
{
  /// Shell-lifetime visibility and minimization used to admit component UI work.
  struct WindowActivityState final
  {
    bool visible = true;
    bool minimized = false;

    friend bool operator==(WindowActivityState const&, WindowActivityState const&) = default;
  };
} // namespace ao::winui::layout
