// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/async/Subscription.h>
#include <ao/audio/Transport.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <numbers>

namespace ao::audio
{
  struct QualityResult;
}

namespace ao::rt
{
  class PlaybackService;
  struct PlaybackSnapshot;
  struct PlaybackTransportSnapshot;
}

namespace ao::uimodel
{
  enum class SoulAura : std::uint8_t
  {
    Dormant,
    Veiled,
    Radiant,
    Flowing,
    Turbulent,
    Burning,
  };

  enum class AobusSoulMotionMode : std::uint8_t
  {
    Dormant,
    Animating,
    Frozen,
  };

  struct AobusSoulRgb final
  {
    std::uint8_t red = 0;
    std::uint8_t green = 0;
    std::uint8_t blue = 0;

    friend bool operator==(AobusSoulRgb const&, AobusSoulRgb const&) = default;
  };

  struct AobusSoulGradientColors final
  {
    AobusSoulRgb core{};
    AobusSoulRgb body{};

    friend bool operator==(AobusSoulGradientColors const&, AobusSoulGradientColors const&) = default;
  };

  struct AobusSoulMotionFrame final
  {
    double breath = 0.0;
    double rotationRadians = 0.0;
    double rotationDegrees = 0.0;
    double luminance = 1.0;
    double hueShiftDegrees = 0.0;

    friend bool operator==(AobusSoulMotionFrame const&, AobusSoulMotionFrame const&) = default;
  };

  struct AobusSoulVisualFrame final
  {
    AobusSoulMotionFrame motion{};
    AobusSoulGradientColors gradientColors{};

    friend bool operator==(AobusSoulVisualFrame const&, AobusSoulVisualFrame const&) = default;
  };

  struct AobusSoulGeometry final
  {
    double referenceHeight = 65.0;
    double radius = 30.0;
    double anchorStrokeWidth = 10.0;
    double baseStrokeWidth = 9.0;
    double innerGlyphRadius = 14.0;
    double innerGlyphBarOffset = 5.6;
    double innerGlyphBarHalfHeight = 9.8;
    double logoCenterOffset = 43.5;

    friend bool operator==(AobusSoulGeometry const&, AobusSoulGeometry const&) = default;
  };

  inline constexpr double kAobusSoulGoldenRatio = std::numbers::phi;
  inline constexpr auto kAobusSoulBreathingPeriod = std::chrono::duration<double>{5.119};
  inline constexpr auto kAobusSoulRotationPeriod =
    std::chrono::duration<double>{kAobusSoulBreathingPeriod.count() * kAobusSoulGoldenRatio};
  inline constexpr auto kAobusSoulOpacityPeriod =
    std::chrono::duration<double>{kAobusSoulRotationPeriod.count() * kAobusSoulGoldenRatio};
  inline constexpr auto kAobusSoulHuePeriod =
    std::chrono::duration<double>{kAobusSoulOpacityPeriod.count() * kAobusSoulGoldenRatio};
  inline constexpr double kAobusSoulOpacityFloor = 0.618;
  inline constexpr double kAobusSoulOpacityBase = (1.0 + kAobusSoulOpacityFloor) / 2.0;
  inline constexpr double kAobusSoulOpacityVariance = (1.0 - kAobusSoulOpacityFloor) / 2.0;
  inline constexpr double kAobusSoulCoreGradientStop = 0.382;
  inline constexpr double kAobusSoulMaxHueShiftDegrees = 10.0;
  // Resume ramps motion up and pause coasts it to rest over this span; aura
  // changes cross-fade over the same span.
  inline constexpr auto kAobusSoulTransitionDuration = std::chrono::duration<double>{1.0 / kAobusSoulGoldenRatio};
  inline constexpr auto kAobusSoulGeometry = AobusSoulGeometry{};

  inline constexpr auto kAobusSoulUiCyan = AobusSoulRgb{.red = 0x00, .green = 0xE5, .blue = 0xFF};
  inline constexpr auto kAobusSoulAnchorAmber = AobusSoulRgb{.red = 0xF9, .green = 0x73, .blue = 0x16};
  inline constexpr auto kAobusSoulRadiant = AobusSoulRgb{.red = 0xA8, .green = 0x55, .blue = 0xF7};
  inline constexpr auto kAobusSoulFlowing = AobusSoulRgb{.red = 0x10, .green = 0xB9, .blue = 0x81};
  inline constexpr auto kAobusSoulTurbulent = AobusSoulRgb{.red = 0xF5, .green = 0x9E, .blue = 0x0B};
  inline constexpr auto kAobusSoulBurning = AobusSoulRgb{.red = 0xEF, .green = 0x44, .blue = 0x44};
  inline constexpr auto kAobusSoulVeiled = AobusSoulRgb{.red = 0x6B, .green = 0x72, .blue = 0x80};

  struct AobusSoulViewState final
  {
    SoulAura aura = SoulAura::Dormant;
    AobusSoulMotionMode motionMode = AobusSoulMotionMode::Dormant;

    bool operator==(AobusSoulViewState const&) const = default;
  };

  SoulAura resolveSoulAura(audio::Transport transport, bool ready, audio::QualityResult const& signal) noexcept;
  AobusSoulRgb aobusSoulAuraRgb(SoulAura aura) noexcept;
  AobusSoulRgb aobusSoulMixRgb(AobusSoulRgb from, AobusSoulRgb to, double fraction) noexcept;
  AobusSoulRgb aobusSoulScaleRgb(AobusSoulRgb color, double factor) noexcept;
  AobusSoulMotionFrame aobusSoulMotionAt(std::chrono::duration<double> elapsed) noexcept;
  AobusSoulVisualFrame aobusSoulVisualFrame(AobusSoulRgb aura, AobusSoulMotionFrame const& motion) noexcept;
  AobusSoulMotionMode aobusSoulMotionMode(audio::Transport transport) noexcept;

  class AobusSoulAnimationState final
  {
  public:
    void setMotionMode(AobusSoulMotionMode motionMode) noexcept;
    // The first aura is adopted as-is; later changes cross-fade from the aura
    // currently shown.
    void setAura(AobusSoulRgb aura) noexcept;
    void advance(std::chrono::duration<double> delta) noexcept;
    // Completes pending speed and aura transitions without moving the sample,
    // for adapters that stop supplying frames.
    void settle() noexcept;

    AobusSoulMotionMode motionMode() const noexcept;
    // True while motion runs or a speed or aura transition is still settling.
    bool needsFrames() const noexcept;
    std::chrono::duration<double> elapsed() const noexcept;
    AobusSoulMotionFrame const& motionFrame() const noexcept;
    AobusSoulVisualFrame visualFrame() const noexcept;

  private:
    AobusSoulRgb currentAura() const noexcept;

    AobusSoulMotionMode _motionMode = AobusSoulMotionMode::Dormant;
    std::chrono::duration<double> _elapsed{};
    AobusSoulMotionFrame _motionFrame{};
    double _vitality = 0.0;
    AobusSoulRgb _auraFrom = kAobusSoulUiCyan;
    AobusSoulRgb _auraTo = kAobusSoulUiCyan;
    double _auraProgress = 1.0;
    bool _hasAura = false;
  };

  class AobusSoulViewModel final
  {
  public:
    AobusSoulViewModel(rt::PlaybackService& playback, std::function<void(AobusSoulViewState const&)> onRender);

    AobusSoulViewModel(AobusSoulViewModel const&) = delete;
    AobusSoulViewModel& operator=(AobusSoulViewModel const&) = delete;
    AobusSoulViewModel(AobusSoulViewModel&&) = delete;
    AobusSoulViewModel& operator=(AobusSoulViewModel&&) = delete;

    ~AobusSoulViewModel() = default;

  private:
    void refresh();
    void handleSnapshot(rt::PlaybackSnapshot const& snapshot);
    void render(rt::PlaybackTransportSnapshot const& state);

    rt::PlaybackService& _playback;
    std::function<void(AobusSoulViewState const&)> _onRender;
    AobusSoulViewState _lastView{};
    bool _hasLastView = false;

    async::Subscription _snapshotSub;
  };
} // namespace ao::uimodel
