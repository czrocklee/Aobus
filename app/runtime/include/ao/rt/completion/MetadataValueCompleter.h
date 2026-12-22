// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/library/Credits.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>

#include <cstddef>
#include <string_view>
#include <vector>

namespace ao::rt
{
  class CompletionService;

  /** The vocabulary service must outlive either returned credit provider. */
  CompletionProvider makeCreditNameCompletionProvider(CompletionService& vocabulary,
                                                      library::CreditKind kind,
                                                      std::size_t limit = kCompletionResultLimit);
  CompletionProvider makeCreditRoleCompletionProvider(CompletionService& vocabulary,
                                                      std::size_t limit = kCompletionResultLimit);

  class MetadataValueCompleter final
  {
  public:
    MetadataValueCompleter(CompletionService& vocabulary, TrackField field);

    std::vector<CompletionItem> complete(std::string_view prefix, std::size_t limit = kCompletionResultLimit);
    CompletionProvider asProvider() const;

  private:
    CompletionService& _vocabulary;
    TrackField _field;
  };
} // namespace ao::rt
