// SPDX-License-Identifier: MIT

#pragma once

#include <string>

namespace ao::cli
{
  std::string queryFilterUsageHint();
  std::string formatExpressionUsageHint();
  std::string trackShowHelpFooter();
  std::string trackUpdateHelpFooter();
  std::string trackHelpFooter();
  std::string listCreateHelpFooter();
} // namespace ao::cli
