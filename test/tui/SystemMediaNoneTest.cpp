// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/MainLoopWait.h"
#include "tui/SystemMedia.h"

#include <catch2/catch_test_macros.hpp>

#include <utility>

namespace ao::tui::test
{
  TEST_CASE("SystemMedia - a build without a backend keeps the terminal wait unwrapped")
  {
    auto waitPtr = createMainLoopWait();
    auto const* const terminalWait = waitPtr.get();

    CHECK(createSystemMediaMainLoopWait(std::move(waitPtr)).get() == terminalWait);
  }
} // namespace ao::tui::test
