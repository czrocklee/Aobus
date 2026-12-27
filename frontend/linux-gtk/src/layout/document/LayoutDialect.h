// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/uimodel/layout/document/LayoutDialect.h>

#include <string>
#include <string_view>

namespace ao::gtk::layout
{
  /// GTK-specific styling and tooltip rules layered onto shared layout validation.
  uimodel::LayoutDialect const& layoutDialect() noexcept;

  std::string defaultTabTitle(std::string_view nodeId);
} // namespace ao::gtk::layout
