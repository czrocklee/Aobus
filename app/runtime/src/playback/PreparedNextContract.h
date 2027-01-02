// SPDX-License-Identifier: MIT

#pragma once

#include <source_location>

namespace ao::rt::detail
{
  void expectPreparedNextSlotAvailable(bool hasActivePreparedToken,
                                       std::source_location location = std::source_location::current());
} // namespace ao::rt::detail
