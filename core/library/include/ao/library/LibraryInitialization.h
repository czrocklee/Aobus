// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

namespace ao::library
{
  enum class InitializationMode : std::uint8_t
  {
    Preview,
    Apply,
  };

  enum class InitializationStatus : std::uint8_t
  {
    WouldInitialize,
    Initialized,
    AlreadyInitialized,
  };

  struct InitializationOptions final
  {
    std::uint64_t pinnedMapBytes = 0;
    bool flushCommits = true;
  };
} // namespace ao::library
