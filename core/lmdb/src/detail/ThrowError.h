// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <source_location>

namespace ao::lmdb
{
  void failRead(char const* origin, std::int32_t code, bool transactionOwned);
  [[noreturn]] void throwOnMutationError(char const* origin,
                                         std::int32_t code,
                                         std::source_location location = std::source_location::current());
}
