// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "ViewIds.h"
#include <ao/CoreIds.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputCatalog.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/Transport.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ao::rt
{
  inline bool supportsOutputProfile(audio::Device const& device, audio::ProfileId const& profile)
  {
    return profile != audio::kProfileExclusive || !device.id.empty();
  }

  struct NowPlayingInfo final
  {
    TrackId trackId = kInvalidTrackId;
    ListId sourceListId = kInvalidListId;
    ViewId sourceViewId = kInvalidViewId;
    ResourceId coverArtId = kInvalidResourceId;
    std::string title{};
    std::string artist{};
    std::string album{};

    bool operator==(NowPlayingInfo const&) const = default;
  };

  struct VolumeState final
  {
    // Finite application level in [0, 1]; raw backend gain remains in the audio layer.
    float level = 1.0F;
    bool muted = false;
    bool available = false;
    bool hardwareAssisted = false;

    bool operator==(VolumeState const&) const = default;
  };

  struct OutputState final
  {
    audio::OutputDeviceSelection selectedDevice{}; // Engine-confirmed configuration, not a persisted request.
    std::optional<audio::OutputDeviceSelection> optPendingOutputSelection{};
    std::vector<audio::OutputCatalogEntry> availableBackends{};

    bool operator==(OutputState const&) const = default;
  };

  /** Runtime identity of one installed playback subject occurrence. */
  struct PlaybackOccurrenceId final
  {
    std::uint64_t value = 0;

    auto operator<=>(PlaybackOccurrenceId const&) const = default;
    bool operator==(PlaybackOccurrenceId const&) const = default;
  };

  struct PlaybackState final
  {
    audio::Transport transport = audio::Transport::Idle;
    PlaybackOccurrenceId occurrenceId{};
    std::chrono::milliseconds elapsed{0};
    std::chrono::milliseconds duration{0};
    bool ready = false;

    NowPlayingInfo nowPlaying{};
    VolumeState volume{};
    OutputState output{};
    audio::QualityResult quality{};
    std::uint64_t revision = 0;
  };
} // namespace ao::rt
