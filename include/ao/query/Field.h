// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/query/Expression.h>
#include <ao/query/FieldIds.h>

#include <string>
#include <string_view>
#include <utility>

namespace ao::library
{
  class TrackView;
} // namespace ao::library

namespace ao::query
{
  constexpr AccessProfile combineAccessProfiles(AccessProfile lhs, AccessProfile rhs) noexcept
  {
    return static_cast<AccessProfile>(std::to_underlying(lhs) | std::to_underlying(rhs));
  }

  AccessProfile accessProfile(Field field);
  bool isDictionaryField(Field field);
  bool isCreditField(Field field);
  bool isStringField(Field field);
  bool isTagField(Field field);

  /**
   * Reads the dictionary ID stored in a dictionary-backed metadata field.
   * Returns kInvalidDictionaryId for non-dictionary fields. The TrackView tier
   * that owns @p field must be valid.
   */
  DictionaryId dictionaryFieldId(library::TrackView const& track, Field field);

  std::string_view fieldDisplayName(Field field);
  char variablePrefix(VariableType type);
  std::string variableDisplayName(VariableType type, std::string_view name);
  std::string variableDisplayName(VariableExpression const& variable);

  bool hasRequiredTrackData(AccessProfile profile, library::TrackView const& track);
} // namespace ao::query
