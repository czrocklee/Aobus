// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <boost/system/error_code.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>

struct udev;
struct udev_monitor;

namespace ao::audio::backend::detail
{
  struct AlsaMonitorSetupFailure final
  {
    std::string_view stage;
    std::int32_t error; // Positive errno-style number, or zero if unavailable.
  };

  struct AlsaNativeMonitor final
  {
    struct ContextDeleter final
    {
      void operator()(::udev* ptr) const noexcept;
    };

    struct MonitorDeleter final
    {
      void operator()(::udev_monitor* ptr) const noexcept;
    };

    // The monitor borrows its context, so destroy it first. This handle is
    // move-constructible but not move-assignable to preserve that order.
    std::unique_ptr<::udev, ContextDeleter> contextPtr;
    std::unique_ptr<::udev_monitor, MonitorDeleter> monitorPtr;
    int const fd = -1; // Borrowed from monitorPtr.

    boost::system::error_code receiveDevice() const noexcept;
  };

  // Probes setup only, not delivery of events or another process's monitor.
  std::expected<AlsaNativeMonitor, AlsaMonitorSetupFailure> openAlsaNativeMonitor() noexcept;
} // namespace ao::audio::backend::detail
