// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "library/testing/TrackTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/PictureType.h>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class ScanApplyOperation;
}

namespace ao::rt::test
{
  /// Replaces @p target and advances its timestamp so the next scan sees a changed file.
  void replaceFile(std::filesystem::path const& target, std::filesystem::path const& source);

  TrackId importOne(library::MusicLibrary& library);

  struct ScanFlacPicture final
  {
    PictureType type;
    std::string_view bytes;
  };

  /// Writes a metadata-readable FLAC fixture with a nonempty synthetic payload
  /// for identity hashing; the scan does not decode these bytes as audio
  /// frames. Identical comments, sample counts and pictures produce identical bytes.
  void writeScanFlacMetadataFixture(std::filesystem::path const& path,
                                    std::vector<std::string> const& comments,
                                    std::uint64_t totalSamples = 44100,
                                    std::span<ScanFlacPicture const> pictures = {});

  /// Reads one stored track's complete metadata spec through its cold record.
  library::test::TrackSpec storedTrackSpec(library::MusicLibrary const& library, TrackId trackId);

  void requirePrepared(ScanApplyOperation& operation);
} // namespace ao::rt::test
