// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ao::rt
{
  inline constexpr std::size_t kMinimumCompletionAliasLength = 3;

  /** Derives transient completion-only spellings from admitted source text. */
  class CompletionAliasPolicy
  {
  public:
    CompletionAliasPolicy() = default;
    CompletionAliasPolicy(CompletionAliasPolicy const&) = delete;
    CompletionAliasPolicy(CompletionAliasPolicy&&) = delete;
    CompletionAliasPolicy& operator=(CompletionAliasPolicy const&) = delete;
    CompletionAliasPolicy& operator=(CompletionAliasPolicy&&) = delete;
    virtual ~CompletionAliasPolicy() = default;

    /// False keeps this value literal-only without calling makeAliasesInto. For admitted values that
    /// return true, the synchronous completion service treats derivation failure as an invariant violation.
    virtual bool canHaveAliases(std::string_view /*admittedUtf8Text*/) const noexcept { return true; }

    /// Replaces caller-owned storage with lower-case ASCII keys. Results for identical text must remain
    /// stable for the lifetime of the policy, including across library and locale changes.
    virtual Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view admittedUtf8Text) const = 0;
  };
} // namespace ao::rt
