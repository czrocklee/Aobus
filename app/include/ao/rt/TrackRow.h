// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/AudioCodec.h>
#include <ao/CoreIds.h>
#include <ao/FileTimestamp.h>
#include <ao/library/FileStatus.h>
#include <ao/library/RecordingDate.h>
#include <ao/rt/TrackFieldValue.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ao::rt
{
  // Plain read-model DTO for a single track row. Carries resolved values only
  // (dictionary strings already resolved, codec/status as library value enums);
  // no storage handles or transactions cross this boundary.
  struct TrackRow final
  {
    TrackId id{};
    ResourceId coverArtId{kInvalidResourceId};
    std::optional<std::filesystem::path> optUriPath{};

    std::string title{};
    std::string artist{};
    std::string album{};
    std::string albumArtist{};
    std::string genre{};
    std::string composer{};
    std::string conductor{};
    std::string ensemble{};
    std::string work{};
    std::string movement{};
    std::string soloist{};
    std::vector<std::string> tags{};

    TrackFieldDuration duration{0};
    std::uint16_t conductorCount = 0;
    std::uint16_t ensembleCount = 0;
    std::uint16_t soloistCount = 0;
    std::uint16_t year = 0;
    library::RecordingDate recordingDate{};
    std::uint16_t discNumber = 0;
    std::uint16_t discTotal = 0;
    std::uint16_t trackNumber = 0;
    std::uint16_t trackTotal = 0;
    std::uint16_t movementNumber = 0;
    std::uint16_t movementTotal = 0;

    std::uint32_t sampleRate = 0;
    std::uint8_t channels = 0;
    std::uint8_t bitDepth = 0;
    AudioCodec codec = AudioCodec::Unknown;
    std::uint32_t bitrate = 0;
    std::uint64_t fileSize = 0;
    // Absence means no manifest modification time was recorded; the epoch-zero
    // instant is a present value and stays distinct from absence.
    std::optional<FileTimestamp> optModifiedTime{};
    library::FileStatus status = library::FileStatus::Available;
  };
} // namespace ao::rt
