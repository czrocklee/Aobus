// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "lib/audio/backend/WasapiProvider.h"

#include "lib/audio/backend/detail/WasapiProviderMonitorHooks.h"
#include "test/runtime/AsyncTestSupport.h"
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/Property.h>
#include <ao/audio/flow/Graph.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

namespace ao::audio::backend::test
{
  constexpr auto kWaitTimeout = std::chrono::seconds{5};

  TEST_CASE("WasapiProvider - shared-mode wiring retires on repeated shutdown without a render endpoint",
            "[concurrency]")
  {
    auto deviceSnapshotCount = std::atomic<std::size_t>{0};
    auto provider = WasapiProvider{};
    auto const status = provider.status();

    CHECK(status.descriptor.id == kBackendWasapi);
    REQUIRE(status.descriptor.supportedProfiles.size() == 1U);
    CHECK(status.descriptor.supportedProfiles.front().id == kProfileShared);

    auto const deviceSub = provider.subscribeDevices([&](std::vector<Device> const&)
                                                     { deviceSnapshotCount.fetch_add(1, std::memory_order_relaxed); });

    auto graph = flow::Graph{};
    std::size_t graphUpdateCount = 0;
    auto const graphSub = provider.subscribeGraph("synthetic-endpoint",
                                                  [&](flow::Graph const& nextGraph)
                                                  {
                                                    graph = nextGraph;
                                                    ++graphUpdateCount;
                                                  });
    auto backendPtr =
      provider.createBackend(Device{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}, kProfileShared);

    REQUIRE(backendPtr);
    CHECK(backendPtr->backendId() == kBackendWasapi);
    CHECK(backendPtr->profileId() == kProfileShared);
    CHECK(graphUpdateCount == 1);
    REQUIRE(backendPtr->set(props::kVolume, 0.5F));
    CHECK(graphUpdateCount == 2);
    REQUIRE(graph.nodes.size() == 2U);
    CHECK_FALSE(graph.nodes[1].softwareVolumeNotUnity);
    CHECK(graph.nodes[1].maxSoftwareGain == 1.0F);

    provider.shutdown();
    provider.shutdown();

    CHECK(deviceSnapshotCount.load(std::memory_order_relaxed) >= 1);

    CHECK(provider.status().devices.empty());

    std::size_t lateDeviceCalls = 0;
    auto lateDeviceSub = provider.subscribeDevices([&](std::vector<Device> const&) { ++lateDeviceCalls; });
    CHECK(lateDeviceCalls == 0);
    CHECK_FALSE(lateDeviceSub);

    CHECK(graphUpdateCount == 3);
    CHECK(graph.nodes.empty());
    CHECK(graph.connections.empty());

    REQUIRE(backendPtr->set(props::kVolume, 0.25F));
    CHECK(graphUpdateCount == 3);

    backendPtr->close();
    CHECK(graphUpdateCount == 3);
    CHECK(graph.nodes.empty());
    CHECK(graph.connections.empty());
  }

  TEST_CASE("WasapiProvider - device callback may destroy provider safely", "[concurrency]")
  {
    auto providerPtr = std::make_unique<WasapiProvider>();
    std::size_t callbackCount = 0;

    auto sub = providerPtr->subscribeDevices(
      [&](std::vector<Device> const&)
      {
        ++callbackCount;
        providerPtr.reset();
      });

    CHECK(callbackCount == 1);
    CHECK_FALSE(providerPtr);
    CHECK_FALSE(sub);
    sub.reset();
  }

  TEST_CASE("WasapiProvider - nested provider callback may destroy the outer provider", "[concurrency]")
  {
    auto const makeHooks = []
    {
      auto hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
      hooksPtr->enumerateDevices = []
      { return std::vector<Device>{{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}}; };
      return hooksPtr;
    };
    auto outerMonitorExited = std::binary_semaphore{0};
    auto outerStateDestroyed = std::binary_semaphore{0};
    auto const outerHooksPtr = makeHooks();
    outerHooksPtr->onMonitorExit = [&] { outerMonitorExited.release(); };
    outerHooksPtr->onMonitorStateDestroyed = [&] { outerStateDestroyed.release(); };
    auto outerProviderPtr = std::make_unique<WasapiProvider>(outerHooksPtr);
    auto innerProvider = WasapiProvider{makeHooks()};
    auto innerSub = utility::ScopedRegistration{};
    std::size_t outerCallbackCount = 0U;
    std::size_t innerCallbackCount = 0U;

    auto outerSub = outerProviderPtr->subscribeDevices(
      [&](std::vector<Device> const&)
      {
        ++outerCallbackCount;
        innerSub = innerProvider.subscribeDevices(
          [&](std::vector<Device> const&)
          {
            ++innerCallbackCount;
            outerProviderPtr.reset();
          });
      });

    CHECK_FALSE(outerProviderPtr);
    CHECK_FALSE(outerSub);
    REQUIRE(innerSub);
    CHECK(outerCallbackCount == 1U);
    CHECK(innerCallbackCount == 1U);
    REQUIRE(outerMonitorExited.try_acquire_for(kWaitTimeout));
    REQUIRE(outerStateDestroyed.try_acquire_for(kWaitTimeout));
    innerSub.reset();
  }

  TEST_CASE("WasapiProvider - monitor callback may destroy provider on its own thread", "[concurrency]")
  {
    auto monitorExited = std::binary_semaphore{0};
    auto monitorStateDestroyed = std::binary_semaphore{0};
    auto const hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = []
    { return std::vector<Device>{{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}}; };
    hooksPtr->onMonitorExit = [&] { monitorExited.release(); };
    hooksPtr->onMonitorStateDestroyed = [&] { monitorStateDestroyed.release(); };

    auto const callerThread = std::this_thread::get_id();
    auto callbackThread = std::thread::id{};
    auto callbackCount = std::atomic<std::size_t>{0};
    auto providerPtr = std::make_unique<WasapiProvider>(hooksPtr);
    auto sub = providerPtr->subscribeDevices(
      [&](std::vector<Device> const&)
      {
        if (callbackCount.fetch_add(1, std::memory_order_relaxed) == 0)
        {
          return; // synchronous initial snapshot
        }

        callbackThread = std::this_thread::get_id();
        providerPtr.reset();
      });
    REQUIRE(sub);
    REQUIRE(hooksPtr->requestRefresh);

    hooksPtr->requestRefresh();

    REQUIRE(monitorExited.try_acquire_for(kWaitTimeout));
    REQUIRE(monitorStateDestroyed.try_acquire_for(kWaitTimeout));
    CHECK(callbackCount.load(std::memory_order_relaxed) == 2);
    CHECK(callbackThread != callerThread);
    CHECK_FALSE(providerPtr);
    sub.reset();
  }

  TEST_CASE("WasapiProvider - initial callback destruction cannot deadlock a waiting monitor", "[concurrency]")
  {
    auto callbacksReadyPtr = std::make_shared<std::binary_semaphore>(0);
    auto const monitorExitedPtr = std::make_shared<std::binary_semaphore>(0);
    auto hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = []
    { return std::vector<Device>{{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}}; };
    hooksPtr->onDeviceCallbacksReady = [callbacksReadyPtr] { callbacksReadyPtr->release(); };
    hooksPtr->onMonitorExit = [monitorExitedPtr] { monitorExitedPtr->release(); };
    auto providerPtr = std::make_unique<WasapiProvider>(hooksPtr);
    std::size_t callbackCount = 0;
    bool refreshAvailable = false;
    bool monitorReady = false;

    auto sub = providerPtr->subscribeDevices(
      [&](std::vector<Device> const&)
      {
        ++callbackCount;
        refreshAvailable = static_cast<bool>(hooksPtr->requestRefresh);

        if (refreshAvailable)
        {
          hooksPtr->requestRefresh();
          monitorReady = callbacksReadyPtr->try_acquire_for(kWaitTimeout);
        }

        providerPtr.reset();
      });

    CHECK(refreshAvailable);
    CHECK(monitorReady);
    CHECK(callbackCount == 1);
    CHECK_FALSE(providerPtr);
    CHECK_FALSE(sub);
    CHECK(monitorExitedPtr->try_acquire_for(kWaitTimeout));
  }

  TEST_CASE("WasapiProvider - cancellation removes a device callback already copied by monitor", "[concurrency]")
  {
    auto refreshCompleted = std::binary_semaphore{0};
    auto const hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = []
    { return std::vector<Device>{{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}}; };
    hooksPtr->onRefreshComplete = [&] { refreshCompleted.release(); };
    auto provider = WasapiProvider{hooksPtr};
    auto cancelSecond = std::atomic<bool>{false};
    auto firstCalls = std::atomic<std::size_t>{0};
    auto secondCalls = std::atomic<std::size_t>{0};
    auto secondSub = utility::ScopedRegistration{};
    auto firstSub = provider.subscribeDevices(
      [&](std::vector<Device> const&)
      {
        firstCalls.fetch_add(1, std::memory_order_relaxed);

        if (cancelSecond.load(std::memory_order_acquire))
        {
          secondSub.reset();
        }
      });
    secondSub = provider.subscribeDevices([&](std::vector<Device> const&)
                                          { secondCalls.fetch_add(1, std::memory_order_relaxed); });
    REQUIRE(firstSub);
    REQUIRE(secondSub);
    cancelSecond.store(true, std::memory_order_release);
    REQUIRE(hooksPtr->requestRefresh);

    hooksPtr->requestRefresh();

    REQUIRE(refreshCompleted.try_acquire_for(kWaitTimeout));
    CHECK(firstCalls.load(std::memory_order_relaxed) == 2);
    CHECK(secondCalls.load(std::memory_order_relaxed) == 1);

    hooksPtr->requestRefresh();
    REQUIRE(refreshCompleted.try_acquire_for(kWaitTimeout));
    CHECK(firstCalls.load(std::memory_order_relaxed) == 3);
    CHECK(secondCalls.load(std::memory_order_relaxed) == 1);
    provider.shutdown();
  }

  TEST_CASE("WasapiProvider - concurrent external shutdown callers share callback quiescence", "[concurrency]")
  {
    auto callbackEntered = std::binary_semaphore{0};
    auto releaseCallback = std::binary_semaphore{0};
    auto shutdownStarted = std::binary_semaphore{0};
    auto shutdownWait = std::binary_semaphore{0};
    auto firstReturned = std::binary_semaphore{0};
    auto secondReturned = std::binary_semaphore{0};
    auto const hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = []
    { return std::vector<Device>{{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}}; };
    hooksPtr->onShutdownStarted = [&] { shutdownStarted.release(); };
    hooksPtr->onShutdownWait = [&] { shutdownWait.release(); };
    auto provider = WasapiProvider{hooksPtr};
    auto blockCallback = std::atomic_bool{false};
    auto sub = provider.subscribeDevices(
      [&](std::vector<Device> const&)
      {
        if (blockCallback.load(std::memory_order_acquire))
        {
          callbackEntered.release();
          releaseCallback.acquire();
        }
      });
    REQUIRE(sub);
    // Declared before any wait so a failed REQUIRE unblocks the monitor callback
    // before the shutdown threads join and the provider waits for quiescence.
    auto firstShutdown = std::jthread{};
    auto secondShutdown = std::jthread{};
    bool callbackReleased = false;
    auto const releaseCallbackOnce = [&]
    {
      if (!std::exchange(callbackReleased, true))
      {
        releaseCallback.release();
      }
    };
    auto const releaseOnExit = gsl_lite::finally(releaseCallbackOnce);
    blockCallback.store(true, std::memory_order_release);
    REQUIRE(hooksPtr->requestRefresh);
    hooksPtr->requestRefresh();
    REQUIRE(callbackEntered.try_acquire_for(kWaitTimeout));

    firstShutdown = std::jthread{[&]
                                 {
                                   provider.shutdown();
                                   firstReturned.release();
                                 }};
    REQUIRE(shutdownStarted.try_acquire_for(kWaitTimeout));
    secondShutdown = std::jthread{[&]
                                  {
                                    provider.shutdown();
                                    secondReturned.release();
                                  }};
    REQUIRE(shutdownWait.try_acquire_for(kWaitTimeout));

    CHECK_FALSE(firstReturned.try_acquire());
    CHECK_FALSE(secondReturned.try_acquire());
    releaseCallbackOnce();
    firstShutdown.join();
    secondShutdown.join();
    CHECK(firstReturned.try_acquire());
    CHECK(secondReturned.try_acquire());
    CHECK(provider.status().devices.empty());
  }

  TEST_CASE("WasapiProvider - callback shutdown returns while later external shutdown waits", "[concurrency]")
  {
    auto callbackShutdownReturned = std::binary_semaphore{0};
    auto releaseCallback = std::binary_semaphore{0};
    auto shutdownWait = std::binary_semaphore{0};
    auto externalReturned = std::binary_semaphore{0};
    auto monitorExited = std::binary_semaphore{0};
    auto const hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = []
    { return std::vector<Device>{{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}}; };
    hooksPtr->onShutdownWait = [&] { shutdownWait.release(); };
    hooksPtr->onMonitorExit = [&] { monitorExited.release(); };
    auto provider = WasapiProvider{hooksPtr};
    auto callbackCount = std::atomic<std::size_t>{0};
    auto sub = provider.subscribeDevices(
      [&](std::vector<Device> const&)
      {
        if (callbackCount.fetch_add(1, std::memory_order_relaxed) == 0)
        {
          return;
        }

        provider.shutdown();
        callbackShutdownReturned.release();
        releaseCallback.acquire();
      });
    REQUIRE(sub);
    REQUIRE(hooksPtr->requestRefresh);
    // Declared before any wait so a failed REQUIRE unblocks the monitor callback
    // before the shutdown threads join and the provider waits for quiescence.
    auto externalShutdown = std::jthread{};
    bool callbackReleased = false;
    auto const releaseCallbackOnce = [&]
    {
      if (!std::exchange(callbackReleased, true))
      {
        releaseCallback.release();
      }
    };
    auto const releaseOnExit = gsl_lite::finally(releaseCallbackOnce);

    hooksPtr->requestRefresh();
    REQUIRE(callbackShutdownReturned.try_acquire_for(kWaitTimeout));
    externalShutdown = std::jthread{[&]
                                    {
                                      provider.shutdown();
                                      externalReturned.release();
                                    }};
    REQUIRE(shutdownWait.try_acquire_for(kWaitTimeout));

    CHECK_FALSE(externalReturned.try_acquire());
    releaseCallbackOnce();
    externalShutdown.join();
    REQUIRE(monitorExited.try_acquire_for(kWaitTimeout));
    CHECK(externalReturned.try_acquire());
    CHECK(callbackCount.load(std::memory_order_relaxed) == 2);
    CHECK(provider.status().devices.empty());
  }

  TEST_CASE("WasapiProvider - graph callback may destroy provider and retained backend stays inert", "[concurrency]")
  {
    auto monitorExited = std::binary_semaphore{0};
    auto monitorStateDestroyed = std::binary_semaphore{0};
    auto const hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = []
    { return std::vector<Device>{{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}}; };
    hooksPtr->onMonitorExit = [&] { monitorExited.release(); };
    hooksPtr->onMonitorStateDestroyed = [&] { monitorStateDestroyed.release(); };
    auto providerPtr = std::make_unique<WasapiProvider>(hooksPtr);
    auto graph = flow::Graph{};
    std::size_t graphUpdateCount = 0;
    bool destroyProvider = false;
    auto graphSub = providerPtr->subscribeGraph("synthetic-endpoint",
                                                [&](flow::Graph const& nextGraph)
                                                {
                                                  graph = nextGraph;
                                                  ++graphUpdateCount;

                                                  if (destroyProvider && !nextGraph.nodes.empty())
                                                  {
                                                    providerPtr.reset();
                                                  }
                                                });
    auto backendPtr = providerPtr->createBackend(
      Device{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}, kProfileShared);
    REQUIRE(graphSub);
    REQUIRE(backendPtr);
    destroyProvider = true;

    REQUIRE(backendPtr->set(props::kVolume, 0.5F));

    CHECK_FALSE(providerPtr);
    REQUIRE(monitorExited.try_acquire_for(kWaitTimeout));
    REQUIRE(monitorStateDestroyed.try_acquire_for(kWaitTimeout));
    CHECK(graphUpdateCount == 2);
    CHECK_FALSE(graph.nodes.empty());
    REQUIRE(backendPtr->set(props::kVolume, 0.25F));
    backendPtr->close();
    CHECK(graphUpdateCount == 2);
    graphSub.reset();
    CHECK_FALSE(graphSub);
  }

  TEST_CASE("WasapiProvider - retiring a graph capture may reenter external shutdown")
  {
    auto const deadline = rt::test::ScopedTestDeadline{};
    auto const hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = [] { return std::vector<Device>{}; };
    auto provider = WasapiProvider{hooksPtr};
    bool retired = false;
    auto capturePtr = std::make_shared<utility::ScopedRegistration>(
      [&]
      {
        provider.shutdown();
        retired = true;
      });
    std::size_t graphCalls = 0;
    auto sub = provider.subscribeGraph(
      "endpoint", [&, capturePtr = std::move(capturePtr)](flow::Graph const&) { ++graphCalls; });
    REQUIRE(sub);
    auto backendPtr =
      provider.createBackend(Device{.id = DeviceId{"endpoint"}, .backendId = kBackendWasapi}, kProfileShared);
    REQUIRE(backendPtr);
    std::size_t callsAfterClear = 0;
    hooksPtr->onShutdownStarted = [&]
    {
      // Both close and retirement publish empty graphs, but only retirement is admitted while stopping.
      backendPtr->close();
      callsAfterClear = graphCalls;
    };

    provider.shutdown();

    CHECK(callsAfterClear == 1U);
    CHECK(graphCalls == 2U);
    CHECK(retired);
  }

  TEST_CASE("WasapiProvider - self-reset graph capture may reenter another thread's shutdown", "[concurrency]")
  {
    auto const deadline = rt::test::ScopedTestDeadline{};
    auto selfReset = std::binary_semaphore{0};
    auto shutdownStarted = std::binary_semaphore{0};
    auto const hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = [] { return std::vector<Device>{}; };
    hooksPtr->onShutdownStarted = [&] { shutdownStarted.release(); };
    auto provider = WasapiProvider{hooksPtr};
    auto backendPtr =
      provider.createBackend(Device{.id = DeviceId{"endpoint"}, .backendId = kBackendWasapi}, kProfileShared);
    REQUIRE(backendPtr);

    bool retired = false;
    auto capturePtr = std::make_shared<utility::ScopedRegistration>(
      [&]
      {
        provider.shutdown();
        retired = true;
      });
    auto sub = utility::ScopedRegistration{};
    sub = provider.subscribeGraph("endpoint",
                                  [&, capturePtr = std::move(capturePtr)](flow::Graph const&)
                                  {
                                    if (sub) // not the initial snapshot
                                    {
                                      sub.reset();
                                      selfReset.release();
                                      shutdownStarted.acquire();
                                    }
                                  });
    REQUIRE(sub);
    auto shutdown = std::jthread{[&]
                                 {
                                   selfReset.acquire();
                                   provider.shutdown();
                                 }};

    REQUIRE(backendPtr->set(props::kVolume, 0.5F));
    shutdown.join();

    CHECK_FALSE(sub);
    CHECK(retired);
  }

  TEST_CASE("WasapiProvider - device subscription racing shutdown receives no initial callback", "[concurrency]")
  {
    auto monitorExited = std::binary_semaphore{0};
    auto startSubscription = std::binary_semaphore{0};
    auto subscriptionAttempted = std::binary_semaphore{0};
    auto racedCalls = std::atomic<std::size_t>{0};
    auto const hooksPtr = std::make_shared<detail::WasapiProviderMonitorHooks>();
    hooksPtr->enumerateDevices = []
    { return std::vector<Device>{{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}}; };
    hooksPtr->onMonitorExit = [&] { monitorExited.release(); };
    auto provider = WasapiProvider{hooksPtr};
    auto racedSub = utility::ScopedRegistration{};
    auto subscribeThread =
      std::jthread{[&]
                   {
                     startSubscription.acquire();
                     subscriptionAttempted.release();
                     racedSub = provider.subscribeDevices([&](std::vector<Device> const&)
                                                          { racedCalls.fetch_add(1, std::memory_order_relaxed); });
                   }};
    bool coordinateShutdown = false;
    bool shutdownCoordinated = false;
    auto const coordinatorSub = provider.subscribeDevices(
      [&](std::vector<Device> const&)
      {
        if (!coordinateShutdown || shutdownCoordinated)
        {
          return;
        }

        shutdownCoordinated = true;
        startSubscription.release();
        subscriptionAttempted.acquire();
        provider.shutdown();
      });
    coordinateShutdown = true;
    REQUIRE(hooksPtr->requestRefresh);

    hooksPtr->requestRefresh();

    REQUIRE(monitorExited.try_acquire_for(kWaitTimeout));
    subscribeThread.join();
    CHECK(racedCalls.load(std::memory_order_relaxed) == 0);
    CHECK_FALSE(racedSub);
  }

  TEST_CASE("WasapiProvider - device subscription may outlive provider", "[concurrency]")
  {
    auto sub = utility::ScopedRegistration{};

    {
      auto provider = WasapiProvider{};
      sub = provider.subscribeDevices([](std::vector<Device> const&) {});
    }

    sub.reset();
    CHECK_FALSE(sub);
  }

  TEST_CASE("WasapiProvider - backend cannot republish a route after provider destruction", "[concurrency]")
  {
    auto providerPtr = std::make_unique<WasapiProvider>();
    auto graph = flow::Graph{};
    std::size_t graphUpdateCount = 0;
    auto graphSub = providerPtr->subscribeGraph("synthetic-endpoint",
                                                [&](flow::Graph const& nextGraph)
                                                {
                                                  graph = nextGraph;
                                                  ++graphUpdateCount;
                                                });
    auto backendPtr = providerPtr->createBackend(
      Device{.id = DeviceId{"synthetic-endpoint"}, .backendId = kBackendWasapi}, kProfileShared);
    REQUIRE(backendPtr);
    REQUIRE(backendPtr->set(props::kVolume, 0.5F));
    REQUIRE(graphUpdateCount == 2);

    providerPtr.reset();

    CHECK(graphUpdateCount == 3);
    CHECK(graph.nodes.empty());
    CHECK(graph.connections.empty());

    REQUIRE(backendPtr->set(props::kVolume, 0.25F));
    backendPtr->close();
    CHECK(graphUpdateCount == 3);

    graphSub.reset();
  }
} // namespace ao::audio::backend::test
