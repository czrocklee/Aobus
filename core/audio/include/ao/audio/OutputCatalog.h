// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>

#include <vector>

namespace ao::audio
{
  struct ProfileDescriptor final
  {
    ProfileId id{};

    bool operator==(ProfileDescriptor const&) const = default;
  };

  struct BackendDescriptor final
  {
    BackendId id{};
    std::vector<ProfileDescriptor> supportedProfiles{};

    bool operator==(BackendDescriptor const&) const = default;
  };

  struct OutputCatalogEntry final
  {
    BackendDescriptor descriptor{};
    std::vector<Device> devices{};

    bool operator==(OutputCatalogEntry const&) const = default;
  };
} // namespace ao::audio
