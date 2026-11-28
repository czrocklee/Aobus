// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/rt/WritableTagList.h>

#include <string>
#include <string_view>

namespace ao::uimodel
{
  // Display only: distinguish the empty name from a literal name that looks like its quoted spelling.
  constexpr bool needsQuotedTagLabel(std::string_view const tag)
  {
    return tag.empty() || tag.starts_with("#\"");
  }

  inline std::string formatTagName(std::string_view const tag)
  {
    return needsQuotedTagLabel(tag) ? rt::serializeTagExpression(tag) : std::string{tag};
  }
} // namespace ao::uimodel
