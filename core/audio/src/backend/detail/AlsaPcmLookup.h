// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/audio/Device.h>

#include <functional>
#include <optional>
#include <string>

namespace ao::audio::backend::detail
{
  // A unique match in one live scan, not a reservation or a saved address.
  struct AlsaResolvedPcm final
  {
    std::string address;
    std::string displayName;
  };

  using AlsaPcmLookup = std::function<std::optional<AlsaResolvedPcm>(DeviceId const&)>;
} // namespace ao::audio::backend::detail
