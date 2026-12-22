// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/backend/detail/AlsaNativeMonitor.h"

#include <ao/utility/Raii.h>

#include <boost/system/error_code.hpp>
#include <boost/system/system_category.hpp>

extern "C"
{
#include <libudev.h>
}

#include <cerrno>
#include <expected>
#include <utility>

namespace ao::audio::backend::detail
{
  void AlsaNativeMonitor::ContextDeleter::operator()(::udev* const ptr) const noexcept
  {
    ::udev_unref(ptr);
  }

  void AlsaNativeMonitor::MonitorDeleter::operator()(::udev_monitor* const ptr) const noexcept
  {
    ::udev_monitor_unref(ptr);
  }

  boost::system::error_code AlsaNativeMonitor::receiveDevice() const noexcept
  {
    errno = 0;
    auto const devicePtr = utility::makeUniquePtr<::udev_device_unref>(::udev_monitor_receive_device(monitorPtr.get()));
    return devicePtr ? boost::system::error_code{}
                     : boost::system::error_code{errno != 0 ? errno : EIO, boost::system::system_category()};
  }

  std::expected<AlsaNativeMonitor, AlsaMonitorSetupFailure> openAlsaNativeMonitor() noexcept
  {
    errno = 0;
    auto contextPtr = decltype(AlsaNativeMonitor::contextPtr){::udev_new()};

    if (!contextPtr)
    {
      return std::unexpected{AlsaMonitorSetupFailure{.stage = "create udev context", .error = errno}};
    }

    errno = 0;
    auto monitorPtr =
      decltype(AlsaNativeMonitor::monitorPtr){::udev_monitor_new_from_netlink(contextPtr.get(), "udev")};

    if (!monitorPtr)
    {
      return std::unexpected{AlsaMonitorSetupFailure{.stage = "create udev monitor", .error = errno}};
    }

    if (auto const result = ::udev_monitor_filter_add_match_subsystem_devtype(monitorPtr.get(), "sound", nullptr);
        result < 0)
    {
      return std::unexpected{AlsaMonitorSetupFailure{.stage = "add sound filter", .error = -result}};
    }

    if (auto const result = ::udev_monitor_enable_receiving(monitorPtr.get()); result < 0)
    {
      return std::unexpected{AlsaMonitorSetupFailure{.stage = "enable receiving", .error = -result}};
    }

    auto const fd = ::udev_monitor_get_fd(monitorPtr.get());

    if (fd < 0)
    {
      return std::unexpected{AlsaMonitorSetupFailure{.stage = "get monitor fd", .error = -fd}};
    }

    return AlsaNativeMonitor{.contextPtr = std::move(contextPtr), .monitorPtr = std::move(monitorPtr), .fd = fd};
  }
} // namespace ao::audio::backend::detail
