// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/audio/Device.h>

#include <boost/system/error_code.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace ao::audio::backend::detail
{
  /** @brief Deterministic monitor and shutdown hooks for AlsaProvider tests. */
  struct AlsaProviderMonitorHooks final
  {
    struct NativeSource final
    {
      std::int32_t fd; // Borrowed until the native monitor stops.
      std::function<boost::system::error_code()> receiveDevice;
    };

    std::function<std::vector<Device>()> enumerateDevices;
    // No source simulates setup failure; otherwise wait on the supplied fd and receive synthetic events.
    std::function<std::optional<NativeSource>()> openNativeSource;
    std::function<void()> requestRefresh;
    std::function<void()> onRefreshComplete;
    // Override and observe the real recovery wait; true means a signal was acquired.
    std::function<std::chrono::steady_clock::time_point()> recoveryWaitDeadline;
    std::function<void(bool)> onRecoveryWaitComplete;
    std::function<void()> onMonitorExit;
    std::function<void()> onMonitorStateDestroyed;
    std::function<void()> onShutdownStarted;
    std::function<void()> onShutdownWait;
  };
} // namespace ao::audio::backend::detail
