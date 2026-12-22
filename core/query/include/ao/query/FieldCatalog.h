// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/query/Expression.h>
#include <ao/query/FieldIds.h>

#include <span>
#include <string_view>

namespace ao::query
{
  struct QueryVariableDescriptor final
  {
    VariableType type = VariableType::Metadata;
    Field field = Field::Title;
    std::string_view canonicalName;
    std::span<std::string_view const> aliases;
  };

  std::span<QueryVariableDescriptor const> queryVariableDescriptors(VariableType type);

  QueryVariableDescriptor const* findQueryVariableDescriptor(VariableType type, std::string_view name);
  QueryVariableDescriptor const* findQueryVariableDescriptor(Field field);
} // namespace ao::query
