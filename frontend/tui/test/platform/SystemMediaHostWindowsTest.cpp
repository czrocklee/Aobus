// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/SystemMediaHostWindows.h"

#include <catch2/catch_test_macros.hpp>

namespace ao::tui::test
{
  TEST_CASE("System media host - an external close request leaves the anchor window alive")
  {
    auto const host = SystemMediaHost{};
    auto* const window = host.window();
    REQUIRE(window != nullptr);

    ::SendMessageW(window, WM_CLOSE, 0, 0);

    CHECK(::IsWindow(window) != FALSE);
  }

  TEST_CASE("System media host - destruction destroys the anchor window")
  {
    auto* window = HWND{};

    {
      auto const host = SystemMediaHost{};
      window = host.window();
      REQUIRE(window != nullptr);
    }

    CHECK(::IsWindow(window) == FALSE);
  }
} // namespace ao::tui::test
