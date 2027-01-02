// SPDX-License-Identifier: MIT

#include <ao/utility/Hash128.h>

#include "utility/Hex.h"

#include <string>

namespace ao::utility
{
  std::string hash128Hex(Hash128 const& hash)
  {
    return detail::lowerHex(hash.bytes);
  }
} // namespace ao::utility
