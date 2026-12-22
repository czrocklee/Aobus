// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "runtime/library/LibraryOwner.h"
#include <ao/library/WritableMusicLibrary.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/source/TrackSourceCache.h>

namespace ao::async
{
  class Runtime;
}

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class CompletionAliasPolicy;
  class TextOrderingPolicy;

  /// The writer lease must cover both the initial publication baseline and the replica's first read.
  /// The runtime and the writer's underlying MusicLibrary must outlive the session.
  /// Call owner.beginClosing() and completion.stopQuickPreparation(), then runtime.requestStop() and runtime.join()
  /// before destroying the session.
  struct [[nodiscard]] LibrarySession final
  {
    LibrarySession(async::Runtime& runtime,
                   library::WritableMusicLibrary writer,
                   TextOrderingPolicy const* orderingPolicy,
                   CompletionAliasPolicy const* aliasPolicy);

    LibraryChanges changes;
    LibraryOwner owner;
    CompletionService completion;
    TrackSourceCache sources;

  private:
    LibrarySession(async::Runtime& runtime,
                   library::MusicLibrary& storage,
                   library::WritableMusicLibrary&& writer,
                   TextOrderingPolicy const* orderingPolicy,
                   CompletionAliasPolicy const* aliasPolicy);
  };
} // namespace ao::rt
