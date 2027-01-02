// SPDX-License-Identifier: MIT

#pragma once

#include <ao/Error.h>
#include <ao/rt/library/LibraryAuthoring.h>

namespace ao::cli
{
  Result<> validateListOrderCommandStatus(rt::AuthoringStatus status);
}
