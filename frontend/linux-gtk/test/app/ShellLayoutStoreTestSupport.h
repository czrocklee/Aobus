// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstdint>

namespace ao::gtk::test
{
  /// Child process only: limits the size of every file write in the process.
  std::int32_t runLayoutPublicationProbe();
} // namespace ao::gtk::test
