// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "audio/backend/detail/AlsaPcmLookup.h"
#include <ao/audio/Device.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct udev_device;

namespace ao::audio::backend::detail
{
  struct AlsaCardIdentity final
  {
    std::string topology{};
    std::string model{};
    std::string usbInterface{};
    std::string reportedSerial{};
  };

  // Qualify the hardware ancestry and reconcile the paths reported by the control and card.
  std::expected<AlsaCardIdentity, std::string_view> readAlsaControlIdentity(::udev_device& control, std::int32_t card);

  // One direct playback PCM and the physical evidence captured for its card.
  struct AlsaPlaybackEndpoint final
  {
    std::int32_t card = -1;
    std::int32_t device = -1;
    std::string displayName{};
    std::string pcmId{};
    AlsaCardIdentity cardIdentity{};
  };

  std::vector<Device> describeAlsaPlaybackEndpoints(std::span<AlsaPlaybackEndpoint const> endpoints,
                                                    std::vector<std::string>* issues = nullptr);

  std::optional<AlsaResolvedPcm> resolveAlsaPlaybackDevice(DeviceId const& id,
                                                           std::span<AlsaPlaybackEndpoint const> endpoints);

  // Bind to the distinguishable topology and PCM, not a physical unit or socket.
  // The description is the current numeric hw address, not routing authority.
  std::vector<Device> enumerateAlsaPlaybackDevices();

  struct AlsaDiscoveryReport final
  {
    std::vector<Device> devices{};
    std::vector<std::string> issues{};
  };

  // The same scan as enumeration, with omission reasons for the developer tool.
  AlsaDiscoveryReport inspectAlsaPlaybackDevices();

  // Rescan native endpoints; the address and label belong to this snapshot only.
  std::optional<AlsaResolvedPcm> resolveAlsaPlaybackDevice(DeviceId const& id);
} // namespace ao::audio::backend::detail
