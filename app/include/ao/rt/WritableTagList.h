// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <optional>
#include <string>
#include <string_view>

namespace ao::rt
{
  /// Serializes the supplied tag name as one query variable, not as raw query text.
  std::string serializeTagExpression(std::string_view tag);

  /**
   * Returns the tag controlled by a List expression only when the parsed AST
   * root is one positive tag variable. This is a derived editing capability,
   * not a persisted List kind.
   */
  std::optional<std::string> writableTagForListExpression(std::string_view expression);

  /// Returns whether the parsed expression references the tag by NFC identity.
  bool hasListExpressionTagReference(std::string_view expression, std::string_view tag);

  /// For a mutation scanning multiple expressions: reuse the NFC tag and propagate normalization failures.
  Result<bool> checkNormalizedListTagReference(std::string_view expression, std::string_view normalizedTag);
} // namespace ao::rt
