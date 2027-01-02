// SPDX-License-Identifier: MIT

#pragma once

#include <ao/rt/library/ScanPlan.h>

#include <string_view>

namespace ao::cli
{
  std::string_view scanClassificationName(rt::ScanClassification classification);
} // namespace ao::cli
