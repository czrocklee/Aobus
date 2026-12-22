// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/TrackField.h>
#include <ao/uimodel/playback/output/PlaybackOutputText.h>
#include <ao/uimodel/playback/quality/AudioQualityFormatter.h>
#include <ao/uimodel/presentation/CoverArtPlaceholder.h>

#include <cstdint>
#include <functional>
#include <string>

namespace ao::rt
{
  class PlaybackService;
  struct PlaybackSnapshot;
  struct PlaybackTransportSnapshot;
}

namespace ao::uimodel
{
  enum class NowPlayingFieldAction : std::uint8_t
  {
    None,
    Reveal,
    PlayPause,
    FilterByField,
  };

  struct NowPlayingActionCommand final
  {
    enum class Type : std::uint8_t
    {
      None,
      Reveal,
      PlayPause,
      Navigate,
    };

    Type type = Type::None;
    std::string navigateQuery;
  };

  struct AudioPipelineViewState final
  {
    audio::QualityResult quality{};
    std::string deviceName{};
    AudioIconKind deviceIconKind = AudioIconKind::OutputDevice;
    std::string plainTextFallback{};
  };

  struct NowPlayingViewState final
  {
    ResourceId coverArtId = kInvalidResourceId;
    std::string streamInfo;
    AudioPipelineViewState audioPipeline{};
    CoverArtPlaceholderIdentity coverArtPlaceholderIdentity{};
    AudioQualityCategory qualityCategory = AudioQualityCategory::Unknown;
    bool isActive = false;

    std::string title;
    std::string artist;
    std::string combinedStatus;
  };

  class NowPlayingViewModel final
  {
  public:
    NowPlayingViewModel(rt::PlaybackService& playback,
                        i18n::MessageCatalog textCatalog,
                        std::function<void(NowPlayingViewState const&)> onRender);

    NowPlayingViewModel(NowPlayingViewModel const&) = delete;
    NowPlayingViewModel& operator=(NowPlayingViewModel const&) = delete;
    NowPlayingViewModel(NowPlayingViewModel&&) = delete;
    NowPlayingViewModel& operator=(NowPlayingViewModel&&) = delete;

    ~NowPlayingViewModel() = default;

    NowPlayingActionCommand resolveAction(NowPlayingFieldAction action, rt::TrackField field) const;

    static std::string fieldText(NowPlayingViewState const& view, rt::TrackField field);

  private:
    void refresh();
    void handleSnapshot(rt::PlaybackSnapshot const& snapshot);
    void render(rt::PlaybackTransportSnapshot const& state);

    rt::PlaybackService& _playback;
    std::function<void(NowPlayingViewState const&)> _onRender;
    i18n::MessageCatalog _textCatalog;
    rt::NowPlayingInfo _lastNowPlaying{};
    rt::OutputState _lastOutput{};
    audio::QualityResult _lastQuality{};
    bool _lastReady = false;

    async::Subscription _snapshotSub;
  };
} // namespace ao::uimodel
