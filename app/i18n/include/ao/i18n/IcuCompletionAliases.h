// SPDX-License-Identifier: MIT

#pragma once

#include <ao/rt/completion/CompletionAliasPolicy.h>

#include <memory>

namespace ao::i18n
{
  /** Creates an independent ICU policy. Never use one instance concurrently. */
  std::unique_ptr<rt::CompletionAliasPolicy> createIcuCompletionAliasPolicy();
} // namespace ao::i18n
