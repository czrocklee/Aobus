// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>

#include <ftxui/screen/box.hpp>

#include <cstdint>
#include <optional>

namespace ao::tui
{
  struct OutputDeviceRowHitRegion final
  {
    std::int32_t rowIndex = -1;
    uimodel::OutputDeviceRow::Kind kind = uimodel::OutputDeviceRow::Kind::BackendHeader;
    audio::BackendId backendId{};
    audio::DeviceId deviceId{};
    audio::ProfileId profileId{};
    std::optional<audio::OutputDeviceSelection> optRoutingPolicySelection{};
    ftxui::Box box{};
    ftxui::Box secondaryBox{};
  };
} // namespace ao::tui
