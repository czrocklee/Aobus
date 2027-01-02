// SPDX-License-Identifier: MIT

#pragma once

#include "runtime/library/AudioIdentityIndexer.h"
#include <ao/Error.h>

#include <span>

namespace ao::library
{
  class LibraryWrite;
}

namespace ao::rt
{
  Result<AudioIdentityBatchCommitResult> applyAudioIdentityBatch(
    library::LibraryWrite& write,
    std::span<AudioIdentityWriteCandidate const> candidates);
} // namespace ao::rt
