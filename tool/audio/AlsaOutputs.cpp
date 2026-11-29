// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/backend/detail/AlsaDeviceDiscovery.h"
#include "lib/audio/backend/detail/AlsaNativeMonitor.h"
#include <ao/audio/Device.h>

#include <iostream>
#include <print>

int main()
{
  auto const report = ao::audio::backend::detail::inspectAlsaPlaybackDevices();

  for (auto const& device : report.devices)
  {
    std::println("{}\t{}", device.description, device.id.raw());
  }

  for (auto const& issue : report.issues)
  {
    std::println(std::cerr, "{}", issue);
  }

  if (report.devices.empty())
  {
    std::println("No ALSA playback endpoints admitted; devices may be absent, inaccessible, or omitted.");
  }

  auto const monitorRes = ao::audio::backend::detail::openAlsaNativeMonitor();

  if (monitorRes)
  {
    std::println(std::cerr, "udev sound monitor setup: succeeded (event delivery not tested)");
  }
  else if (auto const& [stage, error] = monitorRes.error(); error != 0)
  {
    std::println(std::cerr, "udev sound monitor setup: failed at {} (error {})", stage, error);
  }
  else
  {
    std::println(std::cerr, "udev sound monitor setup: failed at {}", stage);
  }
}
