// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/rt/TrackPresentation.h>

#include <ftxui/screen/box.hpp>

#include <cstdint>

namespace ao::tui
{
  struct PresentationRowHitRegion final
  {
    std::int32_t rowIndex = -1;
    ftxui::Box box{};
    rt::TrackPresetId presentationId = rt::BuiltinPreset::Library;
  };
} // namespace ao::tui
