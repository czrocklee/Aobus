// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/query/FieldIds.h>

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace ao::query
{
  inline constexpr std::uint32_t kNoFormatDictionarySymbol = std::numeric_limits<std::uint32_t>::max();

  enum class FormatOpCode : std::uint8_t
  {
    AppendLiteral,
    AppendField,
  };

  struct FormatInstruction final
  {
    FormatOpCode op = FormatOpCode::AppendLiteral;
    Field field = Field::Title;
    std::uint32_t literalIndex = 0;
    std::uint32_t dictionarySymbol = kNoFormatDictionarySymbol;
  };

  struct FormatPlan final
  {
    std::vector<FormatInstruction> instructions;
    std::vector<std::string> literals;
    std::vector<std::string> dictionarySymbols;
    bool requiresDictionary = false;
    AccessProfile accessProfile = AccessProfile::NoTrackData;
  };

  /// Compile scalar format text without exposing the intermediate expression tree.
  Result<FormatPlan> compileFormatText(std::string_view text);
} // namespace ao::query
