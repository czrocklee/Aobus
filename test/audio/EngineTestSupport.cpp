// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "EngineTestSupport.h"

#include "ScriptedDecoderSession.h"
#include "lib/audio/NullBackend.h"
#include "lib/audio/detail/DecoderOutput.h"
#include <ao/AudioCodec.h>
#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/Device.h>
#include <ao/audio/Engine.h>
#include <ao/audio/PcmBlock.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/PlaybackInput.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    SampleEncoding selectedTestEncoding(SignalFormat const& sourceFormat,
                                        std::optional<SampleEncoding> const optOutputEncoding)
    {
      if (optOutputEncoding)
      {
        return *optOutputEncoding;
      }

      auto const encodings = detail::losslessPcmEncodings(sourceFormat);
      return encodings.empty() ? SampleEncoding::Unknown : encodings.front();
    }
  } // namespace

  Device makeEngineTestDevice(std::string_view id)
  {
    return {.id = DeviceId{std::string{id}},
            .displayName = "Test",
            .description = "Test",
            .isDefault = false,
            .backendId = kBackendNone};
  }

  PcmFormat makeEngineTestFormat()
  {
    return {.sampleRate = 44100, .channels = 2, .encoding = SampleEncoding::Signed16Le};
  }

  SignalFormat makeEngineTestSignalFormat()
  {
    return signalFormat(makeEngineTestFormat());
  }

  Engine::PlaybackItem makePlaybackItem(std::filesystem::path path)
  {
    static auto nextId = std::atomic<std::uint64_t>{1};
    return Engine::PlaybackItem{
      .id = Engine::PlaybackItemId{nextId.fetch_add(1, std::memory_order_relaxed)},
      .input = PlaybackInput{.filePath = std::move(path)},
    };
  }

  Engine::PlaybackItem makePlaybackItem(PlaybackInput input)
  {
    static auto nextId = std::atomic<std::uint64_t>{100000};
    return Engine::PlaybackItem{
      .id = Engine::PlaybackItemId{nextId.fetch_add(1, std::memory_order_relaxed)},
      .input = std::move(input),
    };
  }

  DecoderFactoryFn makeScriptedEngineDecoderFactory(PcmFormat fmt)
  {
    return [fmt](std::filesystem::path const&, std::optional<SampleEncoding> optOutputEncoding)
    {
      auto const sourceFormat = signalFormat(fmt);
      auto const outputFormat = pcmFormat(sourceFormat, optOutputEncoding.value_or(fmt.encoding));
      auto decPtr = std::make_unique<ScriptedDecoderSession>(DecodedStreamInfo{.sourceFormat = sourceFormat,
                                                                               .outputFormat = outputFormat,
                                                                               .duration = std::chrono::milliseconds{0},
                                                                               .isLossy = false});
      auto const data = std::vector(100, std::byte{0});

      decPtr->setReadScript({{.data = data, .endOfStream = false}, {.endOfStream = true}});
      return decPtr;
    };
  }

  DecodedStreamInfo makeScriptedStreamInfo(PcmFormat format, AudioCodec codec, bool isLossy)
  {
    return {.sourceFormat = signalFormat(format),
            .outputFormat = format,
            .duration = std::chrono::milliseconds{10},
            .isLossy = isLossy,
            .codec = codec};
  }

  DecoderFactoryFn makePathScriptedDecoderFactory(std::vector<ScriptedTrack> tracks)
  {
    return [tracks = std::move(tracks)](
             std::filesystem::path const& path,
             std::optional<SampleEncoding> optOutputEncoding) -> Result<std::unique_ptr<DecoderSession>>
    {
      for (auto const& track : tracks)
      {
        if (track.path == path)
        {
          auto info = track.info;
          info.outputFormat = pcmFormat(info.sourceFormat, selectedTestEncoding(info.sourceFormat, optOutputEncoding));
          auto decPtr = std::make_unique<ScriptedDecoderSession>(info);
          decPtr->setReadScript({{.data = track.data, .endOfStream = false}, {.endOfStream = true}});
          return std::unique_ptr<DecoderSession>{std::move(decPtr)};
        }
      }

      return makeError(Error::Code::NotSupported, "No scripted decoder is registered for the requested path");
    };
  }

  std::size_t DecoderLifeCounters::live() const
  {
    return created.load(std::memory_order_relaxed) - destroyed.load(std::memory_order_relaxed);
  }

  void BlockingPreparationGate::enterAndWait()
  {
    if (blocked.exchange(true, std::memory_order_relaxed))
    {
      return;
    }

    entered.release();
    release.acquire();
  }

  bool BlockingPreparationGate::tryWaitForEntry(std::chrono::milliseconds timeout)
  {
    return entered.try_acquire_for(timeout);
  }

  DecoderFactoryFn makeBlockingPreparationDecoderFactory(std::shared_ptr<BlockingPreparationGate> gatePtr,
                                                         std::filesystem::path blockedPath)
  {
    return [gatePtr = std::move(gatePtr), blockedPath = std::move(blockedPath)](
             std::filesystem::path const& path, std::optional<SampleEncoding> optOutputEncoding)
    {
      auto const isBlockedPath =
        path == blockedPath || (!blockedPath.has_parent_path() && path.filename() == blockedPath);

      if (isBlockedPath)
      {
        gatePtr->enterAndWait();
      }

      auto const format = makeEngineTestFormat();
      auto const sourceFormat = signalFormat(format);
      auto decoderPtr = std::make_unique<ScriptedDecoderSession>(DecodedStreamInfo{
        .sourceFormat = sourceFormat,
        .outputFormat = pcmFormat(sourceFormat, optOutputEncoding.value_or(format.encoding)),
        .duration = std::chrono::seconds{2},
        .isLossy = false,
        .codec = AudioCodec::Flac,
      });
      decoderPtr->setReadScript(
        {{.data = std::vector<std::byte>(100000, std::byte{0}), .endOfStream = false}, {.endOfStream = true}});

      if (isBlockedPath)
      {
        gatePtr->createdPtr->fetch_add(1, std::memory_order_relaxed);
        decoderPtr->setDestroyCounter(gatePtr->destroyedPtr);
      }

      return decoderPtr;
    };
  }

  DecoderFactoryFn makeCountingDecoderFactory(std::vector<ScriptedTrack> tracks,
                                              std::shared_ptr<DecoderLifeCounters> countersPtr)
  {
    return [tracks = std::move(tracks), countersPtr = std::move(countersPtr)](
             std::filesystem::path const& path,
             std::optional<SampleEncoding> optOutputEncoding) -> Result<std::unique_ptr<DecoderSession>>
    {
      for (auto const& track : tracks)
      {
        if (track.path == path)
        {
          countersPtr->created.fetch_add(1, std::memory_order_relaxed);
          auto destroyCounterPtr = std::shared_ptr<std::atomic<std::size_t>>{countersPtr, &countersPtr->destroyed};
          auto info = track.info;
          info.outputFormat = pcmFormat(info.sourceFormat, selectedTestEncoding(info.sourceFormat, optOutputEncoding));
          auto decPtr = std::make_unique<ScriptedDecoderSession>(info);
          decPtr->setReadScript({{.data = track.data, .endOfStream = false}, {.endOfStream = true}});
          decPtr->setDestroyCounter(std::move(destroyCounterPtr));
          return std::unique_ptr<DecoderSession>{std::move(decPtr)};
        }
      }

      return makeError(Error::Code::NotSupported, "No scripted decoder is registered for the requested path");
    };
  }

  DecoderFactoryFn makeRegisteringDecoderFactory(
    std::vector<RegisteredTrack> tracks,
    std::shared_ptr<std::map<std::filesystem::path, ScriptedDecoderSession*>> registryPtr)
  {
    return [tracks = std::move(tracks), registryPtr = std::move(registryPtr)](
             std::filesystem::path const& path,
             std::optional<SampleEncoding> optOutputEncoding) -> Result<std::unique_ptr<DecoderSession>>
    {
      for (auto const& entry : tracks)
      {
        if (entry.track.path == path)
        {
          auto info = entry.track.info;
          info.outputFormat = pcmFormat(info.sourceFormat, selectedTestEncoding(info.sourceFormat, optOutputEncoding));
          auto decPtr = std::make_unique<ScriptedDecoderSession>(info);
          decPtr->setReadScript({{.data = entry.track.data, .endOfStream = false}, {.endOfStream = true}});

          if (entry.optSeekScript)
          {
            decPtr->setSeekReadScript(*entry.optSeekScript);
          }

          (*registryPtr)[path] = decPtr.get();
          return std::unique_ptr<DecoderSession>{std::move(decPtr)};
        }
      }

      return makeError(Error::Code::NotSupported, "No scripted decoder is registered for the requested path");
    };
  }

  Result<> SeekTestGate::enterAndWait(std::stop_token token)
  {
    auto const wake = std::stop_callback{token, [this] { release(); }};
    _entered.release();

    if (!_release.try_acquire_for(std::chrono::seconds{10}))
    {
      _outcome.store(Outcome::TimedOut);
      return makeError(Error::Code::InvalidState, "Seek test gate timed out");
    }

    if (token.stop_requested())
    {
      _outcome.store(Outcome::Cancelled);
      return makeError(Error::Code::Conflict, "Seek test gate cancelled");
    }

    _outcome.store(Outcome::Released);
    return {};
  }

  bool SeekTestGate::tryWaitForEntry()
  {
    return _entered.try_acquire_for(std::chrono::seconds{10});
  }

  void SeekTestGate::release()
  {
    _release.release();
  }

  SeekTestGate::Outcome SeekTestGate::outcome() const
  {
    return _outcome.load();
  }

  void StagedFailureGate::notifyReadEntered()
  {
    _readEntered.release();
  }

  bool StagedFailureGate::tryWaitForRead(std::chrono::milliseconds timeout)
  {
    return _readEntered.try_acquire_for(timeout);
  }

  void StagedFailureGate::waitForRelease()
  {
    // Outlast the owner's 10 s waits so ordinary failures unwind the guard first.
    // A stuck owner cannot release a reader it is joining. Never turn that timeout into a scripted Decode.
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};

    while (!_failureRelease.try_acquire_until(deadline))
    {
      if (std::chrono::steady_clock::now() >= deadline)
      {
        AO_FATAL("Staged decoder test timed out waiting for the read to be released");
      }
    }
  }

  void StagedFailureGate::release()
  {
    _failureRelease.release();
  }

  StagedFailureReleaseGuard::StagedFailureReleaseGuard(StagedFailureGate& gate)
    : _gate{gate}
  {
  }

  StagedFailureReleaseGuard::~StagedFailureReleaseGuard()
  {
    if (_armed)
    {
      _gate.release();
    }
  }

  void StagedFailureReleaseGuard::release()
  {
    _gate.release();
    _armed = false;
  }

  StagedFailureDecoderSession::StagedFailureDecoderSession(StagedFailureGate* failureGate,
                                                           std::optional<SampleEncoding> optOutputEncoding)
    : _failureGate{failureGate}, _optOutputEncoding{optOutputEncoding}
  {
  }

  StagedFailureDecoderSession::~StagedFailureDecoderSession() = default;

  void StagedFailureDecoderSession::flush() noexcept
  {
  }

  Result<> StagedFailureDecoderSession::seek(std::chrono::milliseconds /*offset*/) noexcept
  {
    return {};
  }

  Result<PcmBlock> StagedFailureDecoderSession::readNextBlock() noexcept
  {
    if (!_prerollReturned)
    {
      _prerollReturned = true;
      return PcmBlock{
        .bytes = _prerollBytes,
        .frames = kPrerollFrames,
        .firstFrameIndex = 0,
        .endOfStream = false,
      };
    }

    if (_failureGate != nullptr && !_failureReturned)
    {
      _failureGate->notifyReadEntered();
      _failureGate->waitForRelease();
      _failureReturned = true;
      return std::unexpected{Error{.code = Error::Code::IoError, .message = "gated staged decode failure"}};
    }

    return PcmBlock{.endOfStream = true};
  }

  DecodedStreamInfo StagedFailureDecoderSession::streamInfo() const noexcept
  {
    auto const format = makeEngineTestFormat();
    return DecodedStreamInfo{
      .sourceFormat = signalFormat(format),
      .outputFormat = pcmFormat(signalFormat(format), _optOutputEncoding.value_or(format.encoding)),
      .duration = std::chrono::seconds{3},
      .isLossy = false,
      .codec = AudioCodec::Flac,
    };
  }

  DecoderFactoryFn makeStagedFailureDecoderFactory(std::filesystem::path failingPath, StagedFailureGate& failureGate)
  {
    return [failingPath = std::move(failingPath), &failureGate](
             std::filesystem::path const& path, std::optional<SampleEncoding> optOutputEncoding)
    {
      return std::make_unique<StagedFailureDecoderSession>(
        path == failingPath ? &failureGate : nullptr, optOutputEncoding);
    };
  }

  TargetPublishingBackend::TargetPublishingBackend(BackendId backendId,
                                                   ProfileId profileId,
                                                   std::shared_ptr<std::atomic<RenderTarget*>> targetPtr)
    : _backendId{std::move(backendId)}, _profileId{std::move(profileId)}, _targetPtr{std::move(targetPtr)}
  {
  }

  BackendOpenResult TargetPublishingBackend::open(SignalFormat const& sourceFormat, RenderTarget& target)
  {
    if (_targetPtr)
    {
      _targetPtr->store(&target);
    }

    return NullBackend::open(sourceFormat, target);
  }

  void TargetPublishingBackend::close()
  {
    if (_targetPtr)
    {
      _targetPtr->store(nullptr);
    }

    NullBackend::close();
  }

  BackendId TargetPublishingBackend::backendId() const
  {
    return _backendId;
  }

  ProfileId TargetPublishingBackend::profileId() const
  {
    return _profileId;
  }

  void CallbackLatch::notify()
  {
    auto const lock = std::scoped_lock{_mutex};
    ++_count;
    _cv.notify_all();
  }

  bool CallbackLatch::tryWaitForCount(std::size_t expected, std::chrono::milliseconds timeout)
  {
    auto lock = std::unique_lock{_mutex};
    return _cv.wait_for(lock, timeout, [this, expected] { return _count >= expected; });
  }

  std::size_t CallbackLatch::count() const
  {
    auto const lock = std::scoped_lock{_mutex};
    return _count;
  }
} // namespace ao::audio::test
