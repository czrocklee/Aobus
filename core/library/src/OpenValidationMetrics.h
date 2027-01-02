// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>

namespace ao::library::detail
{
  /** Source-private counters used to prove the open validator's growth law. */
  struct OpenValidationMetrics final
  {
    std::size_t namedDatabaseOpens = 0;
    std::size_t trackCursorRows = 0;
    std::size_t manifestPointReads = 0;
  };

  void resetOpenValidationMetrics() noexcept;
  void recordOpenValidationNamedDatabaseOpen() noexcept;
  void recordOpenValidationTrackRow() noexcept;
  void recordOpenValidationManifestPointRead() noexcept;
  OpenValidationMetrics openValidationMetrics() noexcept;
} // namespace ao::library::detail
