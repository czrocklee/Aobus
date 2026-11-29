// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "backend/AlsaExclusiveBackend.h"

#include "backend/detail/AlsaChannelMap.h"
#include "backend/detail/AlsaDeviceDiscovery.h"
#include "backend/detail/AlsaGraphRegistry.h"
#include "backend/detail/AlsaMixerSession.h"
#include "backend/detail/AlsaModeSelector.h"
#include "backend/detail/AlsaPcmError.h"
#include "backend/detail/AlsaPcmFormat.h"
#include "backend/detail/AlsaPcmLookup.h"
#include "backend/detail/AlsaPcmVolume.h"
#include "backend/detail/AlsaPrewarmCache.h"
#include "backend/detail/AudioBackendRenderProgress.h"
#include "backend/detail/SpeakerSet.h"
#include "detail/DecoderOutput.h"
#include "detail/OpenedModeValidation.h"
#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/OpenedPcmMode.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/Property.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/utility/ThreadName.h>

#include <cerrno>

extern "C"
{
#include <alsa/asoundlib.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::audio::backend
{
  constexpr auto kAlsaWaitTimeout = std::chrono::milliseconds{500};
  constexpr auto kPollRetryDelay = std::chrono::milliseconds{10};
  constexpr std::size_t kDefaultPeriodSize = 1024;

  namespace
  {
    bool isTransientPcmStatus(std::int32_t status) noexcept
    {
      return status == -EAGAIN || status == -EINTR;
    }

    bool needsPcmRecovery(std::int32_t status) noexcept
    {
      return status == -EPIPE || status == -ESTRPIPE;
    }

    std::int32_t retryPcmControl(::snd_pcm_t* pcm,
                                 std::int32_t (*operation)(::snd_pcm_t*),
                                 std::stop_token const& stopToken)
    {
      while (!stopToken.stop_requested())
      {
        if (auto const status = operation(pcm); !isTransientPcmStatus(status))
        {
          return status;
        }

        std::this_thread::sleep_for(kPollRetryDelay);
      }

      return -EINTR;
    }

    std::optional<PcmFormat> readCurrentHwFormat(::snd_pcm_t* const pcm)
    {
      ::snd_pcm_hw_params_t* params = nullptr;
      snd_pcm_hw_params_alloca(&params);

      if (::snd_pcm_hw_params_current(pcm, params) < 0)
      {
        return std::nullopt;
      }

      auto alsaFormat = SND_PCM_FORMAT_UNKNOWN;

      if (::snd_pcm_hw_params_get_format(params, &alsaFormat) < 0)
      {
        return std::nullopt;
      }

      auto optEncoding = detail::sampleEncodingFromAlsaFormat(alsaFormat);

      if (!optEncoding)
      {
        return std::nullopt;
      }

      unsigned int rate = 0;
      unsigned int channels = 0;

      if (::snd_pcm_hw_params_get_rate(params, &rate, nullptr) < 0 ||
          ::snd_pcm_hw_params_get_channels(params, &channels) < 0 ||
          channels > std::numeric_limits<std::uint8_t>::max())
      {
        return std::nullopt;
      }

      return PcmFormat{.sampleRate = rate, .channels = static_cast<std::uint8_t>(channels), .encoding = *optEncoding};
    }

    std::optional<std::string> readPcmAddress(::snd_pcm_t* pcm)
    {
      ::snd_pcm_info_t* info = nullptr;
      snd_pcm_info_alloca(&info);

      if (::snd_pcm_info(pcm, info) < 0 || ::snd_pcm_info_get_card(info) < 0 ||
          ::snd_pcm_info_get_stream(info) != SND_PCM_STREAM_PLAYBACK)
      {
        return std::nullopt;
      }

      return std::format("hw:{},{}", ::snd_pcm_info_get_card(info), ::snd_pcm_info_get_device(info));
    }

    std::unexpected<BackendOpenFailure> changedEndpoint()
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::DeviceNotFound, "ALSA playback endpoint changed during open").error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    bool isConfiguredFormat(PcmFormat const& format) noexcept
    {
      return format.sampleRate != 0U && format.channels != 0U && format.encoding != SampleEncoding::Unknown;
    }
  } // namespace

  struct AlsaExclusiveBackend::Impl final
  {
    struct AlsaPcmDeleter final
    {
      void operator()(::snd_pcm_t* handle) const noexcept
      {
        if (handle != nullptr)
        {
          ::snd_pcm_close(handle);
        }
      }
    };

    using AlsaPcmPtr = std::unique_ptr<::snd_pcm_t, AlsaPcmDeleter>;

    DeviceId deviceId;
    std::string openedDisplayName;
    detail::AlsaPcmLookup resolvePcm;

    // Single authority for the configured mode. Engine's open() result, the
    // playback loop, the prewarm cache, and both graph nodes read this one
    // value, so the endpoint Engine validated cannot diverge from the endpoint
    // the quality panel shows.
    std::optional<OpenedPcmMode> optOpenedMode;

    detail::AlsaPrewarmCache prewarmCache;
    // Immutable while the playback worker is live; stop/join precedes reset.
    detail::AlsaChannelMap channelMap;
    RenderTarget* renderTarget = nullptr;

    AlsaPcmPtr pcmPtr;
    std::jthread thread;
    std::atomic<bool> paused{false};
    mutable std::atomic<bool> fatalStreamError{false};
    bool canPause = false;

    std::unique_ptr<detail::AlsaMixerSession> mixerPtr;

    detail::AlsaGraphPublisher graphPublisher;

    explicit Impl(DeviceId selectedId,
                  detail::AlsaGraphPublisher publisher,
                  std::unique_ptr<detail::AlsaMixerSession> incomingMixerPtr,
                  detail::AlsaPcmLookup lookup)
      : deviceId{std::move(selectedId)}
      , resolvePcm{std::move(lookup)}
      , mixerPtr{std::move(incomingMixerPtr)}
      , graphPublisher{std::move(publisher)}
    {
      AO_EXPECTS(mixerPtr != nullptr && resolvePcm);
    }

    void playbackLoop(std::stop_token const& stopToken) const;
    void applyPauseState(bool wantPaused, std::stop_token const& stopToken) const;
    void handlePcmError(std::int32_t status, std::stop_token const& stopToken) const;
    void reportPcmFailure(std::int32_t status, std::string_view operation, std::stop_token const& stopToken) const;

    detail::AlsaMixerStateSnapshot observeAndPublishMixerState() const;
    void publishGraphState(detail::AlsaMixerStateSnapshot const& mixerState) const;
    void closeMixerAndClearGraph();

    Result<> setVolumeProperty(PropertyValue const& value) const;
    Result<> setMutedProperty(PropertyValue const& value) const;

    struct NegotiatedMode final
    {
      OpenedPcmMode mode;
      detail::AlsaChannelMap channelMap;
      ::snd_pcm_uframes_t periodSize = 0;
    };

    std::expected<NegotiatedMode, BackendOpenFailure> negotiateHwParams(::snd_pcm_t* pcm,
                                                                        SignalFormat const& sourceFormat,
                                                                        std::string_view address);
    Result<> configureSwParams(::snd_pcm_t* pcm, ::snd_pcm_uframes_t periodSize);

    bool tryWaitForFrames(::snd_pcm_uframes_t bufferSize,
                          ::snd_pcm_uframes_t periodSize,
                          std::stop_token const& stopToken) const;
    void commitFrames(::snd_pcm_uframes_t offset,
                      ::snd_pcm_uframes_t framesRead,
                      RenderPcmResult const& renderRes,
                      std::stop_token const& stopToken) const;
  };

  void AlsaExclusiveBackend::Impl::playbackLoop(std::stop_token const& stopToken) const
  {
    ::snd_pcm_uframes_t periodSize = 0;
    ::snd_pcm_uframes_t bufferSize = 0;
    ::snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);

    if (::snd_pcm_hw_params_current(pcmPtr.get(), params) == 0)
    {
      ::snd_pcm_hw_params_get_period_size(params, &periodSize, nullptr);
      ::snd_pcm_hw_params_get_buffer_size(params, &bufferSize);
    }

    if (periodSize == 0)
    {
      periodSize = kDefaultPeriodSize;
    }

    bufferSize = std::max(bufferSize, periodSize);

    AO_INVARIANT(optOpenedMode);
    auto const clientFormat = optOpenedMode->clientFormat;
    std::size_t const bytesPerFrame = frameBytes(clientFormat);
    // Provision once before the first render, bounded by the actual channel
    // count representation and the widest supported sample container.
    auto permutationScratch = std::array<std::byte, detail::kAlsaPermutationScratchBytes>{};

    // The worker gates rendering even when a PREPARED device is paused logically.
    bool pauseApplied = false;

    while (!stopToken.stop_requested() && !fatalStreamError.load(std::memory_order_relaxed))
    {
      if (bool const wantPaused = paused.load(std::memory_order_relaxed); wantPaused != pauseApplied)
      {
        pauseApplied = wantPaused;
        applyPauseState(wantPaused, stopToken);
        continue; // Recheck stop and terminal failure before admitting another render.
      }

      if (pauseApplied)
      {
        std::this_thread::sleep_for(kPollRetryDelay);
        continue;
      }

      if (!tryWaitForFrames(bufferSize, periodSize, stopToken))
      {
        continue;
      }

      ::snd_pcm_uframes_t frames = periodSize;
      ::snd_pcm_uframes_t offset = 0;
      ::snd_pcm_channel_area_t const* areas = nullptr;

      if (auto const err = ::snd_pcm_mmap_begin(pcmPtr.get(), &areas, &offset, &frames); err < 0)
      {
        handlePcmError(err, stopToken);
        continue;
      }

      if (areas == nullptr || areas[0].addr == nullptr)
      {
        continue;
      }

      // Rendering and the private permutation require tightly interleaved
      // whole frames, not merely an MMAP_INTERLEAVED access declaration.
      bool hasInterleavedGeometry = areas[0].step == bytesPerFrame * 8U && areas[0].first % 8U == 0U;

      for (std::size_t slot = 0; slot < clientFormat.channels; ++slot)
      {
        hasInterleavedGeometry =
          hasInterleavedGeometry && areas[slot].addr == areas[0].addr && areas[slot].step == areas[0].step &&
          areas[slot].first == areas[0].first + (slot * bytesPerSample(clientFormat.encoding) * 8U);
      }

      if (!hasInterleavedGeometry)
      {
        std::ignore = ::snd_pcm_mmap_commit(pcmPtr.get(), offset, 0);
        fatalStreamError.store(true, std::memory_order_relaxed);
        renderTarget->handleBackendError("ALSA returned incompatible interleaved byte geometry");
        break;
      }

      // Use the ALSA areas formula for the first whole frame.
      auto* const dst = static_cast<std::byte*>(areas[0].addr) + ((areas[0].first + (offset * areas[0].step)) / 8);
      auto const bytesToRead = static_cast<std::size_t>(frames) * bytesPerFrame;

      auto const renderRes = renderTarget->renderPcm({dst, bytesToRead});
      std::size_t const bytesRead = renderRes.bytesWritten;

      // Per the RenderTarget contract renderPcm returns whole frames; commit only
      // the whole-frame portion defensively. A partial frame must never be
      // committed (it would desync channel alignment) nor gain-scaled.
      auto const framesRead = static_cast<::snd_pcm_uframes_t>(bytesRead / bytesPerFrame);

      if (framesRead > 0)
      {
        auto const committedBytes = static_cast<std::size_t>(framesRead) * bytesPerFrame;

        detail::applyAlsaChannelPermutation({dst, committedBytes}, channelMap, permutationScratch);
        detail::applyAlsaSoftwareGain({dst, committedBytes}, clientFormat.encoding, mixerPtr->renderGain());

        commitFrames(offset, framesRead, renderRes, stopToken);
      }
      else
      {
        ::snd_pcm_mmap_commit(pcmPtr.get(), offset, 0); // Release back to ALSA

        if (renderRes.drained)
        {
          ::snd_pcm_drain(pcmPtr.get());
          renderTarget->handleDrainComplete();
          break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds{1});
      }
    }
  }

  void AlsaExclusiveBackend::Impl::applyPauseState(bool wantPaused, std::stop_token const& stopToken) const
  {
    // Check on both edges: a PREPARED stream hasn't started and needs no
    // native unpause or re-prepare, which would discard its queued frames.
    if (canPause && ::snd_pcm_state(pcmPtr.get()) == SND_PCM_STATE_PREPARED)
    {
      return;
    }

    if (wantPaused)
    {
      if (canPause)
      {
        ::snd_pcm_pause(pcmPtr.get(), 1);
      }
      else
      {
        ::snd_pcm_drop(pcmPtr.get());
      }
    }
    else if (!canPause || ::snd_pcm_pause(pcmPtr.get(), 0) < 0)
    {
      if (auto const status = retryPcmControl(pcmPtr.get(), ::snd_pcm_prepare, stopToken); status < 0)
      {
        reportPcmFailure(status, "prepare", stopToken);
      }
    }
  }

  void AlsaExclusiveBackend::Impl::commitFrames(::snd_pcm_uframes_t offset,
                                                ::snd_pcm_uframes_t framesRead,
                                                RenderPcmResult const& renderRes,
                                                std::stop_token const& stopToken) const
  {
    auto const committed = ::snd_pcm_mmap_commit(pcmPtr.get(), offset, framesRead);

    if (committed < 0)
    {
      if (auto const status = static_cast<std::int32_t>(committed); needsPcmRecovery(status))
      {
        handlePcmError(status, stopToken);
      }
      else
      {
        // renderPcm consumed this input. Even EINTR/EAGAIN doesn't give us
        // a fresh mapping or a way to replay the same frames.
        reportPcmFailure(status, "mmap commit", stopToken);
      }

      return;
    }

    auto const committedPositionFrames = detail::committedPositionFrames(
      static_cast<std::uint64_t>(committed), renderRes.positionFrameOffset, renderRes.positionFrames);
    renderTarget->handlePositionAdvanced(static_cast<std::uint32_t>(committedPositionFrames));
  }

  bool AlsaExclusiveBackend::Impl::tryWaitForFrames(::snd_pcm_uframes_t bufferSize,
                                                    ::snd_pcm_uframes_t periodSize,
                                                    std::stop_token const& stopToken) const
  {
    auto const avail = ::snd_pcm_avail_update(pcmPtr.get());

    if (avail < 0)
    {
      handlePcmError(static_cast<std::int32_t>(avail), stopToken);
      return false;
    }

    auto const state = ::snd_pcm_state(pcmPtr.get());

    // A nonnegative availability snapshot alone doesn't prove the PCM is usable.
    switch (state)
    {
      case SND_PCM_STATE_XRUN: handlePcmError(-EPIPE, stopToken); return false;
      case SND_PCM_STATE_SUSPENDED: handlePcmError(-ESTRPIPE, stopToken); return false;
      case SND_PCM_STATE_DISCONNECTED: handlePcmError(-ENODEV, stopToken); return false;
      default: break;
    }

    auto const availableFrames = static_cast<::snd_pcm_uframes_t>(avail);

    // Resume can restore a full PREPARED buffer. Start before waiting for
    // writable space: until the queued frames play, there may be none.
    if (state == SND_PCM_STATE_PREPARED && bufferSize - std::min(bufferSize, availableFrames) >= periodSize)
    {
      if (auto const status = retryPcmControl(pcmPtr.get(), ::snd_pcm_start, stopToken); status < 0)
      {
        handlePcmError(status, stopToken);
      }

      return false; // Recheck availability and state after the transition.
    }

    if (availableFrames < periodSize)
    {
      // Only block on the pollfd while running; a PREPARED PCM may never signal.
      if (state == SND_PCM_STATE_RUNNING)
      {
        if (auto const status = ::snd_pcm_wait(pcmPtr.get(), static_cast<std::int32_t>(kAlsaWaitTimeout.count()));
            status < 0)
        {
          handlePcmError(status, stopToken);
        }
      }
      else
      {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
      }

      return false;
    }

    return true;
  }

  void AlsaExclusiveBackend::Impl::handlePcmError(std::int32_t status, std::stop_token const& stopToken) const
  {
    if (stopToken.stop_requested())
    {
      return;
    }

    if (isTransientPcmStatus(status))
    {
      std::this_thread::sleep_for(kPollRetryDelay);
      return;
    }

    if (!needsPcmRecovery(status))
    {
      reportPcmFailure(status, "playback", stopToken);
      return;
    }

    // An underrun or a device that cannot resume needs a fresh buffer.
    if (status == -EPIPE || retryPcmControl(pcmPtr.get(), ::snd_pcm_resume, stopToken) < 0)
    {
      if (status == -EPIPE)
      {
        renderTarget->handleUnderrun();
      }

      if (auto const prepareStatus = retryPcmControl(pcmPtr.get(), ::snd_pcm_prepare, stopToken); prepareStatus < 0)
      {
        reportPcmFailure(prepareStatus, "prepare", stopToken);
        return;
      }
    }

    // A successful recovery call need not mean the next PCM operation can
    // make progress. Pace repeated suspend or underrun notifications.
    std::this_thread::sleep_for(std::chrono::milliseconds{1});
  }

  void AlsaExclusiveBackend::Impl::reportPcmFailure(std::int32_t status,
                                                    std::string_view operation,
                                                    std::stop_token const& stopToken) const
  {
    if (!stopToken.stop_requested())
    {
      fatalStreamError.store(true, std::memory_order_relaxed);

      if (status == -ENODEV || ::snd_pcm_state(pcmPtr.get()) == SND_PCM_STATE_DISCONNECTED)
      {
        renderTarget->handleBackendError("ALSA playback device disconnected");
      }
      else
      {
        renderTarget->handleBackendError(std::format("ALSA {} failed: {}", operation, ::snd_strerror(status)));
      }
    }
  }

  detail::AlsaMixerStateSnapshot AlsaExclusiveBackend::Impl::observeAndPublishMixerState() const
  {
    auto const mixerState = mixerPtr->stateSnapshot();

    if (mixerState.volumeMode != detail::AlsaVolumeControlMode::Unavailable)
    {
      publishGraphState(mixerState);
    }

    return mixerState;
  }

  void AlsaExclusiveBackend::Impl::publishGraphState(detail::AlsaMixerStateSnapshot const& mixerState) const
  {
    auto optMode = std::optional<OpenedPcmMode>{};

    if (pcmPtr && optOpenedMode && isConfiguredFormat(optOpenedMode->clientFormat))
    {
      optMode = optOpenedMode;
    }

    graphPublisher.publish({.routeAnchor = deviceId.raw(),
                            .displayName = openedDisplayName,
                            .optMode = optMode,
                            .volume = mixerState.volume,
                            .muted = mixerState.effectiveMuted,
                            .volumeMode = mixerState.volumeMode});
  }

  void AlsaExclusiveBackend::Impl::closeMixerAndClearGraph()
  {
    mixerPtr->close();
    pcmPtr.reset();
    renderTarget = nullptr;
    optOpenedMode.reset();
    channelMap = detail::AlsaChannelMap{};
    openedDisplayName.clear();
    graphPublisher.clear(deviceId.raw());
  }

  Result<> AlsaExclusiveBackend::Impl::setVolumeProperty(PropertyValue const& value) const
  {
    auto res = mixerPtr->setVolume(std::get<float>(value));

    if (!res && res.error().code == Error::Code::InvalidInput)
    {
      return res;
    }

    publishGraphState(mixerPtr->stateSnapshot());
    return res;
  }

  Result<> AlsaExclusiveBackend::Impl::setMutedProperty(PropertyValue const& value) const
  {
    auto const mixerState = mixerPtr->setMuted(std::get<bool>(value));
    publishGraphState(mixerState);
    return {};
  }

  std::expected<AlsaExclusiveBackend::Impl::NegotiatedMode, BackendOpenFailure>
  AlsaExclusiveBackend::Impl::negotiateHwParams(::snd_pcm_t* pcm,
                                                SignalFormat const& sourceFormat,
                                                std::string_view address)
  {
    ::snd_pcm_hw_params_t* base = nullptr;
    snd_pcm_hw_params_alloca(&base); // macro

    if (::snd_pcm_hw_params_any(pcm, base) < 0)
    {
      return std::unexpected{
        BackendOpenFailure{.error = makeError(Error::Code::InitFailed, "Failed to init ALSA hw params").error(),
                           .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    if (::snd_pcm_hw_params_set_access(pcm, base, SND_PCM_ACCESS_MMAP_INTERLEAVED) < 0)
    {
      return std::unexpected{
        BackendOpenFailure{.error = makeError(Error::Code::FormatRejected, "No MMAP interleaved support").error(),
                           .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    // Exact rate, never rate_near: the admissible format set is a joint
    // constraint, so the mask below is only meaningful once the rate this track
    // actually needs is pinned. It also fails here, with a rate diagnosis,
    // instead of surfacing later as a misleading format rejection.
    // ALSA reports an empty exact constraint intersection as -EINVAL. Other
    // failures of these operations do not establish a track incompatibility.
    if (auto const status = ::snd_pcm_hw_params_set_rate(pcm, base, sourceFormat.sampleRate, 0); status < 0)
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::FormatRejected,
                           std::format("ALSA device '{}' does not support {} Hz and Aobus has no resampler",
                                       address,
                                       sourceFormat.sampleRate))
                   .error(),
        .cause = detail::alsaHwConstraintFailureCause(status)}};
    }

    if (auto const status = ::snd_pcm_hw_params_set_channels(pcm, base, sourceFormat.channels); status < 0)
    {
      return std::unexpected{BackendOpenFailure{
        .error =
          makeError(Error::Code::FormatRejected,
                    std::format("ALSA device '{}' does not support {} channels and Aobus has no channel remapper",
                                address,
                                static_cast<std::uint32_t>(sourceFormat.channels)))
            .error(),
        .cause = detail::alsaHwConstraintFailureCause(status)}};
    }

    ::snd_pcm_format_mask_t* mask = nullptr;
    snd_pcm_format_mask_alloca(&mask); // macro
    ::snd_pcm_hw_params_get_format_mask(base, mask);

    // Snapshot what this handle still admits at this rate and channel count.
    // Constraining a params copy is what makes the driver report significant
    // bits, so a 32-bit container in front of a 24-bit converter is visible
    // before anything is committed.
    auto evidence = std::vector<detail::AlsaModeEvidence>{};

    // One reusable scratch block: snd_pcm_hw_params_alloca lives until this
    // function returns, so allocating per iteration would grow the stack.
    ::snd_pcm_hw_params_t* trial = nullptr;
    snd_pcm_hw_params_alloca(&trial); // macro

    for (auto const encoding : detail::kAlsaCandidateEncodings)
    {
      auto const optAlsaFormat = detail::alsaFormatFromSampleEncoding(encoding);

      if (!optAlsaFormat || ::snd_pcm_format_mask_test(mask, *optAlsaFormat) == 0)
      {
        continue;
      }

      ::snd_pcm_hw_params_copy(trial, base);

      if (auto const status = ::snd_pcm_hw_params_set_format(pcm, trial, *optAlsaFormat); status < 0)
      {
        // Only an exact-constraint rejection skips this candidate; any other
        // native failure aborts the walk as an output failure.
        if (detail::alsaHwConstraintFailureCause(status) == BackendOpenFailure::Cause::TrackRouteIncompatible)
        {
          continue;
        }

        return std::unexpected{BackendOpenFailure{.error = makeError(Error::Code::InitFailed,
                                                                     std::format("Failed to probe ALSA {} format: {}",
                                                                                 sampleEncodingName(encoding),
                                                                                 ::snd_strerror(status)))
                                                             .error(),
                                                  .cause = BackendOpenFailure::Cause::OutputFailure}};
      }

      auto const sbits = ::snd_pcm_hw_params_get_sbits(trial);
      evidence.push_back({.encoding = encoding,
                          .optSignificantBits = sbits > 0
                                                  ? std::optional<std::uint8_t>{static_cast<std::uint8_t>(std::min(
                                                      sbits, static_cast<std::int32_t>(encodingNominalBits(encoding))))}
                                                  : std::nullopt});
    }

    auto const selectedRes = detail::selectAlsaMode(sourceFormat, evidence);

    if (!selectedRes)
    {
      return std::unexpected{selectedRes.error()};
    }

    auto const clientFormat = pcmFormat(sourceFormat, selectedRes->encoding);
    auto const optAlsaFormat = detail::alsaFormatFromSampleEncoding(selectedRes->encoding);
    AO_INVARIANT(optAlsaFormat);

    ::snd_pcm_hw_params_t* applied = nullptr;
    snd_pcm_hw_params_alloca(&applied); // macro
    ::snd_pcm_hw_params_copy(applied, base);

    if (::snd_pcm_hw_params_set_format(pcm, applied, *optAlsaFormat) < 0)
    {
      return std::unexpected{BackendOpenFailure{
        .error =
          makeError(Error::Code::InitFailed,
                    std::format("ALSA rejected {} after admitting it", sampleEncodingName(selectedRes->encoding)))
            .error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    std::uint32_t periods = 4;
    ::snd_pcm_hw_params_set_periods_near(pcm, applied, &periods, nullptr);

    auto periodSize = static_cast<::snd_pcm_uframes_t>(kDefaultPeriodSize);
    ::snd_pcm_hw_params_set_period_size_near(pcm, applied, &periodSize, nullptr);

    if (::snd_pcm_hw_params(pcm, applied) < 0)
    {
      return std::unexpected{
        BackendOpenFailure{.error = makeError(Error::Code::InitFailed, "Failed to apply hw params").error(),
                           .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    auto const optCurrentFormat = readCurrentHwFormat(pcm);

    if (!optCurrentFormat)
    {
      return std::unexpected{
        BackendOpenFailure{.error = makeError(Error::Code::InitFailed, "Failed to read ALSA current hw params").error(),
                           .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    canPause = (::snd_pcm_hw_params_can_pause(applied) == 1);

    // Native storage readback has no speaker identity. Compare only the
    // applied byte/rate geometry here; channel-map observation follows below.
    if (clientFormat.sampleRate != optCurrentFormat->sampleRate ||
        clientFormat.channels != optCurrentFormat->channels || clientFormat.encoding != optCurrentFormat->encoding)
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::FormatRejected, "ALSA applied a different PCM mode than requested").error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    // Take the endpoint width from the configuration that was actually
    // applied. The selector read the same value from a trial copy, but only
    // this one describes the stream that is about to run.
    auto const appliedSbits = ::snd_pcm_hw_params_get_sbits(applied);

    if (appliedSbits <= 0)
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::FormatRejected, "ALSA could not confirm significant bits for the applied mode")
                   .error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    auto const endpointBits = static_cast<std::uint8_t>(
      std::min(appliedSbits, static_cast<std::int32_t>(encodingNominalBits(selectedRes->encoding))));

    // Admission already confirmed sufficient trial precision, so a narrower
    // applied read-back here is a post-admission inconsistency and stays
    // OutputFailure; it is not ordinary source incompatibility.
    if (endpointBits < sourceFormat.precisionBits)
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::FormatRejected,
                           std::format("ALSA endpoint resolves {} bits but the track requires {} bits",
                                       static_cast<std::uint32_t>(endpointBits),
                                       static_cast<std::uint32_t>(sourceFormat.precisionBits)))
                   .error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    // The local handle has not escaped open or started a worker. Map NULLs
    // cannot conceal storage/precision faults: those have already returned.
    auto channelMapRes =
      detail::prepareAlsaChannelMap(clientFormat, [pcm] { return detail::readAlsaChannelMaps(pcm); });

    if (!channelMapRes)
    {
      return std::unexpected{channelMapRes.error()};
    }

    auto const endpointSignal = SignalFormat{
      .sampleRate = clientFormat.sampleRate,
      .channels = clientFormat.channels,
      .precisionBits = endpointBits,
      .sampleKind = isFloatEncoding(selectedRes->encoding) ? SampleKind::FloatingPoint : SampleKind::Integer,
      .speakerMask = channelMapRes->delivery.nativeSpeakerMask};

    return NegotiatedMode{.mode = OpenedPcmMode{.clientFormat = clientFormat,
                                                .optEndpoint = ConfirmedEndpoint{.signalFormat = endpointSignal},
                                                .channelDelivery = channelMapRes->delivery},
                          .channelMap = std::move(*channelMapRes),
                          .periodSize = periodSize};
  }

  Result<> AlsaExclusiveBackend::Impl::configureSwParams(::snd_pcm_t* pcm, ::snd_pcm_uframes_t periodSize)
  {
    ::snd_pcm_sw_params_t* swParams = nullptr;
    snd_pcm_sw_params_alloca(&swParams);

    if (::snd_pcm_sw_params_current(pcm, swParams) < 0)
    {
      return makeError(Error::Code::InitFailed, "Failed to get sw params");
    }

    ::snd_pcm_sw_params_set_start_threshold(pcm, swParams, periodSize);
    ::snd_pcm_sw_params_set_avail_min(pcm, swParams, periodSize);

    if (::snd_pcm_sw_params(pcm, swParams) < 0)
    {
      return makeError(Error::Code::InitFailed, "Failed to apply sw params");
    }

    return {};
  }

  AlsaExclusiveBackend::AlsaExclusiveBackend(Device const& device, ProfileId const& profile)
    : AlsaExclusiveBackend{device, profile, detail::AlsaGraphPublisher{}}
  {
  }

  AlsaExclusiveBackend::AlsaExclusiveBackend(Device const& device,
                                             ProfileId const& profile,
                                             detail::AlsaGraphPublisher graphPublisher)
    : AlsaExclusiveBackend{device,
                           profile,
                           std::move(graphPublisher),
                           std::make_unique<detail::AlsaMixerSession>(detail::nativeAlsaMixerOpenFactory())}
  {
  }

  AlsaExclusiveBackend::AlsaExclusiveBackend(Device const& device,
                                             ProfileId const& profile,
                                             detail::AlsaGraphPublisher graphPublisher,
                                             std::unique_ptr<detail::AlsaMixerSession> mixerPtr)
    : AlsaExclusiveBackend{device,
                           profile,
                           std::move(graphPublisher),
                           std::move(mixerPtr),
                           [](DeviceId const& id) { return detail::resolveAlsaPlaybackDevice(id); }}
  {
  }

  AlsaExclusiveBackend::AlsaExclusiveBackend(Device const& device,
                                             ProfileId const& /*profile*/,
                                             detail::AlsaGraphPublisher graphPublisher,
                                             std::unique_ptr<detail::AlsaMixerSession> mixerPtr,
                                             detail::AlsaPcmLookup pcmLookup)
    : _implPtr{std::make_unique<Impl>(device.id, std::move(graphPublisher), std::move(mixerPtr), std::move(pcmLookup))}
  {
  }

  AlsaExclusiveBackend::~AlsaExclusiveBackend()
  {
    stop();
    close();
  }

  std::optional<PcmFormat> AlsaExclusiveBackend::prewarmFormatHint(SignalFormat const& sourceFormat) const noexcept
  {
    // A nonzero declaration that is not a complete per-channel speaker set
    // is deterministically unopenable here; withhold it before the cache and
    // base hints. An unidentified (zero) mask keeps those paths.
    if (!detail::hasSupportedSourceSpeakerSet(sourceFormat))
    {
      return std::nullopt;
    }

    // Cached keys passed open() admission; misses use the base source checks.
    if (auto optCached = _implPtr->prewarmCache.find(sourceFormat); optCached)
    {
      return optCached;
    }

    return Backend::prewarmFormatHint(sourceFormat);
  }

  bool AlsaExclusiveBackend::canReuseFormat(PcmFormat const& currentFormat, PcmFormat const& nextFormat) const noexcept
  {
    if (Backend::canReuseFormat(currentFormat, nextFormat))
    {
      return true;
    }

    if (!::ao::audio::detail::isStereoIdentityAlias(currentFormat, nextFormat) || !_implPtr->optOpenedMode ||
        _implPtr->fatalStreamError.load(std::memory_order_relaxed) ||
        !detail::supportsAlsaStereoIdentityReuse(_implPtr->channelMap))
    {
      return false;
    }

    // This map is immutable while the worker is live. Unlike an unidentified
    // stream, an identified stream could otherwise need permutation or reject
    // polarity flags. Only the actual canonical, unflagged map proves both.
    auto const& installedFormat = _implPtr->optOpenedMode->clientFormat;
    return isSamePcmMode(installedFormat, currentFormat) ||
           ::ao::audio::detail::isStereoIdentityAlias(installedFormat, currentFormat);
  }

  BackendOpenResult AlsaExclusiveBackend::open(SignalFormat const& sourceFormat, RenderTarget& target)
  {
    // Reject deterministic source refusals before this backend's own close().
    // Engine closes its previous playback before calling open().
    if (sourceFormat.sampleRate == 0U || sourceFormat.channels == 0U)
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::InvalidInput, "ALSA PCM formats require a sample rate and channels").error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    if (!::ao::audio::detail::preferredLosslessPcmEncoding(sourceFormat))
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::NotSupported, "No lossless PCM encoding is available for ALSA").error(),
        .cause = BackendOpenFailure::Cause::TrackRouteIncompatible}};
    }

    close();

    _implPtr->fatalStreamError.store(false, std::memory_order_relaxed);

    auto const optSelected = _implPtr->resolvePcm(_implPtr->deviceId);

    if (!optSelected)
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::DeviceNotFound, "Selected ALSA playback endpoint is unavailable").error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    ::snd_pcm_t* pcm = nullptr;
    auto const& address = optSelected->address;
    auto const openStatus = ::snd_pcm_open(&pcm, address.c_str(), SND_PCM_STREAM_PLAYBACK, 0);

    if (openStatus < 0)
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(detail::alsaPcmOpenErrorCode(openStatus),
                           std::format("Failed to open ALSA device '{}': {}", address, ::snd_strerror(openStatus)))
                   .error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    auto safePcmPtr = Impl::AlsaPcmPtr{pcm};

    if (::snd_pcm_type(safePcmPtr.get()) != SND_PCM_TYPE_HW)
    {
      return std::unexpected{BackendOpenFailure{
        .error = makeError(Error::Code::FormatRejected,
                           std::format("ALSA exclusive output requires a direct hardware PCM: {}", address))
                   .error(),
        .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    // The card number may have been recycled during open. Check fresh identity first,
    // then ask the live handle, before configuring hardware or attaching its mixer.
    auto optCurrent = _implPtr->resolvePcm(_implPtr->deviceId);
    auto const stillConnected = [&] { return readPcmAddress(safePcmPtr.get()) == address; };

    if (!optCurrent || optCurrent->address != address || !stillConnected())
    {
      return changedEndpoint();
    }

    auto negotiatedRes = _implPtr->negotiateHwParams(safePcmPtr.get(), sourceFormat, address);

    if (!negotiatedRes)
    {
      if (negotiatedRes.error().cause == BackendOpenFailure::Cause::TrackRouteIncompatible && !stillConnected())
      {
        return changedEndpoint();
      }

      return std::unexpected{negotiatedRes.error()};
    }

    if (auto const res = _implPtr->configureSwParams(safePcmPtr.get(), negotiatedRes->periodSize); !res)
    {
      return std::unexpected{
        BackendOpenFailure{.error = res.error(), .cause = BackendOpenFailure::Cause::OutputFailure}};
    }

    auto const optMixerState = _implPtr->mixerPtr->open(safePcmPtr.get(), stillConnected);

    if (!optMixerState)
    {
      return changedEndpoint();
    }

    _implPtr->openedDisplayName = std::move(optCurrent->displayName);
    _implPtr->channelMap = std::move(negotiatedRes->channelMap);
    _implPtr->optOpenedMode = negotiatedRes->mode;

    _implPtr->prewarmCache.store(sourceFormat, negotiatedRes->mode.clientFormat);
    _implPtr->renderTarget = &target;

    _implPtr->pcmPtr = std::move(safePcmPtr);

    _implPtr->publishGraphState(*optMixerState);

    target.handleRouteReady(_implPtr->deviceId.raw());

    return negotiatedRes->mode;
  }

  void AlsaExclusiveBackend::start()
  {
    if (!_implPtr->pcmPtr)
    {
      return;
    }

    if (!_implPtr->thread.joinable())
    {
      // Pause intent belongs to the previous run, not this new worker.
      _implPtr->paused.store(false, std::memory_order_relaxed);
      _implPtr->thread = std::jthread{[this](std::stop_token const& st)
                                      {
                                        setCurrentThreadName("AlsaPlayback");

                                        try
                                        {
                                          _implPtr->playbackLoop(st);
                                        }
                                        catch (...)
                                        {
                                          AO_FATAL_EXCEPTION(std::current_exception(), "ALSA playback thread");
                                        }
                                      }};
    }

    // The playback loop fills the mmap buffer to the configured start
    // threshold and starts the device there. snd_pcm_* is never touched here:
    // the loop owns the handle and snd_pcm_t is not thread-safe.
  }

  void AlsaExclusiveBackend::pause()
  {
    if (!_implPtr->pcmPtr)
    {
      return;
    }

    // Flip the intent only; the playback loop applies the device-side pause
    // (snd_pcm_pause / snd_pcm_drop) on its own thread to keep handle access
    // single-threaded.
    _implPtr->paused.store(true, std::memory_order_relaxed);
  }

  void AlsaExclusiveBackend::resume()
  {
    if (!_implPtr->pcmPtr)
    {
      return;
    }

    // Flip the intent only; the playback loop applies the device-side resume
    // (snd_pcm_pause release, or prepare + auto-start) on its own thread.
    _implPtr->paused.store(false, std::memory_order_relaxed);
  }

  void AlsaExclusiveBackend::flush()
  {
    // The playback loop owns snd_pcm_t while it is running. Reuse stop() as
    // the quiescent point before issuing flush-side state changes.
    stop();
  }

  void AlsaExclusiveBackend::stop()
  {
    _implPtr->thread.request_stop();

    if (_implPtr->thread.joinable() && std::this_thread::get_id() != _implPtr->thread.get_id())
    {
      _implPtr->thread.join();
    }

    if (_implPtr->pcmPtr)
    {
      ::snd_pcm_drop(_implPtr->pcmPtr.get());
      ::snd_pcm_prepare(_implPtr->pcmPtr.get());
    }
  }

  void AlsaExclusiveBackend::close()
  {
    stop();
    _implPtr->closeMixerAndClearGraph();

    // Stream state is cleared only after stop() joined the playback loop that
    // reads it. The prewarm cache deliberately survives: it describes the
    // device, not this stream, and dies with the backend when the selected
    // device changes.
  }

  Result<> AlsaExclusiveBackend::setProperty(PropertyId id, PropertyValue const& value)
  {
    if (id == PropertyId::Volume)
    {
      return _implPtr->setVolumeProperty(value);
    }

    if (id == PropertyId::Muted)
    {
      return _implPtr->setMutedProperty(value);
    }

    return makeError(Error::Code::NotSupported);
  }

  Result<PropertyValue> AlsaExclusiveBackend::property(PropertyId id) const
  {
    if (id == PropertyId::Volume)
    {
      auto const mixerState = _implPtr->observeAndPublishMixerState();
      return mixerState.volume;
    }

    if (id == PropertyId::Muted)
    {
      return _implPtr->mixerPtr->isApplicationMuted();
    }

    return makeError(Error::Code::NotSupported);
  }

  PropertyInfo AlsaExclusiveBackend::queryProperty(PropertyId id) const noexcept
  {
    if (id != PropertyId::Volume && id != PropertyId::Muted)
    {
      return {};
    }

    auto const mode = _implPtr->mixerPtr->volumeMode();
    return {.canRead = true,
            .canWrite = true,
            .isAvailable = mode != detail::AlsaVolumeControlMode::Unavailable,
            .emitsChangeNotifications = false,
            .isHardwareAssisted = id == PropertyId::Volume && mode == detail::AlsaVolumeControlMode::HardwareMixer};
  }

  BackendId AlsaExclusiveBackend::backendId() const
  {
    return kBackendAlsa;
  }

  ProfileId AlsaExclusiveBackend::profileId() const
  {
    return kProfileExclusive;
  }
} // namespace ao::audio::backend
