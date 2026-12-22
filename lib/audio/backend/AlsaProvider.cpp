// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"

#include "audio/backend/AlsaProvider.h"

#include "audio/backend/AlsaExclusiveBackend.h"
#include "audio/backend/detail/AlsaDeviceDiscovery.h"
#include "audio/backend/detail/AlsaGraphRegistry.h"
#include "audio/backend/detail/AlsaNativeMonitor.h"
#include "audio/backend/detail/AlsaProviderMonitorHooks.h"
#include "audio/backend/detail/BackendDeviceRegistry.h"
#include "audio/backend/detail/BackendObserverDispatcher.h"
#include <ao/Contract.h>
// Preload Asio's GCC TSan fence guard before including Asio.
#include <ao/async/detail/BoostAsioTsanPrelude.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/Device.h>
#include <ao/audio/flow/Graph.h>
#include <ao/utility/CallbackStackScope.h>
#include <ao/utility/ScopedRegistration.h>
#include <ao/utility/ThreadName.h>

#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>
#include <gsl-lite/gsl-lite.hpp>

#pragma GCC diagnostic pop

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stop_token>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::audio::backend
{
  namespace
  {
    constexpr auto kUdevRetryDelay = std::chrono::milliseconds{10};
    constexpr auto kCatalogRecoveryInterval = std::chrono::seconds{2};

    void invokeHook(std::function<void()> const& hook, char const* const context) noexcept
    {
      if (!hook)
      {
        return;
      }

      try
      {
        hook();
      }
      catch (...)
      {
        AO_FATAL_EXCEPTION(std::current_exception(), context);
      }
    }

    struct AlsaMonitorState final
    {
      std::shared_ptr<detail::BackendDeviceRegistry> deviceRegistryPtr;
      std::shared_ptr<detail::AlsaProviderMonitorHooks> monitorHooksPtr;
      std::counting_semaphore<> refreshSignal{0};
      std::atomic<bool> shutdownRequested{false};

      AlsaMonitorState(std::shared_ptr<detail::BackendDeviceRegistry> registryPtr,
                       std::shared_ptr<detail::AlsaProviderMonitorHooks> hooksPtr)
        : deviceRegistryPtr{std::move(registryPtr)}, monitorHooksPtr{std::move(hooksPtr)}
      {
        deviceRegistryPtr->publish(enumerateDevices());
      }

      ~AlsaMonitorState()
      {
        requestShutdown();

        if (monitorHooksPtr)
        {
          invokeHook(monitorHooksPtr->onMonitorStateDestroyed, "ALSA monitor destruction observer");
        }
      }

      AlsaMonitorState(AlsaMonitorState const&) = delete;
      AlsaMonitorState& operator=(AlsaMonitorState const&) = delete;
      AlsaMonitorState(AlsaMonitorState&&) = delete;
      AlsaMonitorState& operator=(AlsaMonitorState&&) = delete;

      std::vector<Device> enumerateDevices() const
      {
        if (monitorHooksPtr && monitorHooksPtr->enumerateDevices)
        {
          return monitorHooksPtr->enumerateDevices();
        }

        return detail::enumerateAlsaPlaybackDevices();
      }

      bool isStopping(std::stop_token const& stopToken) const noexcept
      {
        return stopToken.stop_requested() || shutdownRequested.load(std::memory_order_acquire);
      }

      void refresh(std::stop_token const& stopToken, bool const onlyIfChanged = false)
      {
        if (isStopping(stopToken))
        {
          return;
        }

        auto devices = enumerateDevices();

        if (isStopping(stopToken))
        {
          return;
        }

        if (!onlyIfChanged || devices != deviceRegistryPtr->snapshot())
        {
          deviceRegistryPtr->publish(std::move(devices));
        }

        if (!isStopping(stopToken) && monitorHooksPtr)
        {
          invokeHook(monitorHooksPtr->onRefreshComplete, "ALSA monitor refresh observer");
        }
      }

      void injectedMonitorLoop(std::stop_token const& stopToken)
      {
        while (!isStopping(stopToken))
        {
          refreshSignal.acquire();
          refresh(stopToken);
        }
      }

      void nativeMonitorLoop(std::stop_token const& stopToken,
                             int const fd,
                             std::function_ref<boost::system::error_code()> receiveDevice)
      {
        namespace asio = boost::asio;
        struct Reactor final
        {
          asio::io_context context;
          asio::posix::stream_descriptor events{context};
        };

        auto optReactor = std::optional<Reactor>{};

        try
        {
          optReactor.emplace();
        }
        catch (boost::system::system_error const&)
        {
          // Asio has no error_code overload for reactor creation (e.g. out of fds).
          return;
        }

        auto& [context, events] = *optReactor;
        // libudev owns the fd. Asio only waits for readiness; it must neither read nor close it.
        auto const detachDescriptor = gsl_lite::finally([&events] { std::ignore = events.release(); });

        auto ec = boost::system::error_code{};
        std::ignore = events.assign(fd, ec);

        if (ec)
        {
          return;
        }

        auto const interrupt = std::stop_callback{stopToken, [&context] { context.stop(); }};

        // Cover changes between the initial catalog and enabling reception.
        refresh(stopToken, true);
        auto const onReady = [&](this auto const& next, boost::system::error_code const& error) -> void
        {
          if (error || isStopping(stopToken))
          {
            return;
          }

          if (auto const receiveError = receiveDevice(); !receiveError)
          {
            refresh(stopToken);
          }
          else
          {
            if (receiveError == asio::error::no_buffer_space)
            {
              refresh(stopToken, true); // Lost events, not the monitor.
            }
            else if (receiveError != asio::error::interrupted && receiveError != asio::error::try_again)
            {
              return;
            }

            std::ignore = refreshSignal.try_acquire_for(kUdevRetryDelay);
          }

          if (!isStopping(stopToken))
          {
            events.async_wait(asio::posix::stream_descriptor::wait_read, next);
          }
        };

        events.async_wait(asio::posix::stream_descriptor::wait_read, onReady);
        context.run();
      }

      void monitorLoop(std::stop_token const& stopToken)
      {
        bool const hasInjectedSource = monitorHooksPtr && monitorHooksPtr->openNativeSource;

        if (monitorHooksPtr && monitorHooksPtr->enumerateDevices && !hasInjectedSource)
        {
          injectedMonitorLoop(stopToken);
          return;
        }

        if (hasInjectedSource)
        {
          if (auto const optSource = monitorHooksPtr->openNativeSource(); optSource)
          {
            nativeMonitorLoop(stopToken, optSource->fd, optSource->receiveDevice);
          }
        }
        else if (auto const monitor = detail::openAlsaNativeMonitor(); monitor)
        {
          nativeMonitorLoop(stopToken, monitor->fd, [&monitor] { return monitor->receiveDevice(); });
        }

        // The native monitor has been released. Keep discovery current without
        // opening a PCM or changing routing, even when udev cannot deliver events.
        while (!isStopping(stopToken))
        {
          refresh(stopToken, true);

          if (isStopping(stopToken))
          {
            return;
          }

          auto const deadline = monitorHooksPtr && monitorHooksPtr->recoveryWaitDeadline
                                  ? monitorHooksPtr->recoveryWaitDeadline()
                                  : std::chrono::steady_clock::now() + kCatalogRecoveryInterval;
          bool const signaled = refreshSignal.try_acquire_until(deadline);

          if (monitorHooksPtr && monitorHooksPtr->onRecoveryWaitComplete)
          {
            monitorHooksPtr->onRecoveryWaitComplete(signaled);
          }
        }
      }

      void requestRefresh() noexcept
      {
        if (!shutdownRequested.load(std::memory_order_acquire))
        {
          refreshSignal.release();
        }
      }

      void requestShutdown() noexcept
      {
        if (!shutdownRequested.exchange(true, std::memory_order_acq_rel))
        {
          refreshSignal.release();
        }
      }
    };

    class AlsaProviderControl final : public std::enable_shared_from_this<AlsaProviderControl>
    {
    public:
      explicit AlsaProviderControl(std::shared_ptr<detail::AlsaProviderMonitorHooks> monitorHooksPtr)
        : _dispatcherPtr{std::make_shared<detail::BackendObserverDispatcher>()}
        , _deviceRegistryPtr{std::make_shared<detail::BackendDeviceRegistry>(_dispatcherPtr)}
        , _graphRegistryPtr{std::make_shared<detail::AlsaGraphRegistry>(_dispatcherPtr)}
        , _monitorStatePtr{std::make_shared<AlsaMonitorState>(_deviceRegistryPtr, std::move(monitorHooksPtr))}
      {
      }

      ~AlsaProviderControl() = default;

      AlsaProviderControl(AlsaProviderControl const&) = delete;
      AlsaProviderControl& operator=(AlsaProviderControl const&) = delete;
      AlsaProviderControl(AlsaProviderControl&&) = delete;
      AlsaProviderControl& operator=(AlsaProviderControl&&) = delete;

      void startMonitor()
      {
        if (auto const weakStatePtr = std::weak_ptr{_monitorStatePtr}; _monitorStatePtr->monitorHooksPtr)
        {
          _monitorStatePtr->monitorHooksPtr->requestRefresh = [weakStatePtr]
          {
            if (auto const statePtr = weakStatePtr.lock(); statePtr)
            {
              statePtr->requestRefresh();
            }
          };
        }

        _monitorThread =
          std::jthread{[controlPtr = shared_from_this()](std::stop_token const& stopToken)
                       {
                         auto& state = *controlPtr->_monitorStatePtr;
                         auto const monitorScope = utility::CallbackStackScope{&state};

                         try
                         {
                           setCurrentThreadName("AlsaDeviceMonitor");
                           state.monitorLoop(stopToken);

                           if (state.monitorHooksPtr)
                           {
                             invokeHook(state.monitorHooksPtr->onMonitorExit, "ALSA monitor-exit observer");
                           }
                         }
                         catch (...)
                         {
                           AO_FATAL_EXCEPTION(std::current_exception(), "ALSA device-monitor thread");
                         }

                         controlPtr->markMonitorExited();
                       }};
      }

      void shutdown() noexcept
      {
        bool const returnWithoutWaiting = _dispatcherPtr->isDispatchingOnThisThread() ||
                                          utility::CallbackStackScope::containsIdentity(_monitorStatePtr.get());

        {
          auto lock = std::unique_lock{_mutex};

          if (_lifecycle == Lifecycle::Stopped)
          {
            return;
          }

          if (_lifecycle == Lifecycle::Stopping)
          {
            // Retiring a registration can destroy a subscriber that calls shutdown again.
            if (returnWithoutWaiting || _retiringThread == std::this_thread::get_id())
            {
              return;
            }

            lock.unlock();
            notifyShutdownWait();
            lock.lock();
            _completionChanged.wait(lock, [this] { return _lifecycle == Lifecycle::Stopped; });
            return;
          }

          _lifecycle = Lifecycle::Stopping;
          _retiringThread = std::this_thread::get_id();
        }

        notifyShutdownStarted();

        _monitorStatePtr->requestShutdown();
        _monitorThread.request_stop();

        // Retire graph publishers before a backend can observe provider storage
        // disappearing, then close device callbacks before joining their source.
        _graphRegistryPtr->shutdown(!returnWithoutWaiting);
        _deviceRegistryPtr->shutdown();

        if (_monitorThread.joinable())
        {
          if (returnWithoutWaiting)
          {
            // The worker retains control through its exit notification. Let
            // the callback unwind instead of joining a worker that needs it.
            _monitorThread.detach();
          }
          else
          {
            _monitorThread.join();
          }
        }

        {
          auto lock = std::unique_lock{_mutex};
          _retiringThread = {};
          _sourcesRetired = true;
          updateCompletionLocked();

          if (returnWithoutWaiting)
          {
            return;
          }

          _completionChanged.wait(lock, [this] { return _lifecycle == Lifecycle::Stopped; });
        }
      }

      utility::ScopedRegistration subscribeDevices(BackendProvider::OnDevicesChangedCallback callback)
      {
        if (!callback || !acceptsSubscriptions())
        {
          return {};
        }

        auto const weakControlPtr = weak_from_this();
        auto sub = _deviceRegistryPtr->subscribe(
          [weakControlPtr, callback = std::move(callback)](std::vector<Device> const& devices)
          {
            if (auto const controlPtr = weakControlPtr.lock(); controlPtr)
            {
              controlPtr->invokeDeviceCallback(callback, devices);
            }
          });

        if (!acceptsSubscriptions())
        {
          sub.reset();
          return {};
        }

        return sub;
      }

      utility::ScopedRegistration subscribeGraph(std::string_view const routeAnchor,
                                                 BackendProvider::OnGraphChangedCallback callback)
      {
        if (!callback || !acceptsSubscriptions())
        {
          return {};
        }

        auto const weakControlPtr = weak_from_this();
        auto sub = _graphRegistryPtr->subscribeWithDelivery(
          routeAnchor,
          [weakControlPtr, callback = std::move(callback)](flow::Graph const& graph, bool const isTerminal)
          {
            if (auto const controlPtr = weakControlPtr.lock(); controlPtr)
            {
              controlPtr->invokeGraphCallback(callback, graph, isTerminal);
            }
          });

        if (!acceptsSubscriptions())
        {
          sub.reset();
          return {};
        }

        return sub;
      }

      std::vector<Device> devices() const
      {
        return acceptsSubscriptions() ? _deviceRegistryPtr->snapshot() : std::vector<Device>{};
      }

      detail::AlsaGraphPublisher graphPublisher() const { return _graphRegistryPtr->publisher(); }

    private:
      enum class Lifecycle : std::uint8_t
      {
        Running,
        Stopping,
        Stopped,
      };

      class [[nodiscard]] CallbackScope final
      {
      public:
        explicit CallbackScope(AlsaProviderControl& control, bool const isTerminalGraph = false)
          : _control{control}
        {
          auto const lock = std::scoped_lock{_control._mutex};

          if (_control._lifecycle == Lifecycle::Running ||
              (_control._lifecycle == Lifecycle::Stopping && isTerminalGraph))
          {
            ++_control._activeCallbackCount;
            _admitted = true;
          }
        }

        ~CallbackScope()
        {
          if (!_admitted)
          {
            return;
          }

          auto const lock = std::scoped_lock{_control._mutex};
          --_control._activeCallbackCount;
          _control.updateCompletionLocked();
        }

        CallbackScope(CallbackScope const&) = delete;
        CallbackScope& operator=(CallbackScope const&) = delete;
        CallbackScope(CallbackScope&&) = delete;
        CallbackScope& operator=(CallbackScope&&) = delete;

        bool isAdmitted() const noexcept { return _admitted; }

      private:
        AlsaProviderControl& _control;
        bool _admitted = false;
      };

      bool acceptsSubscriptions() const
      {
        auto const lock = std::scoped_lock{_mutex};
        return _lifecycle == Lifecycle::Running;
      }

      void invokeDeviceCallback(BackendProvider::OnDevicesChangedCallback const& callback,
                                std::vector<Device> const& devices)
      {
        auto const scope = CallbackScope{*this};

        if (scope.isAdmitted())
        {
          callback(devices);
        }
      }

      void invokeGraphCallback(BackendProvider::OnGraphChangedCallback const& callback,
                               flow::Graph const& graph,
                               bool const isTerminal)
      {
        auto const scope = CallbackScope{*this, isTerminal};

        if (scope.isAdmitted())
        {
          callback(graph);
        }
      }

      void markMonitorExited() noexcept
      {
        auto const lock = std::scoped_lock{_mutex};
        _monitorExited = true;
        updateCompletionLocked();
      }

      void updateCompletionLocked() noexcept
      {
        if (_lifecycle == Lifecycle::Stopping && _sourcesRetired && _monitorExited && _activeCallbackCount == 0U)
        {
          _lifecycle = Lifecycle::Stopped;
          _completionChanged.notify_all();
        }
      }

      void notifyShutdownStarted() const noexcept
      {
        if (_monitorStatePtr->monitorHooksPtr)
        {
          invokeHook(_monitorStatePtr->monitorHooksPtr->onShutdownStarted, "ALSA shutdown-start observer");
        }
      }

      void notifyShutdownWait() const noexcept
      {
        if (_monitorStatePtr->monitorHooksPtr)
        {
          invokeHook(_monitorStatePtr->monitorHooksPtr->onShutdownWait, "ALSA shutdown-wait observer");
        }
      }

      std::shared_ptr<detail::BackendObserverDispatcher> _dispatcherPtr;
      std::shared_ptr<detail::BackendDeviceRegistry> _deviceRegistryPtr;
      std::shared_ptr<detail::AlsaGraphRegistry> _graphRegistryPtr;
      std::shared_ptr<AlsaMonitorState> _monitorStatePtr;
      mutable std::mutex _mutex;
      std::condition_variable _completionChanged;
      std::jthread _monitorThread;
      std::size_t _activeCallbackCount = 0U;
      Lifecycle _lifecycle = Lifecycle::Running;
      std::thread::id _retiringThread{};
      bool _sourcesRetired = false;
      bool _monitorExited = false;
    };
  } // namespace

  struct AlsaProvider::Impl final
  {
    std::shared_ptr<AlsaProviderControl> controlPtr;

    explicit Impl(std::shared_ptr<detail::AlsaProviderMonitorHooks> monitorHooksPtr)
      : controlPtr{std::make_shared<AlsaProviderControl>(std::move(monitorHooksPtr))}
    {
      controlPtr->startMonitor();
    }

    ~Impl() = default;

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;
  };

  AlsaProvider::AlsaProvider()
    : AlsaProvider{nullptr}
  {
  }

  AlsaProvider::AlsaProvider(std::shared_ptr<detail::AlsaProviderMonitorHooks> monitorHooksPtr)
    : _implPtr{std::make_unique<Impl>(std::move(monitorHooksPtr))}
  {
  }

  AlsaProvider::~AlsaProvider()
  {
    shutdown();
  }

  void AlsaProvider::shutdown() noexcept
  {
    auto const controlPtr = _implPtr->controlPtr;
    controlPtr->shutdown();
  }

  utility::ScopedRegistration AlsaProvider::subscribeDevices(OnDevicesChangedCallback callback)
  {
    auto const controlPtr = _implPtr->controlPtr;
    return controlPtr->subscribeDevices(std::move(callback));
  }

  BackendProvider::Status AlsaProvider::status() const
  {
    auto const controlPtr = _implPtr->controlPtr;
    return {
      .descriptor = {.id = kBackendAlsa, .supportedProfiles = {{.id = kProfileExclusive}}},
      .devices = controlPtr->devices(),
    };
  }

  std::unique_ptr<Backend> AlsaProvider::createBackend(Device const& device, ProfileId const& /*profile*/)
  {
    auto const controlPtr = _implPtr->controlPtr;
    return std::make_unique<AlsaExclusiveBackend>(device, kProfileExclusive, controlPtr->graphPublisher());
  }

  utility::ScopedRegistration AlsaProvider::subscribeGraph(std::string_view const routeAnchor,
                                                           OnGraphChangedCallback callback)
  {
    auto const controlPtr = _implPtr->controlPtr;
    return controlPtr->subscribeGraph(routeAnchor, std::move(callback));
  }
} // namespace ao::audio::backend
