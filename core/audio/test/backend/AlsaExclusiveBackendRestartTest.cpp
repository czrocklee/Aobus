// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/backend/AlsaExclusiveBackend.h"
#include "audio/backend/detail/AlsaGraphRegistry.h"
#include "audio/backend/detail/AlsaMixerSession.h"
#include "audio/backend/detail/AlsaPcmLookup.h"
#include "audio/test/backend/detail/AlsaDiscoveryScanTestSupport.h"
#include "audio/testing/backend/AlsaMixerTestSupport.h"
#include <ao/Error.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/Property.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/audio/flow/Graph.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

extern "C"
{
#include <alsa/asoundlib.h>
}

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::audio::backend::test
{
  namespace
  {
    constexpr auto kPcmName = "aobus_alsa_restart_test";
    constexpr auto kMovedPcmName = "aobus_alsa_restart_moved";
    constexpr auto kRouteKey = "alsa-restart-test-endpoint";
    constexpr auto kPcmAddress = "hw:4,3";
    constexpr auto kMovedPcmAddress = "hw:7,3";
    constexpr auto kEndpointName = "Private ALSA endpoint";
    constexpr auto kMovedEndpointName = "Renamed ALSA endpoint";
    constexpr auto kPlaybackFormat = SignalFormat{.sampleRate = 48000, .channels = 2, .precisionBits = 16};
    constexpr auto kCallbackTimeout = std::chrono::seconds{2};

    bool isPrivatePcm(std::string_view name)
    {
      return name == kPcmName || name == kMovedPcmName;
    }

    enum class RateRefusal : std::uint8_t
    {
      None,
      Connected,
      Disconnect,
    };

    struct NativePcmScript final
    {
      detail::test::AlsaPcmInfoScript info{.card = 4, .device = 3};
      RateRefusal rateRefusal = RateRefusal::None;
      std::uint32_t rateRefusals = 0;
      bool requireS32 = false;
      std::optional<std::int32_t> optHwParamsStatusOnDisconnect;
    };

    struct PcmProbe final
    {
      std::atomic<std::uint32_t> openAttempts{0};
      std::atomic<std::uint32_t> hwParamsQueries{0};
      std::thread::id const owner = std::this_thread::get_id();
      // Only the fixture owner can open a private PCM or use these scripts.
      std::uint32_t successfulOpens = 0;
      std::uint32_t ownerPrepares = 0;
      std::string lastOpenedAddress{};
      NativePcmScript* nativeScript = nullptr;
      std::function<void()> afterOpen{};
    };

    std::atomic<PcmProbe*>& activePcmProbe()
    {
      static constinit std::atomic<PcmProbe*> probe{nullptr};
      return probe;
    }

    PcmProbe* activeOwnerPcmProbe()
    {
      auto* const probe = activePcmProbe().load();
      return probe != nullptr && probe->owner == std::this_thread::get_id() ? probe : nullptr;
    }

    auto observePcm(PcmProbe& probe)
    {
      // Cases run serially. Only this owner and its backend worker use the
      // probe; the worker must be joined before the registration retires.
      REQUIRE(activePcmProbe().load() == nullptr);
      auto observation = utility::ScopedRegistration{[] { activePcmProbe().store(nullptr); }};
      activePcmProbe().store(&probe);
      return observation;
    }

    NativePcmScript* activeNativePcmScript()
    {
      auto const* const probe = activeOwnerPcmProbe();
      return probe != nullptr ? probe->nativeScript : nullptr;
    }

    struct PlaybackObservation final
    {
      std::uint32_t positionFrames = 0;
      std::optional<std::string> optBackendError{};
    };

    struct CallbackCounts final
    {
      std::uint32_t backendErrors = 0;
      std::uint32_t underruns = 0;
      std::uint32_t renderCalls = 0;
      std::uint32_t positionCallbacks = 0;
    };

    class RecordingRenderTarget final : public RenderTarget
    {
    public:
      void drainWhenEmpty() noexcept { _drainWhenEmpty = true; }

      // Read on the worker or after it exits.
      CallbackCounts counts() const noexcept { return _counts; }

      std::vector<std::string> const& routeAnchors() const noexcept { return _routeAnchors; }

      // Supply the entire script before starting the worker.
      void supplyPositionFrames(std::uint32_t first, std::uint32_t following = 0) noexcept
      {
        _nextPositionFrames = first;
        _followingPositionFrames = following;
      }

      std::optional<PlaybackObservation> waitForObservation()
      {
        auto lock = std::unique_lock{_mutex};

        if (!_observationChanged.wait_for(lock, kCallbackTimeout, [this] { return _optObservation.has_value(); }))
        {
          return std::nullopt;
        }

        return std::exchange(_optObservation, std::nullopt);
      }

      RenderPcmResult renderPcm(std::span<std::byte> output) noexcept override
      {
        ++_counts.renderCalls;
        auto const frames = std::exchange(_nextPositionFrames, std::exchange(_followingPositionFrames, 0U));

        if (frames == 0)
        {
          return {.drained = _drainWhenEmpty};
        }

        std::ranges::fill(output, static_cast<std::byte>(frames));
        return {.bytesWritten = output.size(), .positionFrames = frames};
      }

      void handlePositionAdvanced(std::uint32_t frames) noexcept override
      {
        ++_counts.positionCallbacks;
        publish({.positionFrames = frames});
      }

      void handleUnderrun() noexcept override { ++_counts.underruns; }

      void handleDrainComplete() noexcept override {}

      void setRouteReadyCallback(std::function<void()> callback) { _onRouteReady = std::move(callback); }

      void handleRouteReady(std::string_view routeAnchor) noexcept override
      {
        _routeAnchors.emplace_back(routeAnchor);

        if (_onRouteReady)
        {
          _onRouteReady();
        }
      }

      void handleFormatChanged(PcmFormat const& /*format*/) noexcept override {}

      void handlePropertyChanged(PropertySnapshot /*snapshot*/) noexcept override {}

      void handleBackendError(std::string_view message) noexcept override
      {
        ++_counts.backendErrors;
        publish({.optBackendError = std::string{message}});
      }

    private:
      void publish(PlaybackObservation observation) noexcept
      {
        {
          auto const lock = std::scoped_lock{_mutex};

          if (!_optObservation)
          {
            _optObservation = std::move(observation);
          }
        }

        _observationChanged.notify_one();
      }

      bool _drainWhenEmpty = false;
      CallbackCounts _counts;
      std::vector<std::string> _routeAnchors;
      std::function<void()> _onRouteReady;
      std::uint32_t _nextPositionFrames = 0;
      std::uint32_t _followingPositionFrames = 0;
      std::mutex _mutex;
      std::condition_variable _observationChanged;
      std::optional<PlaybackObservation> _optObservation;
    };

    struct PlaybackFixture final
    {
      NativePcmScript script;
      utility::ScopedRegistration infoObservation = detail::test::scriptPcmInfo(script.info);
      PcmProbe pcmProbe{.nativeScript = &script};
      // Backend destruction joins the worker before these observations retire.
      utility::ScopedRegistration pcmObservation = observePcm(pcmProbe);
      RecordingRenderTarget target;
      std::shared_ptr<detail::test::FakeMixerState> mixerStatePtr = std::make_shared<detail::test::FakeMixerState>();
      detail::test::FakeMixerOpenFactory mixerFactory{mixerStatePtr};
      detail::AlsaGraphRegistry registry{};
      flow::Graph graph{};
      bool sawActiveGraph = false;
      utility::ScopedRegistration graphObservation = registry.subscribe(
        kRouteKey,
        [this](flow::Graph const& next)
        {
          graph = next;
          sawActiveGraph = sawActiveGraph || std::ranges::any_of(graph.connections, &flow::Connection::isActive);
        });
      Device device{.id = DeviceId{kRouteKey}, .displayName = kEndpointName, .backendId = kBackendAlsa};
      std::optional<detail::AlsaResolvedPcm> optEndpoint{
        detail::AlsaResolvedPcm{.address = kPcmAddress, .displayName = kEndpointName}};
      std::vector<std::uint32_t> opensAtResolve;
      AlsaExclusiveBackend backend{device,
                                   kProfileExclusive,
                                   registry.publisher(),
                                   std::make_unique<detail::AlsaMixerSession>(mixerFactory),
                                   [this](DeviceId const& id)
                                   {
                                     opensAtResolve.push_back(pcmProbe.successfulOpens);
                                     return id == device.id ? optEndpoint : std::nullopt;
                                   }};

      auto endpointIoCounts() const noexcept
      {
        return std::tuple<std::size_t, std::uint32_t, std::uint32_t, std::uint32_t>{opensAtResolve.size(),
                                                                                    script.info.reads.load(),
                                                                                    pcmProbe.openAttempts.load(),
                                                                                    pcmProbe.hwParamsQueries.load()};
      }

      PcmFormat requireOpen()
      {
        auto const res = backend.open(kPlaybackFormat, target);
        INFO((res ? "opened" : res.error().error.message));
        REQUIRE(res);
        return res->clientFormat;
      }

      float readVolume() const
      {
        auto const res = backend.property(PropertyId::Volume);
        REQUIRE(res);
        return std::get<float>(*res);
      }

      flow::Node const& requireSink() const
      {
        auto const sink = std::ranges::find(graph.nodes, flow::NodeType::Sink, &flow::Node::type);
        REQUIRE(sink != graph.nodes.end());
        return *sink;
      }
    };

    constexpr std::uint32_t kRecoveryRetryGuard = 128;
    constexpr std::uint32_t kPreparedQueryGuard = 32;

    enum class TransientControl : std::uint8_t
    {
      None,
      Availability,
      Start,
    };

    struct PauseHandshake final
    {
      std::binary_semaphore readyToPause{0};
      std::binary_semaphore pauseRequested{0};
      std::binary_semaphore pauseObserved{0};
      std::optional<std::uint32_t> optAvailCallsAtPause;
    };

    struct RunningFailure final
    {
      // Without a pause handshake, fail wait on the first short running read.
      PauseHandshake* pause = nullptr;
      bool shortRead = false;
      std::optional<std::uint32_t> optAvailCallsAtFailure;
    };

    struct TransferProbe final
    {
      std::int32_t commitError = 0;
      TransientControl interrupt = TransientControl::None;
      std::int32_t controlError = -EAGAIN;
      RecordingRenderTarget const* target = nullptr;
      std::uint32_t nonemptyCommits = 0;
      std::uint32_t acceptedCommits = 0;
      std::uint32_t preparedQueries = 0;
      std::uint32_t startCalls = 0;
      std::uint32_t successfulStarts = 0;
      std::uint32_t renderCallsAtStart = 0;
    };

    struct PcmFault final
    {
      std::int32_t availError = -ESTRPIPE;
      bool resumeInitiallyBusy = false;
      std::int32_t resumeResult = -ENOSYS;
      bool prepareInitiallyTransient = false;
      std::int32_t prepareError = 0;
      std::uint32_t availCalls = 0;
      std::uint32_t resumeCalls = 0;
      std::uint32_t prepareCalls = 0;
      std::uint32_t nativePrepareCalls = 0;
      TransferProbe transfer;
      PauseHandshake* pauseAtCommit = nullptr;
      std::optional<::snd_pcm_state_t> optShortReadState;
      RunningFailure* runningFailure = nullptr;
      std::promise<void> exited;
      std::binary_semaphore retrying{0};
      std::thread::id const owner = std::this_thread::get_id();
    };

    struct FaultRegistration final
    {
      PcmFault* script = nullptr;
      std::atomic<::snd_pcm_t*> pcm{nullptr};
    };

    FaultRegistration& registration()
    {
      static constinit auto active = FaultRegistration{};
      return active;
    }

    auto arm(PcmFault& fault)
    {
      registration().script = &fault;
      return utility::ScopedRegistration{[]
                                         {
                                           registration().pcm.store(nullptr);
                                           registration().script = nullptr;
                                         }};
    }

    PcmFault* workerFault(::snd_pcm_t const* pcm)
    {
      // Only this open handle, and not the owner's drop/prepare after join.
      auto const& active = registration();
      return active.pcm.load() == pcm && active.script->owner != std::this_thread::get_id() ? active.script : nullptr;
    }

    void observePreparedPause(::snd_pcm_t const* pcm)
    {
      // The owner has requested pause, and the worker is applying it before
      // another availability check. An ordinary readiness probe cannot wake us.
      if (auto const* const fault = workerFault(pcm); fault != nullptr && fault->pauseAtCommit != nullptr &&
                                                      fault->pauseAtCommit->optAvailCallsAtPause == fault->availCalls)
      {
        fault->pauseAtCommit->optAvailCallsAtPause.reset();
        fault->pauseAtCommit->pauseObserved.release();
      }
    }

    void requireExplicitPcmStart()
    {
      // Keep the real PCM PREPARED until the worker starts it explicitly.
      // The owner can configure the private handle here, before start().
      auto* pcm = registration().pcm.load();
      REQUIRE(pcm != nullptr);
      ::snd_pcm_sw_params_t* params = nullptr;
      snd_pcm_sw_params_alloca(&params);
      ::snd_pcm_uframes_t boundary = 0;
      REQUIRE(::snd_pcm_sw_params_current(pcm, params) == 0);
      REQUIRE(::snd_pcm_sw_params_get_boundary(params, &boundary) == 0);
      REQUIRE(::snd_pcm_sw_params_set_start_threshold(pcm, params, boundary) == 0);
      REQUIRE(::snd_pcm_sw_params(pcm, params) == 0);
    }

    void requirePositionAdvanced(RecordingRenderTarget& target, std::uint32_t expectedFrames)
    {
      CAPTURE(expectedFrames);
      auto const optObservation = target.waitForObservation();
      REQUIRE(optObservation);

      if (optObservation->optBackendError)
      {
        FAIL("ALSA backend error: " << *optObservation->optBackendError);
      }

      REQUIRE(optObservation->positionFrames == expectedFrames);
    }
  } // namespace

  // The type override admits only the private null PCMs through the hardware
  // check; ALSA still negotiates and drives those sinks. During scoped probes,
  // reject all other open attempts rather than touching the host's devices.
  extern "C"
  {
    int nativePcmOpen(::snd_pcm_t** pcm,
                      char const* name,
                      ::snd_pcm_stream_t stream,
                      int mode) asm("__real_snd_pcm_open");
    int testPcmOpen(::snd_pcm_t** pcm,
                    char const* name,
                    ::snd_pcm_stream_t stream,
                    int mode) asm("__wrap_snd_pcm_open");
    ::snd_pcm_type_t nativePcmType(::snd_pcm_t* pcm) asm("__real_snd_pcm_type");
    ::snd_pcm_type_t testPcmType(::snd_pcm_t* pcm) asm("__wrap_snd_pcm_type");
    int nativePcmHwParamsAny(::snd_pcm_t* pcm, ::snd_pcm_hw_params_t* params) asm("__real_snd_pcm_hw_params_any");
    int testPcmHwParamsAny(::snd_pcm_t* pcm, ::snd_pcm_hw_params_t* params) asm("__wrap_snd_pcm_hw_params_any");
    decltype(::snd_pcm_hw_params_set_rate) nativePcmSetRate asm("__real_snd_pcm_hw_params_set_rate");
    decltype(::snd_pcm_hw_params_set_rate) testPcmSetRate asm("__wrap_snd_pcm_hw_params_set_rate");
    ::snd_pcm_sframes_t nativePcmAvailUpdate(::snd_pcm_t* pcm) asm("__real_snd_pcm_avail_update");
    ::snd_pcm_sframes_t testPcmAvailUpdate(::snd_pcm_t* pcm) asm("__wrap_snd_pcm_avail_update");
    int nativePcmResume(::snd_pcm_t* pcm) asm("__real_snd_pcm_resume");
    int testPcmResume(::snd_pcm_t* pcm) asm("__wrap_snd_pcm_resume");
    int nativePcmPrepare(::snd_pcm_t* pcm) asm("__real_snd_pcm_prepare");
    int testPcmPrepare(::snd_pcm_t* pcm) asm("__wrap_snd_pcm_prepare");
    ::snd_pcm_sframes_t nativePcmCommit(::snd_pcm_t* pcm,
                                        ::snd_pcm_uframes_t offset,
                                        ::snd_pcm_uframes_t frames) asm("__real_snd_pcm_mmap_commit");
    ::snd_pcm_sframes_t testPcmCommit(::snd_pcm_t* pcm,
                                      ::snd_pcm_uframes_t offset,
                                      ::snd_pcm_uframes_t frames) asm("__wrap_snd_pcm_mmap_commit");
    int nativePcmStart(::snd_pcm_t* pcm) asm("__real_snd_pcm_start");
    int testPcmStart(::snd_pcm_t* pcm) asm("__wrap_snd_pcm_start");
    int nativePcmPause(::snd_pcm_t* pcm, int enable) asm("__real_snd_pcm_pause");
    int testPcmPause(::snd_pcm_t* pcm, int enable) asm("__wrap_snd_pcm_pause");
    ::snd_pcm_state_t nativePcmState(::snd_pcm_t* pcm) asm("__real_snd_pcm_state");
    ::snd_pcm_state_t testPcmState(::snd_pcm_t* pcm) asm("__wrap_snd_pcm_state");
    int nativePcmWait(::snd_pcm_t* pcm, int timeout) asm("__real_snd_pcm_wait");
    int testPcmWait(::snd_pcm_t* pcm, int timeout) asm("__wrap_snd_pcm_wait");

    int testPcmHwParamsAny(::snd_pcm_t* pcm, ::snd_pcm_hw_params_t* params)
    {
      if (auto* const probe = activePcmProbe().load(); probe != nullptr)
      {
        ++probe->hwParamsQueries;
      }

      auto const status = nativePcmHwParamsAny(pcm, params);

      if (auto* const script = activeNativePcmScript(); status >= 0 && script != nullptr && script->info.pcm == pcm)
      {
        if (script->optHwParamsStatusOnDisconnect)
        {
          script->info.status = -ENODEV;

          if (*script->optHwParamsStatusOnDisconnect < 0)
          {
            return *script->optHwParamsStatusOnDisconnect;
          }
        }

        // Keep real ALSA negotiation, but model hardware that offers only a wider lossless container.
        if (script->requireS32)
        {
          return ::snd_pcm_hw_params_set_format(pcm, params, SND_PCM_FORMAT_S32_LE);
        }
      }

      return status;
    }

    int testPcmSetRate(::snd_pcm_t* pcm, ::snd_pcm_hw_params_t* params, unsigned int rate, int dir)
    {
      if (auto* const script = activeNativePcmScript(); script != nullptr && script->info.pcm == pcm &&
                                                        script->rateRefusal != RateRefusal::None &&
                                                        rate == kPlaybackFormat.sampleRate && dir == 0)
      {
        ++script->rateRefusals;

        if (script->rateRefusal == RateRefusal::Disconnect)
        {
          script->info.status = -ENODEV;
        }

        return -EINVAL;
      }

      return nativePcmSetRate(pcm, params, rate, dir);
    }

    int testPcmWait(::snd_pcm_t* pcm, int timeout)
    {
      if (auto* const fault = workerFault(pcm); fault != nullptr && fault->runningFailure != nullptr &&
                                                fault->runningFailure->shortRead &&
                                                !fault->runningFailure->optAvailCallsAtFailure)
      {
        fault->runningFailure->optAvailCallsAtFailure = fault->availCalls;
        return -EIO;
      }

      return nativePcmWait(pcm, timeout);
    }

    ::snd_pcm_state_t testPcmState(::snd_pcm_t* pcm)
    {
      // Only the worker query following the one short read sees the scripted
      // state. Neither ALSA itself nor a recovery operation changes state here.
      if (auto* const fault = workerFault(pcm); fault != nullptr && fault->availCalls == 1 && fault->optShortReadState)
      {
        return *std::exchange(fault->optShortReadState, std::nullopt);
      }

      auto const state = nativePcmState(pcm);

      if (state == SND_PCM_STATE_PREPARED)
      {
        observePreparedPause(pcm);
      }

      return state;
    }

    int testPcmPause(::snd_pcm_t* pcm, int enable)
    {
      auto* const fault = workerFault(pcm);
      auto* const running = fault != nullptr ? fault->runningFailure : nullptr;

      if (running != nullptr && running->pause != nullptr && enable == 0 && nativePcmState(pcm) == SND_PCM_STATE_PAUSED)
      {
        running->optAvailCallsAtFailure = fault->availCalls;
        return -EIO;
      }

      auto const status = nativePcmPause(pcm, enable);

      if (running != nullptr && running->pause != nullptr && enable != 0 && status == 0 &&
          nativePcmState(pcm) == SND_PCM_STATE_PAUSED)
      {
        running->pause->pauseObserved.release();
      }

      // Also acknowledge a worker that attempted an invalid hardware pause.
      // Return the real error; the fallback prepare must be observable.
      if (enable != 0 && status == -EBADFD)
      {
        observePreparedPause(pcm);
      }

      return status;
    }

    ::snd_pcm_sframes_t testPcmAvailUpdate(::snd_pcm_t* pcm)
    {
      if (auto* const fault = workerFault(pcm); fault != nullptr)
      {
        if (++fault->availCalls == 1)
        {
          fault->exited.set_value_at_thread_exit();

          if (fault->optShortReadState)
          {
            return 1;
          }

          if (fault->availError != 0)
          {
            return fault->availError;
          }
        }

        if (auto* const running = fault->runningFailure; running != nullptr)
        {
          // Let an ignored failure read native availability once, but bound
          // retries if the real paused PCM cannot make further progress.
          if (running->optAvailCallsAtFailure && fault->availCalls > *running->optAvailCallsAtFailure + 1U)
          {
            return -ENODEV;
          }

          if (running->pause == nullptr && !running->shortRead && fault->transfer.successfulStarts == 1 &&
              nativePcmState(pcm) == SND_PCM_STATE_RUNNING)
          {
            running->shortRead = true;
            return 1;
          }
        }

        if (auto& transfer = fault->transfer; transfer.target != nullptr && transfer.acceptedCommits == 1 &&
                                              fault->prepareCalls == 0 && nativePcmState(pcm) == SND_PCM_STATE_PREPARED)
        {
          if (++transfer.preparedQueries == 1 && transfer.interrupt == TransientControl::Availability)
          {
            return transfer.controlError;
          }

          // Null has no hardware backlog. Keep reporting the retained full
          // buffer while PREPARED; let a worker that never starts it drain
          // naturally after a bounded number of probes.
          if (transfer.preparedQueries < kPreparedQueryGuard)
          {
            return 0;
          }
        }
      }

      return nativePcmAvailUpdate(pcm);
    }

    ::snd_pcm_sframes_t testPcmCommit(::snd_pcm_t* pcm, ::snd_pcm_uframes_t offset, ::snd_pcm_uframes_t frames)
    {
      auto* const fault = workerFault(pcm);

      if (fault == nullptr || frames == 0)
      {
        return nativePcmCommit(pcm, offset, frames);
      }

      auto& transfer = fault->transfer;

      if (++transfer.nonemptyCommits == 1 && transfer.commitError != 0)
      {
        // Release the actual mapping, accepting none of the rendered frames.
        std::ignore = nativePcmCommit(pcm, offset, 0);
        return transfer.commitError;
      }

      auto const committed = nativePcmCommit(pcm, offset, frames);

      if (committed > 0)
      {
        ++transfer.acceptedCommits;

        if (auto* const pause = fault->pauseAtCommit;
            pause != nullptr && transfer.acceptedCommits == 1 && nativePcmState(pcm) == SND_PCM_STATE_PREPARED)
        {
          pause->readyToPause.release();

          if (pause->pauseRequested.try_acquire_for(kCallbackTimeout))
          {
            pause->optAvailCallsAtPause = fault->availCalls;
          }
        }
      }

      return committed;
    }

    int testPcmStart(::snd_pcm_t* pcm)
    {
      auto* const fault = workerFault(pcm);

      if (fault == nullptr || fault->transfer.target == nullptr)
      {
        return nativePcmStart(pcm);
      }

      auto& transfer = fault->transfer;

      if (++transfer.startCalls == 1 && transfer.interrupt == TransientControl::Start)
      {
        return transfer.controlError;
      }

      auto const status = nativePcmStart(pcm);

      if (status == 0)
      {
        ++transfer.successfulStarts;
        transfer.renderCallsAtStart = transfer.target->counts().renderCalls;

        if (auto const* const running = fault->runningFailure;
            running != nullptr && running->pause != nullptr && transfer.successfulStarts == 1)
        {
          running->pause->readyToPause.release();
          std::ignore = running->pause->pauseRequested.try_acquire_for(kCallbackTimeout);
        }
      }

      return status;
    }

    int testPcmResume(::snd_pcm_t* pcm)
    {
      if (auto* const fault = workerFault(pcm); fault != nullptr)
      {
        ++fault->resumeCalls;

        if (fault->resumeInitiallyBusy && fault->resumeCalls == 1)
        {
          return -EAGAIN;
        }

        if (fault->resumeResult == -EAGAIN && fault->resumeCalls == 2)
        {
          fault->retrying.release();
        }

        // A worker that ignores stop must still be joinable in the failing test.
        return fault->resumeCalls >= kRecoveryRetryGuard ? -ENOSYS : fault->resumeResult;
      }

      return nativePcmResume(pcm);
    }

    int testPcmPrepare(::snd_pcm_t* pcm)
    {
      if (auto* const probe = activeOwnerPcmProbe(); probe != nullptr)
      {
        ++probe->ownerPrepares;
      }

      if (auto* const fault = workerFault(pcm); fault != nullptr)
      {
        ++fault->prepareCalls;

        if (fault->prepareInitiallyTransient && fault->prepareCalls <= 2)
        {
          return fault->prepareCalls == 1 ? -EAGAIN : -EINTR;
        }

        if (fault->prepareError == -EAGAIN)
        {
          if (fault->prepareCalls == 2)
          {
            fault->retrying.release();
          }

          // Let even a worker that ignores cancellation leave the retry loop.
          if (fault->prepareCalls < kRecoveryRetryGuard)
          {
            return -EAGAIN;
          }
        }
        else if (fault->prepareError != 0)
        {
          return fault->prepareError;
        }

        ++fault->nativePrepareCalls;
      }

      return nativePcmPrepare(pcm);
    }

    int testPcmOpen(::snd_pcm_t** pcm, char const* name, ::snd_pcm_stream_t stream, int mode)
    {
      auto* const probe = activePcmProbe().load();

      if (probe == nullptr)
      {
        if (detail::test::tryRecordScriptedScanPcmOpen(name))
        {
          return -EBUSY;
        }

        return nativePcmOpen(pcm, name, stream, mode);
      }

      ++probe->openAttempts;
      auto const address = std::string_view{name};

      if (probe->owner != std::this_thread::get_id() || probe->nativeScript == nullptr ||
          (address != kPcmAddress && address != kMovedPcmAddress))
      {
        return -ENODEV;
      }

      auto const* const privateName = address == kPcmAddress ? kPcmName : kMovedPcmName;
      ::snd_config_t* config = nullptr;
      constexpr auto kPrivateConfig = "pcm.aobus_alsa_restart_test { type null }\n"
                                      "pcm.aobus_alsa_restart_moved { type null }";

      if (auto const status = ::snd_config_load_string(&config, kPrivateConfig, 0); status < 0)
      {
        return status;
      }

      auto const status = ::snd_pcm_open_lconf(pcm, privateName, stream, mode, config);
      std::ignore = ::snd_config_delete(config);

      if (status == 0)
      {
        ++probe->successfulOpens;
        probe->lastOpenedAddress = address;
        probe->nativeScript->info.pcm = *pcm;

        if (registration().script != nullptr)
        {
          registration().pcm.store(*pcm);
        }

        if (probe->afterOpen)
        {
          probe->afterOpen();
        }
      }

      return status;
    }

    ::snd_pcm_type_t testPcmType(::snd_pcm_t* pcm)
    {
      return isPrivatePcm(::snd_pcm_name(pcm)) ? SND_PCM_TYPE_HW : nativePcmType(pcm);
    }
  }

  TEST_CASE("AlsaExclusiveBackend - start advances playback after retiring a run with pause requested", "[concurrency]")
  {
    auto playback = PlaybackFixture{};
    auto& target = playback.target;
    auto& backend = playback.backend;
    auto const clientFormat = playback.requireOpen();
    auto const endpointIoCounts = playback.endpointIoCounts();

    target.supplyPositionFrames(7);
    backend.start();
    requirePositionAdvanced(target, 7);

    // Pause records intent synchronously; retiring the run need not wait for
    // the worker to apply the native pause edge.
    backend.pause();

    auto const requireRestartProgress = [&]
    {
      target.supplyPositionFrames(13);
      backend.start();
      requirePositionAdvanced(target, 13);
    };

    auto const requireRetainedRestart = [&]
    {
      requireRestartProgress();
      backend.stop();
      CHECK(playback.endpointIoCounts() == endpointIoCounts);
    };

    SECTION("restart on the retained stream after stop")
    {
      backend.stop();
      requireRetainedRestart();
    }

    SECTION("restart after the stop and flush sequence used by a paused seek")
    {
      backend.stop();
      backend.flush();
      requireRetainedRestart();
    }

    SECTION("restart after reopening the same endpoint at a different address")
    {
      REQUIRE(playback.pcmProbe.successfulOpens == 1U);
      CHECK(playback.pcmProbe.lastOpenedAddress == kPcmAddress);
      CHECK(std::ranges::contains(playback.opensAtResolve, 0U));
      CHECK(std::ranges::contains(playback.opensAtResolve, 1U));
      auto const resolveCount = playback.opensAtResolve.size();
      CHECK(playback.requireSink().name == kEndpointName);
      CHECK(playback.requireSink().objectPath == kRouteKey);

      backend.close();
      CHECK(playback.graph == flow::Graph{});
      playback.optEndpoint->address = kMovedPcmAddress;
      playback.script.info.card = 7;
      // Use the label from revalidation, not the selection or pre-open scan.
      playback.pcmProbe.afterOpen = [&playback] { playback.optEndpoint->displayName = kMovedEndpointName; };
      auto const reopenedClientFormat = playback.requireOpen();
      CHECK(reopenedClientFormat == clientFormat);
      CHECK(playback.pcmProbe.lastOpenedAddress == kMovedPcmAddress);
      REQUIRE(playback.opensAtResolve.size() > resolveCount);
      CHECK(playback.opensAtResolve[resolveCount] == 1U);
      CHECK(std::ranges::contains(playback.opensAtResolve, 2U));
      CHECK((target.routeAnchors() == std::vector<std::string>{kRouteKey, kRouteKey}));
      CHECK(std::ranges::any_of(playback.graph.connections, &flow::Connection::isActive));
      CHECK(playback.requireSink().name == kMovedEndpointName);
      CHECK(playback.requireSink().objectPath == kRouteKey);
      requireRestartProgress();
    }
  }

  TEST_CASE("AlsaExclusiveBackend - graph observer close retires the opening route")
  {
    auto const reopenSameTarget = GENERATE(false, true);
    CAPTURE(reopenSameTarget);
    auto playback = PlaybackFixture{};
    auto optAnchorCountBeforeClose = std::optional<std::size_t>{};
    bool reopened = false;
    auto const closeOnActiveGraph = [&](flow::Graph const& graph)
    {
      if (!optAnchorCountBeforeClose && std::ranges::any_of(graph.connections, &flow::Connection::isActive))
      {
        optAnchorCountBeforeClose = playback.target.routeAnchors().size();
        playback.backend.close();

        if (reopenSameTarget)
        {
          reopened = playback.backend.open(kPlaybackFormat, playback.target).has_value();
        }
      }
    };
    auto const observation = playback.registry.subscribe(kRouteKey, closeOnActiveGraph);

    playback.requireOpen();
    REQUIRE(optAnchorCountBeforeClose == 1U);
    REQUIRE(reopened == reopenSameTarget);
    CHECK(playback.target.routeAnchors().size() == (reopened ? 2U : 1U));
  }

  TEST_CASE("AlsaExclusiveBackend - mute set by the route-ready callback survives initial graph delivery")
  {
    auto playback = PlaybackFixture{};
    bool muteAccepted = false;
    playback.target.setRouteReadyCallback([&]
                                          { muteAccepted = playback.backend.set(props::kMuted, true).has_value(); });

    playback.requireOpen();
    REQUIRE(muteAccepted);
    CHECK(playback.requireSink().isMuted);
  }

  TEST_CASE("AlsaExclusiveBackend - only current discovery and matching native PCM INFO admit playback")
  {
    auto playback = PlaybackFixture{};
    bool expectOpen = false;

    SECTION("matching playback card and nonzero device")
    {
      expectOpen = true;
    }

    SECTION("the stable key moves to a different address after PCM open")
    {
      playback.pcmProbe.afterOpen = [&playback]
      {
        playback.optEndpoint = detail::AlsaResolvedPcm{.address = kMovedPcmAddress, .displayName = kMovedEndpointName};
      };
    }

    SECTION("the stable key no longer resolves after PCM open")
    {
      playback.pcmProbe.afterOpen = [&playback] { playback.optEndpoint.reset(); };
    }

    SECTION("failed INFO with otherwise matching metadata")
    {
      playback.script.info.status = -EIO;
    }

    SECTION("negative card number")
    {
      playback.script.info.card = -1;
    }

    SECTION("capture stream at the matching card and device")
    {
      playback.script.info.stream = SND_PCM_STREAM_CAPTURE;
    }

    SECTION("different card with the same device number")
    {
      playback.script.info.card = 5;
    }

    SECTION("same card but different device")
    {
      playback.script.info.device = 7;
    }

    bool sawNumericGraph = false;
    auto const numericSub = playback.registry.subscribe(
      kPcmAddress,
      [&](flow::Graph const& graph)
      { sawNumericGraph = sawNumericGraph || std::ranges::any_of(graph.connections, &flow::Connection::isActive); });
    auto const openedRes = playback.backend.open(kPlaybackFormat, playback.target);

    REQUIRE(playback.pcmProbe.successfulOpens == 1U);
    CHECK(std::ranges::contains(playback.opensAtResolve, 1U));
    CHECK_FALSE(sawNumericGraph);

    if (!playback.pcmProbe.afterOpen)
    {
      CHECK(playback.script.info.reads.load() > 0U);
    }

    if (expectOpen)
    {
      REQUIRE(openedRes);
      CHECK(playback.sawActiveGraph);
      CHECK(playback.target.routeAnchors() == std::vector<std::string>{kRouteKey});
    }
    else
    {
      REQUIRE_FALSE(openedRes);
      CHECK(openedRes.error().error.code == Error::Code::DeviceNotFound);
      CHECK(openedRes.error().cause == BackendOpenFailure::Cause::OutputFailure);
      CHECK(playback.pcmProbe.hwParamsQueries.load() == 0U);
      CHECK(playback.mixerStatePtr->openCount == 0U);
      CHECK_FALSE(playback.backend.queryProperty(PropertyId::Volume).isAvailable);

      playback.backend.start();
      playback.backend.stop();
      CHECK_FALSE(playback.sawActiveGraph);
      CHECK(playback.target.routeAnchors().empty());
      // Even if a worker never runs, stop would prepare an incorrectly retained PCM.
      CHECK(playback.pcmProbe.ownerPrepares == 0U);
      CHECK(playback.target.counts().renderCalls == 0U);
    }
  }

  TEST_CASE("AlsaExclusiveBackend - prewarm caches only admitted client modes without endpoint I/O")
  {
    auto playback = PlaybackFixture{};
    playback.script.requireS32 = true;
    auto& mixer = *playback.mixerStatePtr;
    mixer.hardwareElements.push_back({.id = {.name = "PCM", .index = 0U}});

    SECTION("a readable mixer cannot rescue the disconnected PCM")
    {
      mixer.beforeRefresh = [&playback] { playback.script.info.status = -ENODEV; };
    }

    SECTION("a failed mixer refresh cannot admit software fallback on the disconnected PCM")
    {
      mixer.beforeRefresh = [&playback] { playback.script.info.status = -ENODEV; };
      mixer.refreshSucceeds = false;
    }

    SECTION("no mixer handle cannot admit software fallback on the disconnected PCM")
    {
      // Admission INFO already matched when negotiation began. The fake mixer open then returns no I/O.
      playback.script.optHwParamsStatusOnDisconnect = 0;
      mixer.openSucceeds = false;
    }

    auto const requireHint = [&](SampleEncoding encoding)
    {
      auto const endpointIoCounts = playback.endpointIoCounts();
      auto const optHint = playback.backend.prewarmFormatHint(kPlaybackFormat);
      REQUIRE(optHint);
      CHECK(optHint->encoding == encoding);
      CHECK(playback.endpointIoCounts() == endpointIoCounts);
      return *optHint;
    };
    auto const policyHint = requireHint(SampleEncoding::Signed16Le);

    auto const rejected = playback.backend.open(kPlaybackFormat, playback.target);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().error.code == Error::Code::DeviceNotFound);
    CHECK(rejected.error().cause == BackendOpenFailure::Cause::OutputFailure);
    CHECK(playback.pcmProbe.hwParamsQueries.load() > 0U);
    CHECK(mixer.openCount == 1U);
    CHECK(mixer.refreshCount == (mixer.openSucceeds ? 1U : 0U));
    CHECK(mixer.inspectCount == (mixer.openSucceeds && mixer.refreshSucceeds ? 1U : 0U));
    CHECK(mixer.closeCount == (mixer.openSucceeds ? 1U : 0U));
    CHECK_FALSE(playback.backend.queryProperty(PropertyId::Volume).isAvailable);
    CHECK_FALSE(playback.sawActiveGraph);
    CHECK(playback.graph == flow::Graph{});
    CHECK(playback.target.routeAnchors().empty());
    playback.backend.start();
    playback.backend.stop();
    CHECK(playback.pcmProbe.ownerPrepares == 0U);
    CHECK(playback.target.counts().renderCalls == 0U);
    CHECK(requireHint(SampleEncoding::Signed16Le) == policyHint);

    mixer.beforeRefresh = {};
    mixer.refreshSucceeds = true;
    mixer.openSucceeds = true;
    playback.script.optHwParamsStatusOnDisconnect.reset();
    playback.script.info.status = 0;
    auto const clientFormat = playback.requireOpen();
    REQUIRE(clientFormat.encoding == SampleEncoding::Signed32Le);
    CHECK(requireHint(SampleEncoding::Signed32Le) == clientFormat);
  }

  TEST_CASE("AlsaExclusiveBackend - only admitted hardware controls replace cached software gain")
  {
    auto playback = PlaybackFixture{};
    auto& backend = playback.backend;
    auto& mixer = *playback.mixerStatePtr;
    playback.requireOpen();
    REQUIRE(backend.queryProperty(PropertyId::Volume).isAvailable);
    REQUIRE_FALSE(backend.queryProperty(PropertyId::Volume).isHardwareAssisted);
    CHECK(playback.readVolume() == 1.0F);
    REQUIRE(backend.set(props::kVolume, 0.25F));
    REQUIRE(playback.readVolume() == 0.25F);
    mixer.hardwareElements.push_back({.id = {.name = "PCM", .index = 0U}, .rawLevels = {75L}});
    float expectedSoftwareGain = 1.0F;

    SECTION("late PCM rejection keeps the prior gain")
    {
      auto const inspections = mixer.inspectCount;
      auto const closes = mixer.closeCount;
      mixer.beforeRefresh = [&playback] { playback.script.info.status = -ENODEV; };
      playback.sawActiveGraph = false;

      auto const rejected = backend.open(kPlaybackFormat, playback.target);
      REQUIRE_FALSE(rejected);
      CHECK(rejected.error().error.code == Error::Code::DeviceNotFound);
      CHECK(rejected.error().cause == BackendOpenFailure::Cause::OutputFailure);
      CHECK(mixer.inspectCount > inspections);
      CHECK(mixer.closeCount == closes + 1U);
      CHECK_FALSE(backend.queryProperty(PropertyId::Volume).isAvailable);
      CHECK_FALSE(playback.sawActiveGraph);
      CHECK(playback.target.routeAnchors() == std::vector<std::string>{kRouteKey});

      mixer.beforeRefresh = {};
      playback.script.info.status = 0;
      expectedSoftwareGain = 0.25F;
    }

    SECTION("successful hardware admission resets the fallback to unity")
    {
      mixer.optHardwareMuted = true;
      playback.requireOpen();
      REQUIRE(backend.queryProperty(PropertyId::Volume).isHardwareAssisted);
      // Read the initial graph before a property read can refresh and republish it.
      auto const& sink = playback.requireSink();
      CHECK(sink.isMuted);
      CHECK(sink.hardwareVolumeNotUnity);
      CHECK_FALSE(sink.softwareVolumeNotUnity);
      CHECK(playback.readVolume() == 0.75F);
    }

    mixer.hardwareElements.clear();
    playback.requireOpen();
    REQUIRE(backend.queryProperty(PropertyId::Volume).isAvailable);
    REQUIRE_FALSE(backend.queryProperty(PropertyId::Volume).isHardwareAssisted);
    auto const& sink = playback.requireSink();
    CHECK(sink.minSoftwareGain == expectedSoftwareGain);
    CHECK(sink.maxSoftwareGain == expectedSoftwareGain);
    CHECK(playback.readVolume() == expectedSoftwareGain);
    CHECK(mixer.writeCount == 0U);
  }

  TEST_CASE("AlsaExclusiveBackend - an exact HW refusal remains track-incompatible only while connected")
  {
    auto playback = PlaybackFixture{};

    SECTION("the PCM retains its matching address after rejecting the exact rate")
    {
      playback.script.rateRefusal = RateRefusal::Connected;
    }

    SECTION("the PCM disconnects while rejecting the exact rate")
    {
      playback.script.rateRefusal = RateRefusal::Disconnect;
    }

    auto const openedRes = playback.backend.open(kPlaybackFormat, playback.target);

    REQUIRE(playback.pcmProbe.successfulOpens == 1U);
    REQUIRE(playback.script.rateRefusals == 1U);
    CHECK(playback.script.info.reads.load() >= 2U); // Admission before negotiation and live recheck after refusal.
    REQUIRE_FALSE(openedRes);

    if (playback.script.rateRefusal == RateRefusal::Connected)
    {
      CHECK(openedRes.error().error.code == Error::Code::FormatRejected);
      CHECK(openedRes.error().cause == BackendOpenFailure::Cause::TrackRouteIncompatible);
    }
    else
    {
      CHECK(openedRes.error().error.code == Error::Code::DeviceNotFound);
      CHECK(openedRes.error().cause == BackendOpenFailure::Cause::OutputFailure);
    }

    CHECK_FALSE(playback.sawActiveGraph);
    CHECK(playback.target.routeAnchors().empty());
  }

  TEST_CASE("AlsaExclusiveBackend - failed HW initialization retains its output diagnosis after disconnect")
  {
    auto playback = PlaybackFixture{};
    playback.script.optHwParamsStatusOnDisconnect = -EIO;
    auto const opened = playback.backend.open(kPlaybackFormat, playback.target);

    REQUIRE(playback.script.info.status == -ENODEV);
    REQUIRE_FALSE(opened);
    CHECK(opened.error().cause == BackendOpenFailure::Cause::OutputFailure);
    CHECK(opened.error().error.code == Error::Code::InitFailed);
    CHECK(playback.mixerStatePtr->openCount == 0U);
    CHECK_FALSE(playback.sawActiveGraph);
    CHECK(playback.target.routeAnchors().empty());
  }

  TEST_CASE("AlsaExclusiveBackend - a legacy numeric ID is unavailable before native PCM open")
  {
    auto pcmProbe = PcmProbe{};
    auto const guard = observePcm(pcmProbe);
    auto target = RecordingRenderTarget{};
    auto const device = Device{
      .id = DeviceId{"hw:2,0"},
      .displayName = "Legacy ALSA endpoint",
      .description = "not-a-pcm-address",
      .backendId = kBackendAlsa,
    };
    auto backend = AlsaExclusiveBackend{device, kProfileExclusive};

    auto const openedRes = backend.open(kPlaybackFormat, target);

    REQUIRE_FALSE(openedRes);
    CHECK(openedRes.error().error.code == Error::Code::DeviceNotFound);
    CHECK(openedRes.error().cause == BackendOpenFailure::Cause::OutputFailure);
    CHECK(pcmProbe.openAttempts.load() == 0U);
    CHECK(target.routeAnchors().empty());
    backend.start();
    backend.stop();
    CHECK(target.counts().renderCalls == 0U);
  }

  TEST_CASE("AlsaExclusiveBackend - PCM recovery advances playback after a recoverable availability error",
            "[concurrency]")
  {
    auto fault = PcmFault{};
    std::uint32_t expectedResumes = 0;
    std::uint32_t expectedPrepares = 0;
    std::uint32_t expectedUnderruns = 0;

    SECTION("suspend without resume support falls back to prepare")
    {
      expectedResumes = 1;
      expectedPrepares = 1;
    }

    SECTION("suspend resumes successfully after one busy response")
    {
      fault.resumeInitiallyBusy = true;
      fault.resumeResult = 0;
      expectedResumes = 2;
    }

    SECTION("availability temporarily busy")
    {
      fault.availError = -EAGAIN;
    }

    SECTION("availability interrupted")
    {
      fault.availError = -EINTR;
    }

    SECTION("underrun is reported and prepared once")
    {
      fault.availError = -EPIPE;
      expectedPrepares = 1;
      expectedUnderruns = 1;
    }

    SECTION("underrun prepare retries busy and interrupted calls before succeeding")
    {
      fault.availError = -EPIPE;
      fault.prepareInitiallyTransient = true;
      expectedPrepares = 3;
      expectedUnderruns = 1;
    }

    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    playback.target.supplyPositionFrames(13);
    playback.backend.start();
    requirePositionAdvanced(playback.target, 13);
    playback.backend.stop();
    CHECK(fault.availCalls >= 2);
    CHECK(fault.resumeCalls == expectedResumes);
    CHECK(fault.prepareCalls == expectedPrepares);
    CHECK(fault.nativePrepareCalls == (expectedPrepares != 0 ? 1U : 0U));
    CHECK(playback.target.counts().underruns == expectedUnderruns);
    CHECK(playback.target.counts().backendErrors == 0);
  }

  TEST_CASE("AlsaExclusiveBackend - PCM recovery reports a terminal error once and retires the worker", "[concurrency]")
  {
    auto fault = PcmFault{};

    SECTION("suspend fallback prepare failed")
    {
      fault.prepareError = -EIO;
    }

    SECTION("underrun prepare failed")
    {
      fault.availError = -EPIPE;
      fault.prepareError = -EIO;
    }

    SECTION("I/O error")
    {
      fault.availError = -EIO;
    }

    SECTION("file descriptor in bad state")
    {
      fault.availError = -EBADFD;
    }

    SECTION("device gone")
    {
      fault.availError = -ENODEV;
    }

    SECTION("invalid file descriptor")
    {
      fault.availError = -EBADF;
    }

    auto const exited = fault.exited.get_future();
    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    // Let a buggy worker drain real PCM on a second attempt instead of busy-looping.
    playback.target.drainWhenEmpty();
    playback.backend.start();
    REQUIRE(exited.wait_for(kCallbackTimeout) == std::future_status::ready);
    // The wait proves natural retirement; join before reading worker-owned counters.
    playback.backend.stop();
    CHECK(fault.availCalls == 1);
    CHECK(fault.resumeCalls == (fault.availError == -ESTRPIPE ? 1U : 0U));
    CHECK(fault.prepareCalls == (fault.prepareError != 0 ? 1U : 0U));
    CHECK(playback.target.counts().underruns == (fault.availError == -EPIPE ? 1U : 0U));
    REQUIRE(playback.target.counts().backendErrors == 1);
    auto const optObservation = playback.target.waitForObservation();
    REQUIRE(optObservation);
    REQUIRE(optObservation->optBackendError);
    CHECK_FALSE(optObservation->optBackendError->empty());
  }

  TEST_CASE("AlsaExclusiveBackend - PCM recovery stops while resume keeps returning EAGAIN", "[concurrency]")
  {
    auto fault = PcmFault{};
    fault.resumeResult = -EAGAIN;
    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    playback.backend.start();
    REQUIRE(fault.retrying.try_acquire_for(kCallbackTimeout));
    playback.backend.stop();
    CHECK(fault.resumeCalls < kRecoveryRetryGuard);
    CHECK(fault.prepareCalls == 0);
    CHECK(playback.target.counts().backendErrors == 0);
  }

  TEST_CASE("AlsaExclusiveBackend - PCM transfer rejection terminates without crediting rendered input",
            "[concurrency]")
  {
    auto fault = PcmFault{};
    fault.availError = 0;

    SECTION("I/O error")
    {
      fault.transfer.commitError = -EIO;
    }

    SECTION("interrupted commit")
    {
      fault.transfer.commitError = -EINTR;
    }

    SECTION("temporarily busy commit")
    {
      fault.transfer.commitError = -EAGAIN;
    }

    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    playback.target.supplyPositionFrames(13);
    playback.target.drainWhenEmpty();
    auto const exited = fault.exited.get_future();
    playback.backend.start();
    REQUIRE(exited.wait_for(kCallbackTimeout) == std::future_status::ready);
    playback.backend.stop();
    CHECK(playback.target.counts().renderCalls == 1);
    CHECK(fault.transfer.nonemptyCommits == 1);
    CHECK(fault.transfer.acceptedCommits == 0);
    CHECK(playback.target.counts().positionCallbacks == 0);
    CHECK(playback.target.counts().backendErrors == 1);
  }

  TEST_CASE("AlsaExclusiveBackend - PCM transfer retries prepared controls without consuming more input",
            "[concurrency]")
  {
    auto fault = PcmFault{};
    fault.availError = 0;

    SECTION("availability temporarily busy")
    {
      fault.transfer.interrupt = TransientControl::Availability;
    }

    SECTION("start interrupted")
    {
      fault.transfer.interrupt = TransientControl::Start;
      fault.transfer.controlError = -EINTR;
    }

    SECTION("availability suspended with retained frames")
    {
      fault.transfer.interrupt = TransientControl::Availability;
      fault.transfer.controlError = -ESTRPIPE;
    }

    SECTION("start suspended with retained frames")
    {
      fault.transfer.interrupt = TransientControl::Start;
      fault.transfer.controlError = -ESTRPIPE;
    }

    // The private PCM stays PREPARED. Inject successful resume without a
    // kernel suspend, preserving the real commit and its single position credit.
    fault.resumeResult = 0;
    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    requireExplicitPcmStart();
    fault.transfer.target = &playback.target;
    playback.target.supplyPositionFrames(13);
    playback.target.drainWhenEmpty();
    auto const exited = fault.exited.get_future();
    playback.backend.start();
    REQUIRE(exited.wait_for(kCallbackTimeout) == std::future_status::ready);
    playback.backend.stop();
    auto const interruptedQuery = fault.transfer.interrupt == TransientControl::Availability;
    CHECK(fault.transfer.preparedQueries >= (interruptedQuery ? 2U : 1U));
    CHECK(fault.transfer.startCalls == (interruptedQuery ? 1U : 2U));
    CHECK(fault.transfer.successfulStarts == 1);
    CHECK(fault.transfer.renderCallsAtStart == 1);
    CHECK(fault.resumeCalls == (fault.transfer.controlError == -ESTRPIPE ? 1U : 0U));
    CHECK(fault.prepareCalls == 0);
    CHECK(fault.transfer.nonemptyCommits == 1);
    CHECK(fault.transfer.acceptedCommits == 1);
    CHECK(playback.target.counts().backendErrors == 0);
    REQUIRE(playback.target.counts().positionCallbacks == 1);
    requirePositionAdvanced(playback.target, 13);
  }

  TEST_CASE("AlsaExclusiveBackend - pause and resume retain a prepared commit before the first start", "[concurrency]")
  {
    auto pause = PauseHandshake{};
    auto fault = PcmFault{};
    fault.availError = 0;
    fault.pauseAtCommit = &pause;
    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    requireExplicitPcmStart();
    ::snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);
    REQUIRE(::snd_pcm_hw_params_current(registration().pcm.load(), params) == 0);
    REQUIRE(::snd_pcm_hw_params_can_pause(params) == 1);
    fault.transfer.target = &playback.target;
    playback.target.supplyPositionFrames(13);
    playback.target.drainWhenEmpty();
    auto const exited = fault.exited.get_future();
    playback.backend.start();
    REQUIRE(pause.readyToPause.try_acquire_for(kCallbackTimeout));
    playback.backend.pause();
    pause.pauseRequested.release();
    REQUIRE(pause.pauseObserved.try_acquire_for(kCallbackTimeout));
    playback.backend.resume();
    REQUIRE(exited.wait_for(kCallbackTimeout) == std::future_status::ready);
    playback.backend.stop();
    CHECK(fault.prepareCalls == 0);
    CHECK(fault.transfer.nonemptyCommits == 1);
    CHECK(fault.transfer.acceptedCommits == 1);
    CHECK(fault.transfer.successfulStarts == 1);
    CHECK(fault.transfer.renderCallsAtStart == 1);
    CHECK(playback.target.counts().backendErrors == 0);
    REQUIRE(playback.target.counts().positionCallbacks == 1);
    requirePositionAdvanced(playback.target, 13);
  }

  TEST_CASE("AlsaExclusiveBackend - PCM readiness handles an error state with short positive availability",
            "[concurrency]")
  {
    auto fault = PcmFault{};
    fault.availError = 0;
    fault.resumeResult = 0;
    auto state = SND_PCM_STATE_XRUN;

    SECTION("underrun")
    {
      state = SND_PCM_STATE_XRUN;
    }

    SECTION("suspended")
    {
      state = SND_PCM_STATE_SUSPENDED;
    }

    SECTION("disconnected")
    {
      state = SND_PCM_STATE_DISCONNECTED;
    }

    fault.optShortReadState = state;
    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    playback.target.supplyPositionFrames(13);
    playback.target.drainWhenEmpty();
    auto const exited = fault.exited.get_future();
    playback.backend.start();
    REQUIRE(exited.wait_for(kCallbackTimeout) == std::future_status::ready);
    playback.backend.stop();
    CHECK_FALSE(fault.optShortReadState);
    CHECK(fault.prepareCalls == (state == SND_PCM_STATE_XRUN ? 1U : 0U));
    CHECK(playback.target.counts().underruns == (state == SND_PCM_STATE_XRUN ? 1U : 0U));
    CHECK(fault.resumeCalls == (state == SND_PCM_STATE_SUSPENDED ? 1U : 0U));

    if (state == SND_PCM_STATE_DISCONNECTED)
    {
      CHECK(fault.availCalls == 1);
      CHECK(playback.target.counts().renderCalls == 0);
      CHECK(playback.target.counts().backendErrors == 1);
    }
    else
    {
      CHECK(playback.target.counts().backendErrors == 0);
      requirePositionAdvanced(playback.target, 13);
    }
  }

  TEST_CASE("AlsaExclusiveBackend - PCM readiness retires a failed or cancelled control without more input",
            "[concurrency]")
  {
    auto pause = PauseHandshake{};
    auto running = RunningFailure{};
    auto fault = PcmFault{};
    fault.availError = 0;
    fault.runningFailure = &running;

    SECTION("running PCM wait fails after short availability")
    {
      running.pause = nullptr;
    }

    SECTION("native unpause and fallback prepare both fail")
    {
      running.pause = &pause;
      fault.prepareError = -EIO;
    }

    SECTION("stop cancels fallback prepare while it keeps returning EAGAIN")
    {
      running.pause = &pause;
      fault.prepareError = -EAGAIN;
    }

    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    requireExplicitPcmStart();
    fault.transfer.target = &playback.target;
    playback.target.supplyPositionFrames(13);
    auto const exited = fault.exited.get_future();
    playback.backend.start();

    if (running.pause != nullptr)
    {
      REQUIRE(pause.readyToPause.try_acquire_for(kCallbackTimeout));
      playback.backend.pause();
      pause.pauseRequested.release();
      REQUIRE(pause.pauseObserved.try_acquire_for(kCallbackTimeout));
      playback.backend.resume();
    }

    bool const cancelPrepare = fault.prepareError == -EAGAIN;

    if (cancelPrepare)
    {
      REQUIRE(fault.retrying.try_acquire_for(kCallbackTimeout));
    }
    else
    {
      REQUIRE(exited.wait_for(kCallbackTimeout) == std::future_status::ready);
    }

    playback.backend.stop();
    REQUIRE(running.optAvailCallsAtFailure);
    CHECK(fault.availCalls == *running.optAvailCallsAtFailure);

    if (cancelPrepare)
    {
      CHECK(fault.prepareCalls >= 2);
      CHECK(fault.prepareCalls < kRecoveryRetryGuard);
    }
    else
    {
      CHECK(fault.prepareCalls == (running.pause != nullptr ? 1U : 0U));
    }

    CHECK(fault.nativePrepareCalls == 0);
    CHECK(fault.transfer.successfulStarts == 1);
    CHECK(playback.target.counts().renderCalls == 1);
    CHECK(playback.target.counts().backendErrors == (cancelPrepare ? 0U : 1U));
    REQUIRE(playback.target.counts().positionCallbacks == 1);
    requirePositionAdvanced(playback.target, 13);
  }

  TEST_CASE("AlsaExclusiveBackend - PCM transfer recovers from a rejected commit and credits only later input",
            "[concurrency]")
  {
    auto fault = PcmFault{};
    fault.availError = 0;
    fault.transfer.commitError = -ESTRPIPE;
    std::uint32_t expectedUnderruns = 0;
    std::uint32_t expectedResumes = 1;
    std::uint32_t expectedPrepares = 0;

    SECTION("suspended commit resumes successfully")
    {
      fault.resumeResult = 0;
    }

    SECTION("underrun on commit requires prepare")
    {
      fault.transfer.commitError = -EPIPE;
      expectedUnderruns = 1;
      expectedResumes = 0;
      expectedPrepares = 1;
    }

    SECTION("suspended commit falls back to prepare when resume is unsupported")
    {
      fault.resumeResult = -ENOSYS;
      expectedPrepares = 1;
    }

    auto const guard = arm(fault);
    auto playback = PlaybackFixture{};
    playback.requireOpen();
    playback.target.supplyPositionFrames(13, 29);
    playback.target.drainWhenEmpty();
    auto const exited = fault.exited.get_future();
    playback.backend.start();
    REQUIRE(exited.wait_for(kCallbackTimeout) == std::future_status::ready);
    playback.backend.stop();
    CHECK(playback.target.counts().underruns == expectedUnderruns);
    CHECK(fault.resumeCalls == expectedResumes);
    CHECK(fault.prepareCalls == expectedPrepares);
    CHECK(fault.nativePrepareCalls == expectedPrepares);
    CHECK(fault.transfer.nonemptyCommits == 2);
    CHECK(fault.transfer.acceptedCommits == 1);
    CHECK(playback.target.counts().backendErrors == 0);
    REQUIRE(playback.target.counts().positionCallbacks == 1);
    requirePositionAdvanced(playback.target, 29);
  }
} // namespace ao::audio::backend::test
