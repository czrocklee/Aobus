// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/winui/app/StartupWarnings.h>

#include <optional>
#include <string>
#include <utility>

namespace ao::winui
{
  std::string StartupWarnings::add(std::string warning)
  {
    if (_line.empty())
    {
      _line = std::move(warning);
    }
    else
    {
      _line.push_back(' ');
      _line.append(warning);
    }

    return statusLine();
  }

  std::string StartupWarnings::statusLine() const
  {
    return _line;
  }

  std::optional<std::string> StartupWarnings::settle(bool const scansAtOpen, bool const scanFailed)
  {
    auto line = std::exchange(_line, {});

    if (!scansAtOpen || scanFailed || line.empty())
    {
      return std::nullopt;
    }

    return line;
  }
} // namespace ao::winui
