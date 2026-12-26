// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/library/AudioIdentityBatchWriter.h"

#include "runtime/library/AudioIdentityIndexer.h"
#include <ao/Error.h>
#include <ao/library/AudioIdentity.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/FileManifestView.h>
#include <ao/library/FileStatus.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/TrackWriter.h>

#include <expected>
#include <span>
#include <utility>

namespace ao::rt
{
  namespace
  {
    bool matchesCandidate(library::FileManifestView const& view, AudioIdentityWriteCandidate const& candidate) noexcept
    {
      return view.status() == library::FileStatus::Available &&
             !library::hasAudioIdentity(view.audioPayloadLength(), view.audioSignature()) &&
             view.fileSize() == candidate.fileSize && view.mtime() == candidate.optMtime;
    }
  } // namespace

  Result<AudioIdentityBatchCommitResult> applyAudioIdentityBatch(
    library::LibraryWrite& write,
    std::span<AudioIdentityWriteCandidate const> candidates)
  {
    auto writer = write.tracks();
    auto result = AudioIdentityBatchCommitResult{};

    for (auto const& candidate : candidates)
    {
      auto const optCurrent = writer.manifest(candidate.uri);

      if (!optCurrent || !matchesCandidate(*optCurrent, candidate))
      {
        ++result.skippedCount;
        continue;
      }

      auto builder = library::FileManifestBuilder::fromView(*optCurrent);
      builder.audioPayloadLength(candidate.identity.payloadLength).audioSignature(candidate.identity.signature);

      if (auto putRes = writer.updateManifest(candidate.uri, std::move(builder)); !putRes)
      {
        return std::unexpected{putRes.error()};
      }

      ++result.completedCount;
    }

    return result;
  }
} // namespace ao::rt
